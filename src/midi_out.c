/* SPDX-License-Identifier: MIT */
/* tinydaw: MIDI output. The audio thread only pushes fixed events into a single-producer ring;
 * a sender thread owns the backend and sends each event at its frame's wall time. */
#include "midi_out.h"
#include "daw.h"

#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#if defined(_WIN32)
#include <windows.h>
#include <mmsystem.h>
#elif defined(HAVE_ALSA)
#include <alsa/asoundlib.h>
#include <pthread.h>
#include <unistd.h>
#endif

#define OUT_RING 2048
#define OUT_PORT_MAX 64

typedef struct {
    int kind;               /* 0 note, 1 all notes off */
    int channel, note, velocity, on;
    double at;              /* monotonic seconds */
    char port[64];
} OutEv;

typedef struct { _Atomic unsigned seq; OutEv ev; } OutSlot;
static OutSlot ring[OUT_RING];
static _Atomic unsigned ring_enq, ring_deq;
static _Atomic int running, out_clock;
static _Atomic double out_bpm = 120;
static _Atomic double block_now;
static _Atomic long block_frame;
static _Atomic int out_live = 1, out_transport = -1;

/* Multi-producer, single-consumer (the audio callback and live-note UI both push; the sender
 * pops). A ticket reserves a slot, and the slot's sequence says when its event is complete, so a
 * producer never blocks the audio thread. */
static void ring_push(const OutEv *e)
{
    unsigned pos;
    for (;;) {
        pos = atomic_load_explicit(&ring_enq, memory_order_relaxed);
        unsigned d = atomic_load_explicit(&ring_deq, memory_order_acquire);
        if (pos - d >= OUT_RING) return;       /* full: drop, never block */
        if (atomic_compare_exchange_weak_explicit(&ring_enq, &pos, pos + 1, memory_order_acq_rel,
                                                  memory_order_relaxed))
            break;
    }
    OutSlot *s = &ring[pos % OUT_RING];
    s->ev = *e;
    atomic_store_explicit(&s->seq, pos + 1, memory_order_release);
}

static int ring_pop(OutEv *e)
{
    unsigned pos = atomic_load_explicit(&ring_deq, memory_order_relaxed);
    OutSlot *s = &ring[pos % OUT_RING];
    if (atomic_load_explicit(&s->seq, memory_order_acquire) != pos + 1) return 0;
    *e = s->ev;
    atomic_store_explicit(&s->seq, pos + OUT_RING, memory_order_release);
    atomic_store_explicit(&ring_deq, pos + 1, memory_order_release);
    return 1;
}

static double now_sec(void)
{
#if defined(_WIN32)
    LARGE_INTEGER f, n;
    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&n);
    return (double)n.QuadPart / (double)f.QuadPart;
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec + ts.tv_nsec / 1e9;
#endif
}

static void out_note(const char *port, int channel, int note, int velocity, int on, double offset)
{
    if (!port || !port[0] || channel < 1 || channel > 16 || note < 0 || note > 127) return;
    if (!atomic_load(&out_live)) return;
    double now = now_sec();
    double due = offset > 0 ? atomic_load(&block_now) + offset : now;
    if (due < now) due = now;
    OutEv e = {.kind = 0, .channel = channel, .note = note, .velocity = velocity, .on = on, .at = due};
    snprintf(e.port, sizeof e.port, "%s", port);
    ring_push(&e);
}

void midi_out_note(const char *port, int channel, int note, int velocity, int on, double offset_sec)
{
    out_note(port, channel, note, velocity, on, offset_sec);
}

void midi_out_note_frame(const char *port, int channel, int note, int velocity, int on, long frame)
{
    double sec = (double)(frame - atomic_load(&block_frame)) / (double)SR;
    out_note(port, channel, note, velocity, on, sec > 0 ? sec : 0);
}

void midi_out_all_notes_off(void)
{
    OutEv e = {.kind = 1, .at = now_sec()};
    ring_push(&e);
}

void midi_out_set_clock(int on) { atomic_store(&out_clock, on != 0); }
void midi_out_set_bpm(double bpm) { if (bpm > 0) atomic_store(&out_bpm, bpm); }
void midi_out_set_transport(int playing) { atomic_store(&out_transport, playing ? 1 : 0); }
void midi_out_begin_block(long frame) { atomic_store(&block_frame, frame); atomic_store(&block_now, now_sec()); }
void midi_out_set_live(int live) { atomic_store(&out_live, live != 0); }
int midi_out_live(void) { return atomic_load(&out_live); }

#if defined(_WIN32)

static HMIDIOUT devs[OUT_PORT_MAX];
static char names[OUT_PORT_MAX][64];
static int ndevs;
static HANDLE thread;
static DWORD thread_id;

static int find_port(const char *name)
{
    for (int i = 0; i < ndevs; i++) if (!strcmp(names[i], name)) return i;
    return -1;
}

static int open_port(const char *name)
{
    UINT n = midiOutGetNumDevs();
    for (UINT i = 0; i < n && ndevs < OUT_PORT_MAX; i++) {
        MIDIOUTCAPSW caps;
        if (midiOutGetDevCapsW(i, &caps, sizeof caps) != MMSYSERR_NOERROR) continue;
        char nm[64];
        WideCharToMultiByte(CP_UTF8, 0, caps.szPname, -1, nm, sizeof nm, NULL, NULL);
        if (find_port(nm) >= 0) continue;
        HMIDIOUT h;
        if (midiOutOpen(&h, i, 0, 0, CALLBACK_NULL) != MMSYSERR_NOERROR) continue;
        snprintf(names[ndevs], sizeof names[ndevs], "%s", nm);
        devs[ndevs++] = h;
    }
    return find_port(name);
}

static void send_msg(int dev, int status, int a, int b)
{
    if (dev < 0 || dev >= ndevs) return;
    midiOutShortMsg(devs[dev], (DWORD)(status | (a << 8) | (b << 16)));
}

static DWORD WINAPI sender(LPVOID arg)
{
    (void)arg;
    double next_clock = now_sec();
    int last_transport = -1;
    while (atomic_load(&running)) {
        OutEv e;
        if (ring_pop(&e)) {
            double wait = e.at - now_sec();
            if (wait > 0) Sleep((DWORD)(wait * 1000 + 1));
            if (e.kind == 1) {
                for (int d = 0; d < ndevs; d++)
                    for (int ch = 0; ch < 16; ch++) send_msg(d, 0xB0 | ch, 123, 0);
            } else {
                int d = open_port(e.port);
                send_msg(d, (e.on ? 0x90 : 0x80) | (e.channel - 1), e.note, e.on ? e.velocity : 0);
            }
        } else Sleep(1);
        if (atomic_load(&out_clock) && now_sec() >= next_clock) {
            for (int d = 0; d < ndevs; d++) send_msg(d, 0xF8, 0, 0);
            next_clock = now_sec() + 60.0 / atomic_load(&out_bpm) / 24.0;
        }
        int tr = atomic_load(&out_transport);
        if (atomic_load(&out_clock) && tr >= 0 && tr != last_transport) {
            for (int d = 0; d < ndevs; d++) send_msg(d, tr ? 0xFA : 0xFC, 0, 0);
            last_transport = tr;
        }
    }
    return 0;
}

int midi_out_start(void)
{
    if (atomic_exchange(&running, 1)) return 0;
    thread = CreateThread(NULL, 0, sender, NULL, 0, &thread_id);
    if (!thread) { atomic_store(&running, 0); return -1; }
    return 0;
}
void midi_out_stop(void)
{
    if (!atomic_exchange(&running, 0)) return;
    WaitForSingleObject(thread, 1000);
    CloseHandle(thread);
    for (int d = 0; d < ndevs; d++)
        for (int ch = 0; ch < 16; ch++) send_msg(d, 0xB0 | ch, 123, 0);
    for (int i = 0; i < ndevs; i++) midiOutClose(devs[i]);
    ndevs = 0;
}
const char *midi_out_error(void) { return ""; }
int midi_out_ports(char out[][64], int max)
{
    UINT n = midiOutGetNumDevs();
    int k = 0;
    for (UINT i = 0; i < n && k < max; i++) {
        MIDIOUTCAPSW caps;
        if (midiOutGetDevCapsW(i, &caps, sizeof caps) != MMSYSERR_NOERROR) continue;
        WideCharToMultiByte(CP_UTF8, 0, caps.szPname, -1, out[k], 64, NULL, NULL);
        k++;
    }
    return k;
}
int midi_out_has_port(const char *name)
{
    static char names2[OUT_PORT_MAX][64];
    static int n;
    static double at = -10;
    if (now_sec() - at > 1.0) {                 /* asked every frame by the track headers */
        n = midi_out_ports(names2, OUT_PORT_MAX);
        at = now_sec();
    }
    for (int i = 0; i < n; i++) if (!strcmp(names2[i], name)) return 1;
    return 0;
}

#elif defined(HAVE_ALSA)

static snd_seq_t *seq;
static int my_port = -1;
static pthread_t thread;
static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
static char error[160] = "";
static struct { int client, port; char name[64]; } dest[OUT_PORT_MAX];
static int ndest;

static void scan_locked(void)
{
    ndest = 0;
    snd_seq_client_info_t *ci;
    snd_seq_port_info_t *pi;
    snd_seq_client_info_alloca(&ci);
    snd_seq_port_info_alloca(&pi);
    snd_seq_client_info_set_client(ci, -1);
    while (snd_seq_query_next_client(seq, ci) >= 0) {
        int cl = snd_seq_client_info_get_client(ci);
        const char *cn = snd_seq_client_info_get_name(ci);
        if (cl == SND_SEQ_CLIENT_SYSTEM || cl == snd_seq_client_id(seq)) continue;
        snd_seq_port_info_set_client(pi, cl);
        snd_seq_port_info_set_port(pi, -1);
        while (snd_seq_query_next_port(seq, pi) >= 0) {
            unsigned caps = snd_seq_port_info_get_capability(pi), type = snd_seq_port_info_get_type(pi);
            if ((caps & (SND_SEQ_PORT_CAP_WRITE | SND_SEQ_PORT_CAP_SUBS_WRITE)) !=
                (SND_SEQ_PORT_CAP_WRITE | SND_SEQ_PORT_CAP_SUBS_WRITE)) continue;
            if ((caps & SND_SEQ_PORT_CAP_NO_EXPORT) || !(type & SND_SEQ_PORT_TYPE_MIDI_GENERIC)) continue;
            if (ndest >= OUT_PORT_MAX) return;
            int p = snd_seq_port_info_get_port(pi);
            const char *pn = snd_seq_port_info_get_name(pi);
            if (!strncmp(pn, cn, strlen(cn))) snprintf(dest[ndest].name, 64, "%s", pn);
            else snprintf(dest[ndest].name, 64, "%s: %s", cn, pn);
            dest[ndest].client = cl;
            dest[ndest].port = p;
            ndest++;
        }
    }
}

static int find_dest_locked(const char *name)
{
    for (int i = 0; i < ndest; i++) if (!strcmp(dest[i].name, name)) return i;
    return -1;
}

static void connect_locked(int i)
{
    if (i < 0 || i >= ndest) return;
    snd_seq_port_subscribe_t *sub;
    snd_seq_port_subscribe_alloca(&sub);
    snd_seq_addr_t a = {snd_seq_client_id(seq), my_port}, b = {dest[i].client, dest[i].port};
    snd_seq_port_subscribe_set_sender(sub, &a);
    snd_seq_port_subscribe_set_dest(sub, &b);
    snd_seq_subscribe_port(seq, sub);           /* already connected is fine */
}

static void send_event(const OutEv *e)
{
    pthread_mutex_lock(&mu);
    if (!seq || my_port < 0) { pthread_mutex_unlock(&mu); return; }
    if (e->kind == 1) {
        for (int i = 0; i < ndest; i++)
            for (int ch = 0; ch < 16; ch++) {
                snd_seq_event_t ev;
                snd_seq_ev_clear(&ev);
                snd_seq_ev_set_source(&ev, my_port);
                ev.dest.client = dest[i].client;
                ev.dest.port = dest[i].port;
                ev.type = SND_SEQ_EVENT_CONTROLLER;
                ev.data.control.channel = ch;
                ev.data.control.param = 123;
                ev.data.control.value = 0;
                snd_seq_event_output_direct(seq, &ev);
            }
        pthread_mutex_unlock(&mu);
        return;
    }
    static double last_miss = -10;
    int i = find_dest_locked(e->port);
    if (i < 0 && now_sec() - last_miss > 1.0) {   /* a missing port: look again, but not for every note */
        last_miss = now_sec();
        scan_locked();
        i = find_dest_locked(e->port);
    }
    if (i >= 0) {
        connect_locked(i);
        snd_seq_event_t ev;
        snd_seq_ev_clear(&ev);
        snd_seq_ev_set_source(&ev, my_port);
        ev.dest.client = dest[i].client;
        ev.dest.port = dest[i].port;
        ev.type = e->on ? SND_SEQ_EVENT_NOTEON : SND_SEQ_EVENT_NOTEOFF;
        ev.data.note.channel = e->channel - 1;
        ev.data.note.note = e->note;
        ev.data.note.velocity = e->on ? e->velocity : 0;
        snd_seq_event_output_direct(seq, &ev);
    }
    pthread_mutex_unlock(&mu);
}

static void *sender(void *arg)
{
    (void)arg;
    double next_clock = now_sec();
    int last_transport = -1;
    while (atomic_load(&running)) {
        OutEv e;
        if (ring_pop(&e)) {
            double wait = e.at - now_sec();
            if (wait > 0) usleep((useconds_t)(wait * 1e6 + 1));
            send_event(&e);
        } else usleep(500);
        if (atomic_load(&out_clock) && now_sec() >= next_clock) {
            pthread_mutex_lock(&mu);
            for (int i = 0; i < ndest; i++) {
                snd_seq_event_t ev;
                snd_seq_ev_clear(&ev);
                snd_seq_ev_set_source(&ev, my_port);
                ev.dest.client = dest[i].client;
                ev.dest.port = dest[i].port;
                ev.type = SND_SEQ_EVENT_CLOCK;
                snd_seq_event_output_direct(seq, &ev);
            }
            pthread_mutex_unlock(&mu);
            next_clock = now_sec() + 60.0 / atomic_load(&out_bpm) / 24.0;
        }
        int tr = atomic_load(&out_transport);
        if (atomic_load(&out_clock) && tr >= 0 && tr != last_transport) {
            pthread_mutex_lock(&mu);
            for (int i = 0; i < ndest; i++) {
                snd_seq_event_t ev;
                snd_seq_ev_clear(&ev);
                snd_seq_ev_set_source(&ev, my_port);
                ev.dest.client = dest[i].client;
                ev.dest.port = dest[i].port;
                ev.type = tr ? SND_SEQ_EVENT_START : SND_SEQ_EVENT_STOP;
                snd_seq_event_output_direct(seq, &ev);
            }
            pthread_mutex_unlock(&mu);
            last_transport = tr;
        }
    }
    return NULL;
}

int midi_out_start(void)
{
    if (atomic_exchange(&running, 1)) return 0;
    if (snd_seq_open(&seq, "default", SND_SEQ_OPEN_OUTPUT, SND_SEQ_NONBLOCK) < 0) {
        snprintf(error, sizeof error, "no ALSA sequencer (is the snd-seq module loaded?)");
        seq = NULL;
        atomic_store(&running, 0);
        return -1;
    }
    snd_seq_set_client_name(seq, "tinydaw");
    my_port = snd_seq_create_simple_port(seq, "tinydaw",
        SND_SEQ_PORT_CAP_READ | SND_SEQ_PORT_CAP_SUBS_READ,
        SND_SEQ_PORT_TYPE_MIDI_GENERIC | SND_SEQ_PORT_TYPE_APPLICATION);
    if (my_port < 0) {
        snprintf(error, sizeof error, "could not create a MIDI output port");
        snd_seq_close(seq);
        seq = NULL;
        atomic_store(&running, 0);
        return -1;
    }
    pthread_mutex_lock(&mu);
    scan_locked();
    pthread_mutex_unlock(&mu);
    if (pthread_create(&thread, NULL, sender, NULL) != 0) {
        snprintf(error, sizeof error, "could not start the MIDI sender thread");
        snd_seq_close(seq);
        seq = NULL;
        atomic_store(&running, 0);
        return -1;
    }
    return 0;
}

void midi_out_stop(void)
{
    if (!atomic_exchange(&running, 0)) return;
    pthread_join(thread, NULL);
    pthread_mutex_lock(&mu);
    pthread_mutex_unlock(&mu);
    if (seq) {
        OutEv e = {.kind = 1};
        send_event(&e);                    /* the sender is gone: the final panic is synchronous */
    }
    pthread_mutex_lock(&mu);
    if (seq) snd_seq_close(seq);
    seq = NULL;
    my_port = -1;
    ndest = 0;
    pthread_mutex_unlock(&mu);
}

const char *midi_out_error(void) { return error; }

int midi_out_ports(char out[][64], int max)
{
    static double last_scan = -10;
    pthread_mutex_lock(&mu);
    if (seq && now_sec() - last_scan > 1.0) {   /* the track headers ask every frame: once a second is plenty */
        scan_locked();
        last_scan = now_sec();
    }
    int n = ndest < max ? ndest : max;
    for (int i = 0; i < n; i++) snprintf(out[i], 64, "%s", dest[i].name);
    pthread_mutex_unlock(&mu);
    return n;
}

int midi_out_has_port(const char *name)
{
    char p[OUT_PORT_MAX][64];
    int n = midi_out_ports(p, OUT_PORT_MAX);
    for (int i = 0; i < n; i++) if (!strcmp(p[i], name)) return 1;
    return 0;
}

#else

int midi_out_start(void) { return -1; }
void midi_out_stop(void) {}
const char *midi_out_error(void) { return "built without ALSA or winmm"; }
int midi_out_ports(char out[][64], int max) { (void)out; (void)max; return 0; }
int midi_out_has_port(const char *name) { (void)name; return 0; }

#endif

void midi_out_test_clear(void)
{
    atomic_store(&ring_enq, 0);
    atomic_store(&ring_deq, 0);
    for (unsigned i = 0; i < OUT_RING; i++) atomic_store(&ring[i].seq, i);
}

int midi_out_test_take(int *kind, char *port, int *channel, int *note, int *velocity, double *at)
{
    OutEv e;
    if (!ring_pop(&e)) return 0;
    *kind = e.kind;
    if (port) snprintf(port, 64, "%s", e.port);
    *channel = e.channel;
    *note = e.note;
    *velocity = e.velocity;
    *at = e.at;
    return 1;
}
