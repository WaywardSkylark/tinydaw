/* SPDX-License-Identifier: MIT */
/* tinydaw: parent side of crash-protected plugins.  A protected CLAP instance is a child process
 * running --plugin-host; audio and events cross a small shared-memory double ring and control
 * crosses a socketpair (POSIX) or a named pipe (Windows).  The audio callback only copies the
 * previous completed block: it never waits for the child. */
#include "plugin_impl.h"
#include "protected.h"
#include "prot_platform.h"
#include "compat.h"
#include "daw.h"
#include "ui.h"                     /* P, to report a rejected state on its project ref */

#ifndef _WIN32
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <spawn.h>
#include <sys/eventfd.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

extern char **environ;

#define PROT_CTRL_Q 32           /* expected control replies, in request order */
enum { PROT_REPLY_STATE_GET = 1, PROT_REPLY_STATE_SET, PROT_REPLY_GUI_OPEN };

typedef struct {
    int fd;                     /* parent's end of the control socketpair */
    int wake;                   /* eventfd: one write per audio block */
    pid_t pid;
    char shm_name[80];
    PhShm *shm;
    size_t shm_size;
    unsigned seq;
    unsigned long long hb_seen;       /* main thread's beat */
    unsigned long long audio_seen;    /* audio thread's beat */
    unsigned long long seq_seen;
    double hb_time, audio_time, seq_time, busy_time;
    int busy_prev;
    atomic_int crashed;
    int fade, underruns;
    int offline;                /* this instance is an export/bounce: only crashes here warn */
    int fade_pos, last_n;
    float last[2][PLUG_MAX_FRAMES];
    int gui_was;
    long tail;
    int L;                      /* shared blocks of scheduling latency: ceil(k/256) + 1 */
    int rearms, rearm_blocks;   /* visible: a re-arm storm is a bug, not an inaudible startup */
    int silent_until;           /* startup/latency-change blocks through here are silence, not underruns */
    int base_latency;           /* the child's reported latency, before our scheduling lookahead */
    long base_tail;             /* the child's reported tail, before our scheduling lookahead */
    unsigned char *state;       /* the last good state, for save while crashed and restart */
    size_t nstate;
    /* Control requests the main thread has sent but whose replies have not arrived.  The child answers
     * them in request order, so ctrl_q records what each reply is; ctrl_gen gives each STATE_GET its
     * generation.  A state reply is not "the state" until its request is known: an explicit Save may
     * have an older autosave request in flight.  ctrl_in keeps a partly read message so a short read
     * never loses framing. */
    unsigned long long state_req_gen, state_done_gen;   /* STATE_GET requests, and replies dispatched */
    double state_time;
    int gui_pending, gui_wanted, gui_status, gui_w, gui_h;
    unsigned char ctrl_q[PROT_CTRL_Q];
    unsigned long long ctrl_gen[PROT_CTRL_Q];           /* the generation for a STATE_GET; 0 otherwise */
    int ctrl_qn;
    unsigned char *ctrl_in;
    size_t ctrl_in_len, ctrl_in_cap;
    int sync_done, sync_status;
    char error[200];
    char id[128];
    long last_frame;
    /* startup/restart happens on a worker thread: the main thread keeps running while a child plugin
     * initialises.  ready is set once the attempt has finished (success or failure); starting stays 1
     * until prot_idle has published the result.  The worker fills the plain fields below before it
     * stores worker_done with release ordering; only the main thread reads them, after acquiring it. */
    pthread_t worker;
    int worker_running;
    atomic_int ready;           /* an open/restart attempt has finished (see start_failed) */
    atomic_int starting;        /* the worker is running, or done and not yet published by prot_idle */
    atomic_int start_failed;
    atomic_int worker_done;
    atomic_int cancel;          /* prot_close: ask the worker to stop waiting on the child */
    atomic_int worker_pid;      /* the child, once spawned: so close can unblock a send/recv */
    int worker_ok;
    char worker_err[200];
    unsigned char *next_state;  /* the state the worker read from a newly opened child */
    size_t next_nstate;
    /* parameters/metadata are staged here by spawn_host and published to pi by prot_idle, so the main
     * thread never sees a half-filled PlugInst during startup */
    PlugParam *next_pinfo;
    double *next_val, *next_aval;
    int next_np;
    int next_in_ch, next_out_ch, next_instrument;
    int next_latency, next_has_gui;
    long next_tail;
    double *restart_vals;       /* values to put back after an async restart */
    int restart_np;
    int was_restart;
} Prot;

extern const PlugOps PLUG_PROTECTED_OPS;
/* The Prot behind a protected instance, or NULL: every other format keeps its own struct in impl, and
 * the plug_* helpers below are called on any plugin (plug_process asks plug_starting of them all). */
static Prot *prot_of(const PlugInst *pi)
{
    return pi && pi->ops == &PLUG_PROTECTED_OPS ? pi->impl : NULL;
}

#define PROT_BLOCK 256           /* fx.c's block: one block of extra latency, reported to PDC */
#define PROT_TIMEOUT_MS 10000.0
#define PROT_OPEN_TIMEOUT_MS 10000.0  /* review minimum; phase 4 moves host open off the main thread */
#define PROT_CLOSE_JOIN_MS 200.0      /* prot_close: let a cancelling worker finish before killing the child */
#define PROT_HB_MS 2000.0
#define PROT_POLL_MS 50
#define PROT_STATE_OLD_MS 5000.0     /* a state request older than this may be replaced by a new one */

static double now_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1000.0 + t.tv_nsec / 1e6;
}

static int send_all(int fd, const void *p, size_t n)
{
    const unsigned char *b = p;
    while (n) {
        ssize_t k = send(fd, b, n, MSG_NOSIGNAL);
        if (k <= 0) return -1;
        b += k; n -= (size_t)k;
    }
    return 0;
}

static void prot_crash(Prot *p, const char *why);
static int prot_gui_open(PlugInst *pi, uintptr_t parent, int *w, int *h);

/* Receive exactly n bytes, watching the child while waiting.  The socket poll is cut into short slices
 * so a hung child is noticed after the heartbeat timeout, not after the whole control-reply timeout.
 * `watch` 0 is the open path: it must not heartbeat (a child may legitimately spend seconds in plugin
 * init), but it still observes `cancel` so prot_close can stop it. */
static int recv_all_watch(Prot *p, int fd, void *dst, size_t n, double limit_ms, int watch)
{
    unsigned char *b = dst;
    double end = now_ms() + limit_ms;
    while (n) {
        if (p && atomic_load_explicit(&p->cancel, memory_order_acquire)) return -1;
        double left = end - now_ms();
        if (left <= 0) return -1;
        struct pollfd pf = {fd, POLLIN, 0};
        int slice = left > PROT_POLL_MS ? PROT_POLL_MS : (left > 1.0 ? (int)left : 1);
        int pr = poll(&pf, 1, slice);
        if (pr < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (pr > 0) {
            ssize_t k = read(fd, b, n);
            if (k <= 0) return -1;
            b += k; n -= (size_t)k;
            continue;
        }
        if (!watch || !p) continue;
        if (p->pid <= 0) { prot_crash(p, "plugin host crashed"); return -1; }
        int st;
        int wr = pp_wait(p->pid, 0, &st);
        if (wr == 1) {
            p->pid = (pp_process)-1;                       /* already reaped: prot_crash must not wait again */
            atomic_store_explicit(&p->worker_pid, 0, memory_order_release);
            prot_crash(p, "plugin host crashed");
            return -1;
        }
        if (p->shm) {
            unsigned long long hb = atomic_load_explicit(&p->shm->main_beat, memory_order_acquire);
            if (!hb) hb = atomic_load_explicit(&p->shm->heartbeat, memory_order_acquire);
            if (hb != p->hb_seen) { p->hb_seen = hb; p->hb_time = now_ms(); }
            int busy = atomic_load_explicit(&p->shm->main_busy, memory_order_acquire);
            if (busy && !p->busy_prev) p->busy_time = now_ms();
            p->busy_prev = busy;
            double limit = busy ? 30000.0 : PROT_HB_MS;
            double since = busy ? p->busy_time : p->hb_time;
            if (now_ms() - since > limit) { prot_crash(p, busy ? "plugin host's long call stopped" : "plugin host stopped responding"); return -1; }
        }
    }
    return 0;
}

static int send_msg(int fd, uint32_t type, const void *p, uint32_t n)
{
    PhMsg m = {type, n};
    return send_all(fd, &m, sizeof m) == 0 && (!n || send_all(fd, p, n) == 0) ? 0 : -1;
}

/* ---- non-blocking control replies ---- */

static void prot_ctrl_reset(Prot *p)
{
    p->ctrl_qn = 0;
    memset(p->ctrl_gen, 0, sizeof p->ctrl_gen);
    p->state_req_gen = p->state_done_gen = 0;
    p->ctrl_in_len = 0;
    p->gui_pending = 0;
    p->gui_wanted = 0;
    p->sync_done = 0;
    p->sync_status = -1;
}

static void prot_ctrl_free(Prot *p)
{
    prot_ctrl_reset(p);
    free(p->ctrl_in);
    p->ctrl_in = NULL;
    p->ctrl_in_cap = 0;
}

static int prot_ctrl_grow(Prot *p, size_t need)
{
    if (need <= p->ctrl_in_cap) return 0;
    size_t cap = p->ctrl_in_cap ? p->ctrl_in_cap : 4096;
    while (cap < need) {
        if (cap > ((size_t)PLUG_STATE_MAX + sizeof(PhStateReply))) { cap = need; break; }
        cap *= 2;
    }
    unsigned char *nb = realloc(p->ctrl_in, cap);
    if (!nb) return -1;
    p->ctrl_in = nb;
    p->ctrl_in_cap = cap;
    return 0;
}

static void prot_ctrl_dispatch(PlugInst *pi, Prot *p, const PhMsg *m, const unsigned char *body)
{
    unsigned char kind = 0;
    unsigned long long gen = 0;
    if (p->ctrl_qn > 0) {
        kind = p->ctrl_q[0];
        gen = p->ctrl_gen[0];
        p->ctrl_qn--;
        memmove(p->ctrl_q, p->ctrl_q + 1, (size_t)p->ctrl_qn);
        memmove(p->ctrl_gen, p->ctrl_gen + 1, (size_t)p->ctrl_qn * sizeof p->ctrl_gen[0]);
    }
    /* Receiving any reply is proof that the child's control thread is still making progress: a slow
     * state or GUI call has just finished, so do not let the old heartbeat time it out. */
    p->hb_time = now_ms();
    if (kind == PROT_REPLY_STATE_GET) {
        if (m->type == PHM_STATE_REPLY && m->len >= sizeof(PhStateReply)) {
            PhStateReply r;
            memcpy(&r, body, sizeof r);
            if (r.status == 0 && r.n <= PLUG_STATE_MAX && m->len == sizeof r + r.n) {
                unsigned char *copy = NULL;
                if (r.n) {
                    copy = malloc(r.n);
                    if (!copy) return;
                    memcpy(copy, body + sizeof r, r.n);
                }
                free(p->state);
                p->state = copy;
                p->nstate = r.n;
            }
        }
        /* The reply is consumed whether or not it was usable: this generation is no longer pending. */
        if (gen > p->state_done_gen) p->state_done_gen = gen;
    } else if (kind == PROT_REPLY_STATE_SET) {
        p->sync_status = -1;
        if (m->type == PHM_STATE_REPLY && m->len >= sizeof(PhStateReply)) {
            PhStateReply r;
            memcpy(&r, body, sizeof r);
            p->sync_status = (int)r.status;
        }
        p->sync_done = 1;
        if (p->sync_status != 0) {
            /* The child rejected the state, but it is still alive and keeps the previous state.  Put
             * the reason on the project ref so the plugin panel can show it. */
            for (int i = 0; MX && i < P.nplugs; i++)
                if (mixer_plugin(MX, i) == pi) {      /* this instance, not another copy of the same plugin */
                    plug_ref_set_error(i, "the plugin rejected its state");
                    break;
                }
        }
    } else if (kind == PROT_REPLY_GUI_OPEN) {
        p->gui_pending = 0;
        p->gui_status = 0;
        p->gui_w = p->gui_h = 0;
        if (m->type == PHM_GUI_REPLY && m->len >= sizeof(PhGuiReply)) {
            PhGuiReply r;
            memcpy(&r, body, sizeof r);
            p->gui_status = (int)r.status;
            p->gui_w = (int)r.w;
            p->gui_h = (int)r.h;
        }
        if (p->gui_wanted && p->gui_status) {
            p->gui_was = 1;
            if (p->gui_w > 0 && p->gui_h > 0) {   /* the plugin's own window size, for a future embedding */
                pi->gui_resize_w = p->gui_w;
                pi->gui_resize_h = p->gui_h;
                pi->gui_resize = 1;
            }
        } else {
            p->gui_was = 0;
            /* The user closed while the open was in flight: the child may have made the window after
             * all, so close it now.  Sending GUI_CLOSE earlier would be ordered before its reply. */
            if (!p->gui_wanted && p->fd >= 0 && !atomic_load_explicit(&p->crashed, memory_order_acquire))
                (void)send_msg(p->fd, PHM_GUI_CLOSE, NULL, 0);
        }
    }
}

/* Read every complete reply already on the control socket, without waiting.  Returns 0 when it would
 * block (or has caught up), -1 on EOF, a socket error or a malformed frame length. */
static int prot_ctrl_pump(PlugInst *pi, Prot *p)
{
    if (!p || p->fd < 0) return -1;
    for (;;) {
        size_t hdr = sizeof(PhMsg);
        if (p->ctrl_in_len < hdr) {
            if (prot_ctrl_grow(p, hdr) != 0) return -1;
            ssize_t k = recv(p->fd, p->ctrl_in + p->ctrl_in_len, hdr - p->ctrl_in_len, MSG_DONTWAIT);
            if (k < 0) {
                if (errno == EINTR) continue;
                if (errno == EAGAIN || errno == EWOULDBLOCK) return 0;
                return -1;
            }
            if (k == 0) return -1;
            p->ctrl_in_len += (size_t)k;
            if (p->ctrl_in_len < hdr) continue;
        }
        PhMsg m;
        memcpy(&m, p->ctrl_in, sizeof m);
        if (m.len > (uint32_t)PLUG_STATE_MAX + (uint32_t)sizeof(PhStateReply)) return -1;
        size_t need = sizeof m + m.len;
        if (prot_ctrl_grow(p, need) != 0) return -1;
        if (p->ctrl_in_len < need) {
            ssize_t k = recv(p->fd, p->ctrl_in + p->ctrl_in_len, need - p->ctrl_in_len, MSG_DONTWAIT);
            if (k < 0) {
                if (errno == EINTR) continue;
                if (errno == EAGAIN || errno == EWOULDBLOCK) return 0;
                return -1;
            }
            if (k == 0) return -1;
            p->ctrl_in_len += (size_t)k;
            if (p->ctrl_in_len < need) continue;
        }
        prot_ctrl_dispatch(pi, p, &m, p->ctrl_in + sizeof m);
        memmove(p->ctrl_in, p->ctrl_in + need, p->ctrl_in_len - need);
        p->ctrl_in_len -= need;
    }
}



/* control replies are small except state; caller frees *body.  p is optional: the open path stays
 * context-free (recv_msg_open) and gets the 10 s cap below. */
static int recv_msg_watch(Prot *p, int fd, uint32_t want, void **body, uint32_t *n, double limit_ms, int watch)
{
    PhMsg m;
    *body = NULL; *n = 0;
    if (recv_all_watch(p, fd, &m, sizeof m, limit_ms, watch) != 0 || m.type != want || m.len > (uint32_t)PLUG_STATE_MAX) return -1;
    if (m.len) {
        *body = malloc(m.len);
        if (!*body) return -1;
        if (recv_all_watch(p, fd, *body, m.len, limit_ms, watch) != 0) { free(*body); *body = NULL; return -1; }
    }
    *n = m.len;
    return 0;
}

static int recv_msg(Prot *p, int fd, uint32_t want, void **body, uint32_t *n, double limit_ms)
{
    return recv_msg_watch(p, fd, want, body, n, limit_ms, 1);
}

/* the open reply: watch for cancellation, but not for heartbeats (the child is still initialising) */
static int recv_msg_open(Prot *p, int fd, uint32_t want, void **body, uint32_t *n, double limit_ms)
{
    return recv_msg_watch(p, fd, want, body, n, limit_ms, 0);
}

static void prot_crash(Prot *p, const char *why)
{
    if (!p) return;
    if (atomic_exchange_explicit(&p->crashed, 1, memory_order_acq_rel)) return;
    p->fade = 0;
    snprintf(p->error, sizeof p->error, "%s", why ? why : "plugin host stopped");
    if (p->offline) plug_child_crash_note(p->id, p->last_frame);
    if (p->pid > 0) {
        pp_kill(p->pid);
        pp_wait(p->pid, 0, NULL);
        p->pid = (pp_process)-1;
        atomic_store_explicit(&p->worker_pid, 0, memory_order_release);
    }
}

static void prot_cleanup(Prot *p)
{
    if (!p) return;
    if (p->pid > 0) { pp_kill(p->pid); pp_wait(p->pid, 0, NULL); p->pid = (pp_process)-1; }
    atomic_store_explicit(&p->worker_pid, 0, memory_order_release);
    pp_close_fd(p->fd);
    p->fd = -1;
    pp_close_fd(p->wake);
    p->wake = -1;
    pp_shm_unmap(p->shm, p->shm_size);
    p->shm = NULL;
    p->shm_name[0] = 0;
    prot_ctrl_free(p);
    free(p->state);
    p->state = NULL;
    p->nstate = 0;
    free(p->next_state);
    p->next_state = NULL;
    p->next_nstate = 0;
    free(p->next_pinfo);
    p->next_pinfo = NULL;
    free(p->next_val);
    p->next_val = NULL;
    free(p->next_aval);
    p->next_aval = NULL;
    p->next_np = 0;
    free(p->restart_vals);
    p->restart_vals = NULL;
    p->restart_np = 0;
}

/* Ask the child for its state and return a malloc'd copy.  Kept separate from read_state so the worker
 * can fill next_state without touching the last good p->state that prot_save may read during startup. */
static int read_state_copy(PlugInst *pi, Prot *p, unsigned char **out, size_t *outn)
{
    (void)pi;
    *out = NULL; *outn = 0;
    if (send_msg(p->fd, PHM_STATE_GET, NULL, 0) != 0) return -1;
    void *b = NULL; uint32_t n = 0;
    if (recv_msg(p, p->fd, PHM_STATE_REPLY, &b, &n, PROT_TIMEOUT_MS) != 0 || n < sizeof(PhStateReply)) {
        free(b); return -1;
    }
    PhStateReply *r = b;
    if (r->status != 0 || r->n > PLUG_STATE_MAX || n != sizeof *r + r->n) { free(b); return -1; }
    unsigned char *copy = r->n ? malloc(r->n) : NULL;
    if (r->n && !copy) { free(b); return -1; }
    if (r->n) memcpy(copy, (unsigned char *)b + sizeof *r, r->n);
    *out = copy;
    *outn = r->n;
    free(b);
    return 0;
}



static int spawn_proc(PlugInst *pi, const PlugInfo *info, char *err, size_t errlen)
{
    Prot *p = pi->impl;
    if (!p) {
        p = calloc(1, sizeof *p); p->fd = -1; p->wake = -1;
        pi->impl = p;
    }
    free(p->next_state);                /* a previous attempt that never got published */
    p->next_state = NULL;
    p->next_nstate = 0;
    free(p->next_pinfo);
    p->next_pinfo = NULL;
    free(p->next_val);
    p->next_val = NULL;
    free(p->next_aval);
    p->next_aval = NULL;
    p->next_np = 0;
    /* a fresh shared block */
    p->shm_size = sizeof(PhShm);
    intptr_t shm_handle = -1;
    if (pp_shm_create(p->shm_size, (void **)&p->shm, &shm_handle) != 0) {
        snprintf(err, errlen, "can't make the protected plugin's shared memory");
        return -1;
    }
    memset(p->shm, 0, p->shm_size);
    atomic_store(&p->shm->magic, PH_MAGIC);
    atomic_store(&p->shm->version, PH_VERSION);
    atomic_store(&p->shm->heartbeat, 0);

    pp_fd wake = -1;
    intptr_t wake_child = -1;
    if (pp_wake_pair(&wake, &wake_child) != 0) {
        pp_shm_unmap(p->shm, p->shm_size); pp_shm_drop(shm_handle); p->shm = NULL;
        snprintf(err, errlen, "can't make the protected plugin's wakeup");
        return -1;
    }
    pp_fd ctrl_parent = -1;
    intptr_t ctrl_child = -1;
    if (pp_ctrl_pair(&ctrl_parent, &ctrl_child) != 0) {
        pp_close_fd(wake); pp_close_fd((pp_fd)wake_child);
        pp_shm_unmap(p->shm, p->shm_size); pp_shm_drop(shm_handle); p->shm = NULL;
        snprintf(err, errlen, "can't make the protected plugin's control socket");
        return -1;
    }
    char exe[1100] = "";
    ssize_t k = readlink("/proc/self/exe", exe, sizeof exe - 1);
    exe[k > 0 ? k : 0] = 0;
    char pidarg[24], shmarg[8], ctrlarg[8], wakearg[8];
    snprintf(pidarg, sizeof pidarg, "%d", (int)getpid());
    snprintf(shmarg, sizeof shmarg, "4");
    snprintf(ctrlarg, sizeof ctrlarg, "3");
    snprintf(wakearg, sizeof wakearg, "5");
    char *argv[] = {exe, "--plugin-host", shmarg, ctrlarg, wakearg, pidarg, NULL};
    pp_process pid = (pp_process)-1;
    int rc = pp_spawn(exe, argv, shm_handle, ctrl_child, wake_child, &pid);
    pp_close_fd((pp_fd)ctrl_child);
    pp_close_fd((pp_fd)wake_child);
    pp_shm_drop(shm_handle);
    if (rc != 0) {
        pp_close_fd(wake); pp_close_fd(ctrl_parent);
        pp_shm_unmap(p->shm, p->shm_size); p->shm = NULL;
        snprintf(err, errlen, "can't start the protected plugin host");
        return -1;
    }
    snprintf(p->id, sizeof p->id, "%s", info->id);
    p->offline = pi->offline;
    p->fd = ctrl_parent;
    p->wake = wake;
    p->pid = pid;
    atomic_store_explicit(&p->worker_pid, pid, memory_order_release);
    p->seq = 0;
    p->hb_seen = p->audio_seen = p->seq_seen = 0;
    p->hb_time = p->audio_time = p->seq_time = p->busy_time = now_ms();
    p->busy_prev = 0;
    p->fade_pos = p->last_n = 0;
    atomic_store_explicit(&p->crashed, 0, memory_order_release);

    return 0;                            /* spawned; the handshake runs on the worker */
}

static int prot_handshake(PlugInst *pi, const PlugInfo *info, const void *state, size_t n, Prot *p,
                          char *err, size_t errlen)
{
    size_t il = strlen(info->id);
    if (il > 127 || n > PLUG_STATE_MAX) {
        snprintf(err, errlen, "the plugin's identity or state is too large");
        return -1;
    }
    size_t pl = strlen(info->path);
    if (pl >= PH_PATH_LIMIT || pl < 1) { snprintf(err, errlen, "the plugin's path is too long"); return -1; }
    PhOpen o = {.magic = PH_MAGIC, .rate = pi->rate, .offline = (uint32_t)pi->offline, .id_len = (uint32_t)il,
                .state_len = (uint32_t)n, .path_len = (uint32_t)pl, .format = (uint32_t)info->format,
                .index = (uint32_t)info->index};
    unsigned char *body = malloc(sizeof o + il + pl + n);
    if (!body) { snprintf(err, errlen, "out of memory"); return -1; }
    memcpy(body, &o, sizeof o);
    memcpy(body + sizeof o, info->id, il);
    memcpy(body + sizeof o + il, info->path, pl);
    if (n) memcpy(body + sizeof o + il + pl, state, n);
    int bad = send_msg(p->fd, PHM_OPEN, body, (uint32_t)(sizeof o + il + pl + n));
    free(body);
    if (bad) { snprintf(err, errlen, "can't send the protected plugin's open message"); return -1; }

    void *rb = NULL; uint32_t rn = 0;
    if (recv_msg_open(p, p->fd, PHM_OPEN_REPLY, &rb, &rn, PROT_OPEN_TIMEOUT_MS) != 0 || rn < sizeof(PhOpenReply)) {
        free(rb);
        snprintf(err, errlen, "the protected plugin host didn't answer within 10 s");
        return -1;
    }
    PhOpenReply *r = rb;
    if (r->magic != PH_MAGIC || r->status != 0) {
        snprintf(err, errlen, "%s", r->error[0] ? r->error : "the protected plugin wouldn't start");
        free(rb);
        return -1;
    }
    if (rn < sizeof *r + r->nparams * sizeof(PhParamWire) || r->nparams > 4096) {
        snprintf(err, errlen, "the protected plugin sent bad parameter data");
        free(rb);
        return -1;
    }
    int np = (int)r->nparams;
    PlugParam *npinfo = calloc((size_t)(np > 0 ? np : 1), sizeof *npinfo);
    double *nval = calloc((size_t)(np > 0 ? np : 1), sizeof *nval);
    double *naval = calloc((size_t)(np > 0 ? np : 1), sizeof *naval);
    if (!npinfo || !nval || !naval) {
        free(npinfo); free(nval); free(naval);
        snprintf(err, errlen, "out of memory");
        free(rb);
        return -1;
    }
    for (uint32_t i = 0; i < r->nparams; i++) {
        PhParamWire w;
        memcpy(&w, (unsigned char *)rb + sizeof *r + (size_t)i * sizeof w, sizeof w);   /* wire is byte-packed */
        snprintf(npinfo[i].name, sizeof npinfo[i].name, "%s", w.name);
        npinfo[i].min = w.min; npinfo[i].max = w.max; npinfo[i].def = w.def;
        npinfo[i].id = w.id; npinfo[i].stepped = (int)w.stepped; npinfo[i].hidden = (int)w.hidden;
        nval[i] = naval[i] = w.current;
    }
    free(p->next_pinfo); free(p->next_val); free(p->next_aval);
    p->next_pinfo = npinfo; p->next_val = nval; p->next_aval = naval; p->next_np = np;
    p->next_in_ch = (int)r->in_ch; p->next_out_ch = (int)r->out_ch; p->next_instrument = (int)r->instrument;
    p->next_latency = (int)r->latency;
    p->next_tail = (long)r->tail;
    p->next_has_gui = (int)r->has_gui;
    p->L = 2;                       /* until the first run knows the callback size: 256 frames */
    p->silent_until = 0;
    if (p->shm) {
        atomic_store(&p->shm->latency, p->next_latency);
        atomic_store(&p->shm->in_ch, p->next_in_ch);
        atomic_store(&p->shm->out_ch, p->next_out_ch);
        atomic_store(&p->shm->instrument, p->next_instrument);
        atomic_store(&p->shm->has_gui, p->next_has_gui);
    }
    free(rb);
    /* Keep this out of p->state: prot_save may read the last good state while we are starting.  prot_idle
     * publishes next_state once the whole attempt succeeds. */
    if (read_state_copy(pi, p, &p->next_state, &p->next_nstate) != 0) {
        snprintf(err, errlen, "the protected plugin couldn't save its state");
        return -1;
    }
    return 0;
}
#endif /* !_WIN32 */

#ifndef _WIN32
/* ---- open/restart on a worker thread ---- */

typedef struct {
    Prot *p;
    PlugInst *pi;
    PlugInfo info;
    unsigned char *state;
    size_t n;
} ProtStart;

/* spawn_host uses pi->impl (p) and fills the worker's staging fields.  It must be the only thread
 * touching the child's socket and shared memory until prot_idle publishes the result. */
static void *prot_start_thread(void *arg)
{
    ProtStart *a = arg;
    Prot *p = a->p;
    p->worker_ok = prot_handshake(a->pi, &a->info, a->state, a->n, p, p->worker_err, sizeof p->worker_err) == 0;
    free(a->state);
    free(a);
    atomic_store_explicit(&p->worker_done, 1, memory_order_release);
    return NULL;
}

static int prot_start_worker(PlugInst *pi, Prot *p, const PlugInfo *info, const void *state, size_t n,
                             char *err, size_t errlen)
{
    ProtStart *a = calloc(1, sizeof *a);
    if (!a) { snprintf(err, errlen, "out of memory"); return -1; }
    a->p = p; a->pi = pi; a->info = *info;
    if (n) {
        a->state = malloc(n);
        if (!a->state) {
            free(a);
            snprintf(err, errlen, "out of memory");
            return -1;
        }
        memcpy(a->state, state, n);
        a->n = n;
    }
    p->worker_ok = 0;
    p->worker_err[0] = 0;
    atomic_store_explicit(&p->worker_done, 0, memory_order_release);
    atomic_store_explicit(&p->cancel, 0, memory_order_release);
    atomic_store_explicit(&p->start_failed, 0, memory_order_release);
    atomic_store_explicit(&p->ready, 0, memory_order_release);
    atomic_store_explicit(&p->starting, 1, memory_order_release);
    if (pthread_create(&p->worker, NULL, prot_start_thread, a) != 0) {
        free(a->state);
        free(a);
        atomic_store_explicit(&p->starting, 0, memory_order_release);
        snprintf(err, errlen, "can't start the protected plugin's worker thread");
        return -1;
    }
    p->worker_running = 1;
    return 0;
}

/* Stop a worker that close (or a restart while one is still running) must not leave behind.  A normal
 * cancellation completes within one poll slice; if the worker is blocked writing a large state or open
 * message, killing the child unblocks it.  Always join, so no thread outlives its Prot. */
static void prot_stop_worker(Prot *p)
{
    if (!p->worker_running) return;
    atomic_store_explicit(&p->cancel, 1, memory_order_release);
    double end = now_ms() + PROT_CLOSE_JOIN_MS;
    while (!atomic_load_explicit(&p->worker_done, memory_order_acquire) && now_ms() < end) {
        struct timespec t = {0, 1000000};
        nanosleep(&t, NULL);
    }
    if (!atomic_load_explicit(&p->worker_done, memory_order_acquire)) {
        int cpid = atomic_load_explicit(&p->worker_pid, memory_order_acquire);
        if (cpid > 0) pp_kill(cpid);
    }
    pthread_join(p->worker, NULL);
    p->worker_running = 0;
}

/* Called from prot_idle (main thread) when the worker has finished.  On success, publish the staged
 * parameters/metadata and state before ready becomes visible to the audio thread. */
static void prot_publish_start(PlugInst *pi, Prot *p)
{
    if (!atomic_load_explicit(&p->worker_done, memory_order_acquire)) return;
    if (p->worker_running) { pthread_join(p->worker, NULL); p->worker_running = 0; }
    int was_restart = p->was_restart;
    if (!p->worker_ok) {
        free(p->next_state); p->next_state = NULL; p->next_nstate = 0;
        free(p->next_pinfo); p->next_pinfo = NULL;
        free(p->next_val); p->next_val = NULL;
        free(p->next_aval); p->next_aval = NULL;
        p->next_np = 0;
        free(p->restart_vals); p->restart_vals = NULL; p->restart_np = 0;
        p->was_restart = 0;
        if (!atomic_load_explicit(&p->crashed, memory_order_acquire))
            prot_crash(p, p->worker_err[0] ? p->worker_err : "the protected plugin wouldn't start");
        atomic_store_explicit(&p->start_failed, 1, memory_order_release);
        atomic_store_explicit(&p->starting, 0, memory_order_release);
        atomic_store_explicit(&p->ready, 1, memory_order_release);
        return;
    }
    free(pi->pinfo); pi->pinfo = p->next_pinfo; p->next_pinfo = NULL;
    free(pi->val); pi->val = p->next_val; p->next_val = NULL;
    free(pi->aval); pi->aval = p->next_aval; p->next_aval = NULL;
    pi->np = p->next_np;
    pi->in_ch = p->next_in_ch; pi->out_ch = p->next_out_ch; pi->instrument = p->next_instrument;
    p->base_latency = p->next_latency;
    p->base_tail = p->next_tail;
    pi->latency = p->base_latency + (pi->offline ? 0 : 2 * PROT_BLOCK);
    p->tail = p->base_tail + (pi->offline ? 0 : 2 * PROT_BLOCK);
    free(p->state);
    p->state = p->next_state; p->nstate = p->next_nstate;
    p->next_state = NULL; p->next_nstate = 0;
    if (was_restart) {
        for (int i = 0; p->restart_vals && i < p->restart_np && i < pi->np; i++)
            pi->val[i] = pi->aval[i] = p->restart_vals[i];
        free(p->restart_vals); p->restart_vals = NULL; p->restart_np = 0;
        pi->npend = 0;
        for (int i = 0; i < pi->np && pi->npend < PLUG_MAX_PEND; i++)
            pi->pend[pi->npend++] = (PlugPend){i, pi->val[i], 0};
        p->was_restart = 0;
    }
    atomic_store_explicit(&p->ready, 1, memory_order_release);
    atomic_store_explicit(&p->starting, 0, memory_order_release);
    if (was_restart && p->gui_was) {
        int w = 0, h = 0;
        prot_gui_open(pi, 0, &w, &h);
    }
}

static void prot_publish_start(PlugInst *pi, Prot *p);

static int prot_open(PlugInst *pi, const PlugInfo *info, const void *state, size_t n, char *err, size_t errlen)
{
    Prot *p = calloc(1, sizeof *p);
    if (!p) { snprintf(err, errlen, "out of memory"); return -1; }
    p->fd = -1; p->wake = -1;
    pi->impl = p;
    /* plugin.c copies aval from val as soon as open returns; give it valid empty arrays while the
     * worker fills the real ones into the staging area. */
    if (plug_params_alloc(pi, 0) != 0) {
        snprintf(err, errlen, "out of memory");
        free(p);
        pi->impl = NULL;
        return -1;
    }
    if (spawn_proc(pi, info, err, errlen) != 0) {
        prot_cleanup(p);
        free(p);
        pi->impl = NULL;
        return -1;
    }
    if (prot_start_worker(pi, p, info, state, n, err, errlen) != 0) {
        prot_stop_worker(p);
        prot_cleanup(p);
        free(p);
        pi->impl = NULL;
        return -1;
    }
    if (pi->offline) {                    /* export has no UI frames to publish the worker result */
        while (!atomic_load_explicit(&p->worker_done, memory_order_acquire)) {
            struct timespec ts = {0, 1000000};
            nanosleep(&ts, NULL);
        }
        prot_publish_start(pi, p);
    }
    return 0;
}

static void prot_close(PlugInst *pi)
{
    Prot *p = pi->impl;
    if (!p) return;
    prot_stop_worker(p);
    if (p->fd >= 0) send_msg(p->fd, PHM_CLOSE, NULL, 0);
    if (p->pid > 0) {
        for (int i = 0; i < 50; i++) {
            if (pp_wait(p->pid, 0, NULL) == 1) { p->pid = (pp_process)-1; break; }
            struct timespec t = {0, 1000000}; nanosleep(&t, NULL);
        }
        if (p->pid > 0) { pp_kill(p->pid); pp_wait(p->pid, 0, NULL); p->pid = (pp_process)-1; }
    }
    prot_cleanup(p);
    free(p);
    pi->impl = NULL;
}

static void prot_run(PlugInst *pi, int k, int n0, int n1, int first)
{
    Prot *p = pi->impl;
    if (!p || !atomic_load_explicit(&p->ready, memory_order_acquire) || !p->shm) {
        /* starting or restarting: silence, and no child, shared memory or underrun accounting touched */
        for (int c = 0; c < 2; c++) for (int i = 0; i < k; i++) pi->out[c][i] = 0;
        return;
    }
    if (atomic_load_explicit(&p->crashed, memory_order_acquire)) {
        /* one fade of the last good block, then zeros: never repeat the stale block every callback */
        for (int c = 0; c < 2; c++)
            for (int i = 0; i < k; i++) {
                int at = p->fade_pos + i;
                float g = at < 256 ? 1.0f - at / 256.0f : 0.0f;
                pi->out[c][i] = i < p->last_n ? p->last[c][i] * g : 0.0f;
            }
        p->fade_pos += k;
        return;
    }
    /* The child processes a whole callback of k frames.  Let the parent read L blocks behind, where
     * L is the callback's 256-frame blocks plus one: the child has had L callbacks to finish by then. */
    int cb = pi->cb_frames > 0 ? pi->cb_frames : plug_live_callback_frames();   /* a test may set its own */
    if (cb < k) cb = k;
    if (cb < PROT_BLOCK) cb = PROT_BLOCK;
    int L = (cb + PROT_BLOCK - 1) / PROT_BLOCK + 1;
    if (L > PH_BUFS - 2) L = PH_BUFS - 2;   /* leave two ring slots for the blocks just written */
    if (L > 6) L = 6;
    unsigned N = ++p->seq, b = N % PH_BUFS;
    if (N == 1) {                           /* first run: startup silence, not a re-arm */
        p->L = L;
        p->silent_until = pi->offline ? 0 : (int)(N + (unsigned)L);
        pi->latency = p->base_latency + (pi->offline ? 0 : L * PROT_BLOCK);
        p->tail = p->base_tail + (pi->offline ? 0 : L * PROT_BLOCK);
    } else if (L != p->L) {                 /* a real device buffer change: re-arm visibly */
        p->L = L;
        p->silent_until = pi->offline ? 0 : (int)(N + (unsigned)L);
        p->rearms++;
        p->rearm_blocks += L;
        pi->latency = p->base_latency + (pi->offline ? 0 : L * PROT_BLOCK);
        p->tail = p->base_tail + (pi->offline ? 0 : L * PROT_BLOCK);
    }
    p->last_frame = pi->song_frame;
    PhShm *s = p->shm;
    uint32_t ec = 0;
    for (int i = n0; i < n1 && ec < PH_MAX_EVENTS; i++) {
        PhEvent *e = &s->ev[b][ec++];
        e->frame = (uint32_t)(pi->notes[i].frame < 0 ? 0 : pi->notes[i].frame >= k ? k - 1 : pi->notes[i].frame);
        e->kind = PH_EV_NOTE; e->key = (uint16_t)pi->notes[i].key; e->on = (uint16_t)(pi->notes[i].on != 0);
        e->vel = pi->notes[i].vel; e->param = 0; e->val = 0;
    }
    if (first)
        for (int i = 0; i < pi->npend && ec < PH_MAX_EVENTS; i++) {
            PhEvent *e = &s->ev[b][ec++];
            e->frame = (uint32_t)(pi->pend[i].frame < 0 ? 0 : pi->pend[i].frame >= k ? k - 1 : pi->pend[i].frame);
            e->kind = PH_EV_PARAM; e->param = (uint32_t)pi->pend[i].param; e->val = pi->pend[i].v;
        }
    s->ev_n[b] = ec;
    for (int c = 0; c < 2; c++) {
        int src = c;
        if (pi->in_ch == 1 && c == 1) src = 0;
        for (int i = 0; i < k; i++) s->in[b][c][i] = pi->in[src][i];
    }
    s->frames = (uint32_t)k;
    s->bpm = pi->bpm;
    s->beats = pi->beats;
    s->song_frame = pi->song_frame;
    s->playing = pi->playing;
    atomic_store_explicit(&s->seq_in, N, memory_order_release);
    if (p->wake >= 0) { uint64_t one = 1; (void)write(p->wake, &one, sizeof one); }
    if (pi->offline) {
        double end = now_ms() + 30000.0;
        while (atomic_load_explicit(&s->seq_out, memory_order_acquire) < N) {
            if (p->pid > 0 && pp_wait(p->pid, 0, NULL) == 1) {
                p->pid = -1; prot_crash(p, "plugin host crashed"); break;
            }
            unsigned long long hb = atomic_load_explicit(&s->main_beat, memory_order_acquire);
            unsigned long long ab = atomic_load_explicit(&s->audio_beat, memory_order_acquire);
            if (hb && hb != p->hb_seen) { p->hb_seen = hb; p->hb_time = now_ms(); }
            if (!ab) ab = hb;
            if (ab != p->audio_seen) { p->audio_seen = ab; p->audio_time = now_ms(); }
            if (now_ms() - p->audio_time > PROT_HB_MS) { prot_crash(p, "plugin audio thread stopped responding"); break; }
            if (now_ms() > end) { prot_crash(p, "the plugin host didn't finish an offline block"); break; }
            struct timespec t = {0, 100000}; nanosleep(&t, NULL);
        }
        if (atomic_load_explicit(&p->crashed, memory_order_acquire)) {
            for (int c = 0; c < 2; c++) for (int i = 0; i < k; i++) pi->out[c][i] = 0;
            return;
        }
        for (int c = 0; c < 2; c++) for (int i = 0; i < k; i++) pi->out[c][i] = s->out[b][c][i];
    } else if (N <= (unsigned)p->silent_until) {
        /* startup or a buffer-size change: silence, not a missed deadline */
        for (int c = 0; c < 2; c++) for (int i = 0; i < k; i++) pi->out[c][i] = 0;
    } else {
        unsigned src = N - (unsigned)p->L;
        if (atomic_load_explicit(&s->seq_out, memory_order_acquire) >= src) {
            unsigned prev = src % PH_BUFS;
            for (int c = 0; c < 2; c++) for (int i = 0; i < k; i++) pi->out[c][i] = s->out[prev][c][i];
            p->last_n = k;                  /* the block actually output, after the latency shift */
            for (int c = 0; c < 2; c++) for (int i = 0; i < k; i++) p->last[c][i] = pi->out[c][i];
        } else {
            p->underruns++;                 /* the child missed the deadline for the block we need */
            for (int c = 0; c < 2; c++) for (int i = 0; i < k; i++) pi->out[c][i] = 0;
        }
    }
}

/* Queue an asynchronous STATE_GET and return the generation it was given (0 if it was not sent).
 * Its reply is matched in prot_ctrl_dispatch, so an older request's reply can be consumed without
 * being mistaken for this one. */
static unsigned long long prot_state_get(Prot *p)
{
    if (!p || p->fd < 0 || p->ctrl_qn >= PROT_CTRL_Q) return 0;
    if (send_msg(p->fd, PHM_STATE_GET, NULL, 0) != 0) return 0;
    unsigned long long gen = ++p->state_req_gen;
    int at = p->ctrl_qn++;
    p->ctrl_q[at] = PROT_REPLY_STATE_GET;
    p->ctrl_gen[at] = gen;
    p->state_time = now_ms();
    return gen;
}

/* A malloc'd copy of the last good state (NULL for a plugin that keeps none). */
static unsigned char *prot_state_copy(Prot *p, size_t *n)
{
    *n = 0;
    if (!p->state) return NULL;
    unsigned char *copy = malloc(p->nstate ? p->nstate : 1);
    if (!copy) return NULL;
    if (p->nstate) memcpy(copy, p->state, p->nstate);
    *n = p->nstate;
    return copy;
}

static unsigned char *prot_save(PlugInst *pi, size_t *n)
{
    *n = 0;
    Prot *p = pi->impl;
    if (!p) return NULL;
    /* Ask for a fresh state without waiting.  While starting/restarting the worker owns the socket, and a
     * crashed host cannot answer, so both just hand back the last good state. */
    if (atomic_load_explicit(&p->ready, memory_order_acquire) &&
        !atomic_load_explicit(&p->starting, memory_order_acquire) &&
        !atomic_load_explicit(&p->crashed, memory_order_acquire) && p->fd >= 0) {
        /* Use a reply that is already here before asking again; this costs nothing and keeps a save
         * taken between two idle frames as fresh as the socket allows. */
        struct pollfd pf = {p->fd, POLLIN, 0};
        int pr;
        do pr = poll(&pf, 1, 0); while (pr < 0 && errno == EINTR);
        if (pr > 0) (void)prot_ctrl_pump(pi, p);
        /* Autosave coalesces while any request is pending; after PROT_STATE_OLD_MS it asks again in
         * case a reply was lost.  An explicit Save bypasses this and always asks below. */
        if ((p->state_req_gen == p->state_done_gen || now_ms() - p->state_time > PROT_STATE_OLD_MS) &&
            p->ctrl_qn < PROT_CTRL_Q)
            (void)prot_state_get(p);
    }
    return prot_state_copy(p, n);
}

/* Explicit Save: ask for a fresh state and wait at most ms for that request's reply, then fall back to
 * the last good copy.  Autosave never calls this.  Asking even when an autosave STATE_GET is still in
 * flight is the point: the older reply must not satisfy the Save. */
static unsigned char *prot_save_wait(PlugInst *pi, size_t *n, int ms)
{
    *n = 0;
    Prot *p = pi ? pi->impl : NULL;
    if (!p) return NULL;
    if (atomic_load_explicit(&p->ready, memory_order_acquire) &&
        !atomic_load_explicit(&p->starting, memory_order_acquire) &&
        !atomic_load_explicit(&p->crashed, memory_order_acquire) && p->fd >= 0) {
        unsigned long long gen = prot_state_get(p);
        double end = now_ms() + (ms > 0 ? ms : 0);
        while (gen && p->state_done_gen < gen && now_ms() < end) {
            struct pollfd pf = {p->fd, POLLIN, 0};
            int pr;
            do pr = poll(&pf, 1, 10); while (pr < 0 && errno == EINTR);
            if (pr > 0 && prot_ctrl_pump(pi, p) != 0) break;
        }
    }
    return prot_state_copy(p, n);
}

static int prot_set_state(PlugInst *pi, const void *data, size_t n, char *err, size_t errlen)
{
    Prot *p = pi->impl;
    if (!p || atomic_load_explicit(&p->starting, memory_order_acquire) ||
        !atomic_load_explicit(&p->ready, memory_order_acquire) ||
        atomic_load_explicit(&p->crashed, memory_order_acquire)) {
        snprintf(err, errlen, p && atomic_load_explicit(&p->starting, memory_order_acquire) ?
                 "the plugin is starting" : "the plugin is offline");
        return -1;
    }
    if (n > PLUG_STATE_MAX) { snprintf(err, errlen, "state is too large"); return -1; }
    if (p->ctrl_qn >= PROT_CTRL_Q) { snprintf(err, errlen, "the plugin host is busy"); return -1; }
    uint32_t len = (uint32_t)(sizeof(PhStateReply) + n);
    PhStateReply h = {0, (uint32_t)n};
    unsigned char *body = malloc(len);
    if (!body) { snprintf(err, errlen, "out of memory"); return -1; }
    memcpy(body, &h, sizeof h); if (n) memcpy(body + sizeof h, data, n);
    p->sync_done = 0;
    p->sync_status = -1;
    int bad = send_msg(p->fd, PHM_STATE_SET, body, len);
    free(body);
    if (bad) { snprintf(err, errlen, "the plugin host stopped"); return -1; }
    p->ctrl_q[p->ctrl_qn++] = PROT_REPLY_STATE_SET;
    return 0;   /* accepted; the ordered reply is collected by prot_idle, never a UI wait */
}

static int prot_value_text(const PlugInst *pi, int i, double v, char *buf, size_t n)
{
    (void)pi; (void)i;
    snprintf(buf, n, "%.2f", v);
    return 1;
}

static void prot_idle(PlugInst *pi)
{
    Prot *p = pi->impl;
    if (!p) return;
    if (atomic_load_explicit(&p->starting, memory_order_acquire)) return;   /* mixer_plugins_sync publishes under its lock */
    if (!atomic_load_explicit(&p->ready, memory_order_acquire)) return;
    if (p->pid > 0) {
        int st;
        int wr = pp_wait(p->pid, 0, &st);
        if (wr == 1) {
            p->pid = (pp_process)-1;
            prot_crash(p, WIFSIGNALED(st) ? "plugin host crashed" : "plugin host exited");
        }
    }
    /* Collect state/GUI replies without ever waiting for one.  This runs before the heartbeat check: a
     * reply that just arrived proves a long state/GUI call finished, and prot_ctrl_dispatch refreshes
     * hb_time for it. */
    if (!atomic_load_explicit(&p->crashed, memory_order_acquire) && p->fd >= 0) {
        struct pollfd pf = {p->fd, POLLIN, 0};
        int pr;
        do pr = poll(&pf, 1, 0); while (pr < 0 && errno == EINTR);
        if (pr < 0) {
            prot_crash(p, "plugin host's control socket failed");
        } else if (pr > 0 && prot_ctrl_pump(pi, p) != 0) {
            prot_crash(p, "plugin host closed its control socket");
        }
    }
    if (!atomic_load_explicit(&p->crashed, memory_order_acquire) && p->shm) {
        unsigned long long hb = atomic_load_explicit(&p->shm->main_beat, memory_order_acquire);
        unsigned long long ab = atomic_load_explicit(&p->shm->audio_beat, memory_order_acquire);
        if (!hb) hb = atomic_load_explicit(&p->shm->heartbeat, memory_order_acquire);
        if (hb && hb != p->hb_seen) { p->hb_seen = hb; p->hb_time = now_ms(); }
        if (!ab) ab = hb;
        if (ab != p->audio_seen) { p->audio_seen = ab; p->audio_time = now_ms(); }
        int busy = atomic_load_explicit(&p->shm->main_busy, memory_order_acquire);
        if (busy && !p->busy_prev) p->busy_time = now_ms();
        p->busy_prev = busy;
        double limit = busy ? 30000.0 : PROT_HB_MS;
        double since = busy ? p->busy_time : p->hb_time;
        if (now_ms() - since > limit) prot_crash(p, busy ? "plugin host's long call stopped" : "plugin host's main thread stopped");
        if (!atomic_load_explicit(&p->crashed, memory_order_acquire) && now_ms() - p->audio_time > PROT_HB_MS)
            prot_crash(p, "plugin host's audio thread stopped");
        unsigned seq = atomic_load_explicit(&p->shm->seq_in, memory_order_acquire);
        if (seq != p->seq_seen) { p->seq_seen = seq; p->seq_time = now_ms(); }
        if (!atomic_load_explicit(&p->crashed, memory_order_acquire) && seq > 0 &&
            atomic_load_explicit(&p->shm->seq_out, memory_order_acquire) < seq &&
            now_ms() - p->seq_time > PROT_HB_MS)
            prot_crash(p, "plugin host's audio thread is stuck");
        unsigned head = atomic_load_explicit(&p->shm->fb_head, memory_order_acquire);
        unsigned tail = atomic_load_explicit(&p->shm->fb_tail, memory_order_acquire);
        while (tail != head) {
            PhEvent *e = &p->shm->fb[tail % PH_MAX_FEEDBACK];
            if (e->kind == PH_EV_PARAM) {
                int k = plug_param_index(pi, e->param);
                if (k >= 0) pi->val[k] = e->val;   /* the interface's copy; the audio thread has its own */
            } else if (e->kind == PH_EV_RESTART) atomic_store(&pi->want_restart, 1);
            tail++;
        }
        atomic_store_explicit(&p->shm->fb_tail, tail, memory_order_release);
    }
}

static void prot_stop(PlugInst *pi) { (void)pi; }

static int prot_restart(PlugInst *pi)
{
    Prot *p = pi->impl;
    if (!p) return 0;
    prot_stop_worker(p);                 /* a start still in flight: cancel it before replacing it */
    free(p->next_state); p->next_state = NULL; p->next_nstate = 0;
    free(p->next_pinfo); p->next_pinfo = NULL;
    free(p->next_val); p->next_val = NULL;
    free(p->next_aval); p->next_aval = NULL;
    p->next_np = 0;
    int np = pi->np;
    double *vals = NULL;
    if (np > 0) {
        vals = malloc((size_t)np * sizeof *vals);
        if (vals) for (int i = 0; i < np; i++) vals[i] = pi->val[i];
    }
    free(p->restart_vals);
    p->restart_vals = vals;
    p->restart_np = vals ? np : 0;
    if (p->pid > 0) {
        pp_kill(p->pid);
        pp_wait(p->pid, 0, NULL);
        p->pid = (pp_process)-1;
        atomic_store_explicit(&p->worker_pid, 0, memory_order_release);
    }
    pp_close_fd(p->fd); p->fd = -1;
    prot_ctrl_reset(p);                  /* old replies die with the old control socket */
    pp_close_fd(p->wake); p->wake = -1;
    pp_shm_unmap(p->shm, p->shm_size); p->shm = NULL;
    p->shm_name[0] = 0;
    atomic_store_explicit(&p->crashed, 0, memory_order_release);
    p->fade = 0; p->fade_pos = 0; p->last_n = 0; p->seq = 0;
    p->was_restart = 1;
    PlugInfo info;
    memset(&info, 0, sizeof info);
    snprintf(info.id, sizeof info.id, "%s", pi->id);
    int idx = plug_find(pi->id);
    if (idx >= 0) info = *plug_info(idx);
    char err[200] = "";
    if (spawn_proc(pi, &info, err, sizeof err) != 0 ||
        prot_start_worker(pi, p, &info, p->state, p->nstate, err, sizeof err) != 0) {
        prot_crash(p, err);
        atomic_store_explicit(&p->start_failed, 1, memory_order_release);
        atomic_store_explicit(&p->ready, 1, memory_order_release);
        free(p->restart_vals); p->restart_vals = NULL; p->restart_np = 0;
        p->was_restart = 0;
        return 0;
    }
    return 1;                            /* immediately: the worker opens it and prot_idle publishes */
}

static void prot_flush(PlugInst *pi) { (void)pi; }

static long prot_tail(PlugInst *pi)
{
    Prot *p = pi->impl;
    if (!p || !atomic_load_explicit(&p->ready, memory_order_acquire)) return 0;
    return p->tail;
}

static int prot_gui_open(PlugInst *pi, uintptr_t parent, int *w, int *h)
{
    (void)parent;
    Prot *p = pi->impl;
    *w = *h = 0;
    if (!p || !atomic_load_explicit(&p->ready, memory_order_acquire) ||
        atomic_load_explicit(&p->starting, memory_order_acquire) ||
        atomic_load_explicit(&p->crashed, memory_order_acquire)) return 0;
    p->gui_wanted = 1;
    if (!p->gui_pending && p->fd >= 0 && p->ctrl_qn < PROT_CTRL_Q) {
        if (send_msg(p->fd, PHM_GUI_OPEN, NULL, 0) != 0) {
            prot_crash(p, "plugin host stopped");
            return 0;
        }
        p->ctrl_q[p->ctrl_qn++] = PROT_REPLY_GUI_OPEN;
        p->gui_pending = 1;
        p->gui_status = 0;
        p->gui_w = p->gui_h = 0;
    }
    return 1;   /* accepted now; prot_idle records the child's result when GUI_REPLY arrives */
}

static void prot_gui_close(PlugInst *pi)
{
    Prot *p = pi->impl;
    if (!p) return;
    p->gui_was = 0;
    p->gui_wanted = 0;
    /* If an open is still in flight, close after its reply: a GUI_CLOSE sent now would arrive after
     * the GUI_OPEN and hide/destroy the window the user just asked to close. */
    if (!p->gui_pending &&
        atomic_load_explicit(&p->ready, memory_order_acquire) &&
        !atomic_load_explicit(&p->starting, memory_order_acquire) &&
        !atomic_load_explicit(&p->crashed, memory_order_acquire) && p->fd >= 0)
        send_msg(p->fd, PHM_GUI_CLOSE, NULL, 0);
}
static int prot_gui_resizable(PlugInst *pi) { (void)pi; return 0; }
static void prot_gui_set_size(PlugInst *pi, int *w, int *h) { (void)pi; (void)w; (void)h; }
static int prot_has_gui(PlugInst *pi)
{
    Prot *p = pi->impl;
    if (!p || !atomic_load_explicit(&p->ready, memory_order_acquire) || !p->shm ||
        atomic_load_explicit(&p->crashed, memory_order_acquire)) return 0;
    return atomic_load(&p->shm->has_gui) ? 2 : 0;   /* 2: a window of its own, in the child */
}

const PlugOps PLUG_PROTECTED_OPS = {.open = prot_open, .close = prot_close, .run = prot_run, .save = prot_save,
                                    .set_state = prot_set_state, .value_text = prot_value_text, .idle = prot_idle,
                                    .stop = prot_stop, .restart = prot_restart, .flush = prot_flush, .tail = prot_tail,
                                    .gui_open = prot_gui_open, .gui_close = prot_gui_close, .gui_resizable = prot_gui_resizable,
                                    .gui_set_size = prot_gui_set_size, .has_gui = prot_has_gui};
#endif /* !_WIN32 */

#ifdef _WIN32

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>

#define PROT_CTRL_Q 32
enum { PROT_REPLY_STATE_GET = 1, PROT_REPLY_STATE_SET, PROT_REPLY_GUI_OPEN };

typedef struct {
    pp_fd fd;
    pp_fd wake;
    pp_process proc;            /* NULL when the child has exited or was never started */
    int pid;                    /* diagnostics only; pp_process owns the handles */
    PhShm *shm;
    size_t shm_size;
    unsigned seq;
    unsigned long long hb_seen;
    unsigned long long audio_seen;
    unsigned long long seq_seen;
    double hb_time, audio_time, seq_time, busy_time;
    int busy_prev;
    atomic_int crashed;
    int fade, underruns;
    int offline;
    int fade_pos, last_n;
    float last[2][PLUG_MAX_FRAMES];
    int gui_was;
    long tail;
    int L;
    int rearms, rearm_blocks;
    int silent_until;
    int base_latency;
    long base_tail;
    unsigned char *state;
    size_t nstate;
    unsigned long long state_req_gen, state_done_gen;
    double state_time;
    int gui_pending, gui_wanted, gui_status, gui_w, gui_h;
    unsigned char ctrl_q[PROT_CTRL_Q];
    unsigned long long ctrl_gen[PROT_CTRL_Q];
    int ctrl_qn;
    unsigned char *ctrl_in;
    size_t ctrl_in_len, ctrl_in_cap;
    int sync_done, sync_status;
    char error[200];
    char id[128];
    long last_frame;
    HANDLE worker;
    int worker_running;
    atomic_int ready;
    atomic_int starting;
    atomic_int start_failed;
    atomic_int worker_done;
    atomic_int cancel;
    atomic_uintptr_t worker_proc;
    int worker_ok;
    char worker_err[200];
    unsigned char *next_state;
    size_t next_nstate;
    PlugParam *next_pinfo;
    double *next_val, *next_aval;
    int next_np;
    int next_in_ch, next_out_ch, next_instrument;
    int next_latency, next_has_gui;
    long next_tail;
    double *restart_vals;
    int restart_np;
    int was_restart;
} Prot;

extern const PlugOps PLUG_PROTECTED_OPS;

static Prot *prot_of(const PlugInst *pi)
{
    return pi && pi->ops == &PLUG_PROTECTED_OPS ? pi->impl : NULL;
}

#define PROT_BLOCK 256
#define PROT_TIMEOUT_MS 10000.0
#define PROT_OPEN_TIMEOUT_MS 10000.0
#define PROT_CLOSE_JOIN_MS 200.0
#define PROT_SEND_MS 2000          /* no main-thread control send may wait longer than this */
#define PROT_CLOSE_SEND_MS 500     /* close is a UI path: never wait the full send timeout */
#define PROT_HB_MS 2000.0
#define PROT_POLL_MS 50
#define PROT_STATE_OLD_MS 5000.0

static double now_ms(void) { return (double)GetTickCount64(); }

static int send_all(pp_fd fd, const void *p, size_t n, int timeout_ms)
{
    const unsigned char *b = p;
    DWORD start = GetTickCount();
    while (n) {
        long k = pp_ctrl_write(fd, b, n);
        if (k > 0) { b += k; n -= (size_t)k; continue; }
        if (k < 0 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK)) {
            if ((int)(GetTickCount() - start) >= timeout_ms) return -1;
            Sleep(1);
            continue;
        }
        return -1;
    }
    return 0;
}

static void prot_crash(Prot *p, const char *why);
static int prot_gui_open(PlugInst *pi, uintptr_t parent, int *w, int *h);

static int recv_all_watch(Prot *p, pp_fd fd, void *dst, size_t n, double limit_ms, int watch)
{
    unsigned char *b = dst;
    double end = now_ms() + limit_ms;
    while (n) {
        if (p && atomic_load_explicit(&p->cancel, memory_order_acquire)) return -1;
        double left = end - now_ms();
        if (left <= 0) return -1;
        int slice = left > PROT_POLL_MS ? PROT_POLL_MS : (left > 1.0 ? (int)left : 1);
        int pr = pp_ctrl_wait(fd, slice);
        if (pr < 0) return -1;
        if (pr > 0) {
            long k = pp_ctrl_read(fd, b, n);
            if (k < 0) {
                if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) continue;
                return -1;
            }
            if (k == 0) return -1;
            b += k; n -= (size_t)k;
            continue;
        }
        if (!watch || !p) continue;
        if (!p->proc) { prot_crash(p, "plugin host crashed"); return -1; }
        int st;
        int wr = pp_wait(p->proc, 0, &st);
        if (wr == 1) {
            pp_close_process(p->proc);
            p->proc = NULL;
            p->pid = 0;
            atomic_store_explicit(&p->worker_proc, 0, memory_order_release);
            prot_crash(p, "plugin host crashed");
            return -1;
        }
        if (p->shm) {
            unsigned long long hb = atomic_load_explicit(&p->shm->main_beat, memory_order_acquire);
            if (!hb) hb = atomic_load_explicit(&p->shm->heartbeat, memory_order_acquire);
            if (hb != p->hb_seen) { p->hb_seen = hb; p->hb_time = now_ms(); }
            int busy = atomic_load_explicit(&p->shm->main_busy, memory_order_acquire);
            if (busy && !p->busy_prev) p->busy_time = now_ms();
            p->busy_prev = busy;
            double limit = busy ? 30000.0 : PROT_HB_MS;
            double since = busy ? p->busy_time : p->hb_time;
            if (now_ms() - since > limit) {
                prot_crash(p, busy ? "plugin host's long call stopped" : "plugin host stopped responding");
                return -1;
            }
        }
    }
    return 0;
}

static int send_msg_timeout(pp_fd fd, uint32_t type, const void *p, uint32_t n, int timeout_ms)
{
    PhMsg m = {type, n};
    return send_all(fd, &m, sizeof m, timeout_ms) == 0 &&
           (!n || send_all(fd, p, n, timeout_ms) == 0) ? 0 : -1;
}

static int send_msg(pp_fd fd, uint32_t type, const void *p, uint32_t n)
{
    return send_msg_timeout(fd, type, p, n, PROT_SEND_MS);
}

static void prot_ctrl_reset(Prot *p)
{
    p->ctrl_qn = 0;
    memset(p->ctrl_gen, 0, sizeof p->ctrl_gen);
    p->state_req_gen = p->state_done_gen = 0;
    p->ctrl_in_len = 0;
    p->gui_pending = 0;
    p->gui_wanted = 0;
    p->sync_done = 0;
    p->sync_status = -1;
}

static void prot_ctrl_free(Prot *p)
{
    prot_ctrl_reset(p);
    free(p->ctrl_in);
    p->ctrl_in = NULL;
    p->ctrl_in_cap = 0;
}

static int prot_ctrl_grow(Prot *p, size_t need)
{
    if (need <= p->ctrl_in_cap) return 0;
    size_t cap = p->ctrl_in_cap ? p->ctrl_in_cap : 4096;
    while (cap < need) {
        if (cap > ((size_t)PLUG_STATE_MAX + sizeof(PhStateReply))) { cap = need; break; }
        cap *= 2;
    }
    unsigned char *nb = realloc(p->ctrl_in, cap);
    if (!nb) return -1;
    p->ctrl_in = nb;
    p->ctrl_in_cap = cap;
    return 0;
}

static void prot_ctrl_dispatch(PlugInst *pi, Prot *p, const PhMsg *m, const unsigned char *body)
{
    unsigned char kind = 0;
    unsigned long long gen = 0;
    if (p->ctrl_qn > 0) {
        kind = p->ctrl_q[0];
        gen = p->ctrl_gen[0];
        p->ctrl_qn--;
        memmove(p->ctrl_q, p->ctrl_q + 1, (size_t)p->ctrl_qn);
        memmove(p->ctrl_gen, p->ctrl_gen + 1, (size_t)p->ctrl_qn * sizeof p->ctrl_gen[0]);
    }
    p->hb_time = now_ms();
    if (kind == PROT_REPLY_STATE_GET) {
        if (m->type == PHM_STATE_REPLY && m->len >= sizeof(PhStateReply)) {
            PhStateReply r;
            memcpy(&r, body, sizeof r);
            if (r.status == 0 && r.n <= PLUG_STATE_MAX && m->len == sizeof r + r.n) {
                unsigned char *copy = NULL;
                if (r.n) {
                    copy = malloc(r.n);
                    if (!copy) return;
                    memcpy(copy, body + sizeof r, r.n);
                }
                free(p->state);
                p->state = copy;
                p->nstate = r.n;
            }
        }
        if (gen > p->state_done_gen) p->state_done_gen = gen;
    } else if (kind == PROT_REPLY_STATE_SET) {
        p->sync_status = -1;
        if (m->type == PHM_STATE_REPLY && m->len >= sizeof(PhStateReply)) {
            PhStateReply r;
            memcpy(&r, body, sizeof r);
            p->sync_status = (int)r.status;
        }
        p->sync_done = 1;
        if (p->sync_status != 0) {
            for (int i = 0; MX && i < P.nplugs; i++)
                if (mixer_plugin(MX, i) == pi) {
                    plug_ref_set_error(i, "the plugin rejected its state");
                    break;
                }
        }
    } else if (kind == PROT_REPLY_GUI_OPEN) {
        p->gui_pending = 0;
        p->gui_status = 0;
        p->gui_w = p->gui_h = 0;
        if (m->type == PHM_GUI_REPLY && m->len >= sizeof(PhGuiReply)) {
            PhGuiReply r;
            memcpy(&r, body, sizeof r);
            p->gui_status = (int)r.status;
            p->gui_w = (int)r.w;
            p->gui_h = (int)r.h;
        }
        if (p->gui_wanted && p->gui_status) {
            p->gui_was = 1;
            if (p->gui_w > 0 && p->gui_h > 0) {
                pi->gui_resize_w = p->gui_w;
                pi->gui_resize_h = p->gui_h;
                pi->gui_resize = 1;
            }
        } else {
            p->gui_was = 0;
            if (!p->gui_wanted && p->fd != -1 && !atomic_load_explicit(&p->crashed, memory_order_acquire))
                (void)send_msg(p->fd, PHM_GUI_CLOSE, NULL, 0);
        }
    }
}

static int prot_ctrl_pump(PlugInst *pi, Prot *p)
{
    if (!p || p->fd == -1) return -1;
    for (;;) {
        size_t hdr = sizeof(PhMsg);
        if (p->ctrl_in_len < hdr) {
            if (prot_ctrl_grow(p, hdr) != 0) return -1;
            long k = pp_ctrl_read(p->fd, p->ctrl_in + p->ctrl_in_len, hdr - p->ctrl_in_len);
            if (k < 0) {
                if (errno == EINTR) continue;
                if (errno == EAGAIN || errno == EWOULDBLOCK) return 0;
                return -1;
            }
            if (k == 0) return -1;
            p->ctrl_in_len += (size_t)k;
            if (p->ctrl_in_len < hdr) continue;
        }
        PhMsg m;
        memcpy(&m, p->ctrl_in, sizeof m);
        if (m.len > (uint32_t)PLUG_STATE_MAX + (uint32_t)sizeof(PhStateReply)) return -1;
        size_t need = sizeof m + m.len;
        if (prot_ctrl_grow(p, need) != 0) return -1;
        if (p->ctrl_in_len < need) {
            long k = pp_ctrl_read(p->fd, p->ctrl_in + p->ctrl_in_len, need - p->ctrl_in_len);
            if (k < 0) {
                if (errno == EINTR) continue;
                if (errno == EAGAIN || errno == EWOULDBLOCK) return 0;
                return -1;
            }
            if (k == 0) return -1;
            p->ctrl_in_len += (size_t)k;
            if (p->ctrl_in_len < need) continue;
        }
        prot_ctrl_dispatch(pi, p, &m, p->ctrl_in + sizeof m);
        memmove(p->ctrl_in, p->ctrl_in + need, p->ctrl_in_len - need);
        p->ctrl_in_len -= need;
    }
}

static int recv_msg_watch(Prot *p, pp_fd fd, uint32_t want, void **body, uint32_t *n, double limit_ms, int watch)
{
    PhMsg m;
    *body = NULL; *n = 0;
    if (recv_all_watch(p, fd, &m, sizeof m, limit_ms, watch) != 0 || m.type != want ||
        m.len > (uint32_t)PLUG_STATE_MAX) return -1;
    if (m.len) {
        *body = malloc(m.len);
        if (!*body) return -1;
        if (recv_all_watch(p, fd, *body, m.len, limit_ms, watch) != 0) { free(*body); *body = NULL; return -1; }
    }
    *n = m.len;
    return 0;
}

static int recv_msg(Prot *p, pp_fd fd, uint32_t want, void **body, uint32_t *n, double limit_ms)
{
    return recv_msg_watch(p, fd, want, body, n, limit_ms, 1);
}

static int recv_msg_open(Prot *p, pp_fd fd, uint32_t want, void **body, uint32_t *n, double limit_ms)
{
    return recv_msg_watch(p, fd, want, body, n, limit_ms, 0);
}

static void prot_crash(Prot *p, const char *why)
{
    if (!p) return;
    if (atomic_exchange_explicit(&p->crashed, 1, memory_order_acq_rel)) return;
    p->fade = 0;
    snprintf(p->error, sizeof p->error, "%s", why ? why : "plugin host stopped");
    if (p->offline) plug_child_crash_note(p->id, p->last_frame);
    if (p->proc) {
        pp_kill(p->proc);
        pp_wait(p->proc, -1, NULL);
        pp_close_process(p->proc);
        p->proc = NULL;
        p->pid = 0;
        atomic_store_explicit(&p->worker_proc, 0, memory_order_release);
    }
}

static void prot_cleanup(Prot *p)
{
    if (!p) return;
    if (p->proc) {
        pp_kill(p->proc);
        pp_wait(p->proc, -1, NULL);
        pp_close_process(p->proc);
        p->proc = NULL;
        p->pid = 0;
        atomic_store_explicit(&p->worker_proc, 0, memory_order_release);
    }
    pp_close_fd(p->fd);
    p->fd = -1;
    pp_close_fd(p->wake);
    p->wake = -1;
    pp_shm_unmap(p->shm, p->shm_size);
    p->shm = NULL;
    prot_ctrl_free(p);
    free(p->state);
    p->state = NULL;
    p->nstate = 0;
    free(p->next_state);
    p->next_state = NULL;
    p->next_nstate = 0;
    free(p->next_pinfo);
    p->next_pinfo = NULL;
    free(p->next_val);
    p->next_val = NULL;
    free(p->next_aval);
    p->next_aval = NULL;
    p->next_np = 0;
    free(p->restart_vals);
    p->restart_vals = NULL;
    p->restart_np = 0;
}

static int read_state_copy(PlugInst *pi, Prot *p, unsigned char **out, size_t *outn)
{
    (void)pi;
    *out = NULL; *outn = 0;
    if (send_msg_timeout(p->fd, PHM_STATE_GET, NULL, 0, PROT_TIMEOUT_MS) != 0) return -1;
    void *b = NULL; uint32_t n = 0;
    if (recv_msg(p, p->fd, PHM_STATE_REPLY, &b, &n, PROT_TIMEOUT_MS) != 0 || n < sizeof(PhStateReply)) {
        free(b); return -1;
    }
    PhStateReply *r = b;
    if (r->status != 0 || r->n > PLUG_STATE_MAX || n != sizeof *r + r->n) { free(b); return -1; }
    unsigned char *copy = r->n ? malloc(r->n) : NULL;
    if (r->n && !copy) { free(b); return -1; }
    if (r->n) memcpy(copy, (unsigned char *)b + sizeof *r, r->n);
    *out = copy;
    *outn = r->n;
    free(b);
    return 0;
}

static int spawn_proc(PlugInst *pi, const PlugInfo *info, char *err, size_t errlen)
{
    Prot *p = pi->impl;
    if (!p) {
        p = calloc(1, sizeof *p); p->fd = -1; p->wake = -1;
        pi->impl = p;
    }
    free(p->next_state);
    p->next_state = NULL;
    p->next_nstate = 0;
    free(p->next_pinfo);
    p->next_pinfo = NULL;
    free(p->next_val);
    p->next_val = NULL;
    free(p->next_aval);
    p->next_aval = NULL;
    p->next_np = 0;

    p->shm_size = sizeof(PhShm);
    intptr_t shm_handle = -1;
    if (pp_shm_create(p->shm_size, (void **)&p->shm, &shm_handle) != 0) {
        snprintf(err, errlen, "can't make the protected plugin's shared memory");
        return -1;
    }
    memset(p->shm, 0, p->shm_size);
    atomic_store(&p->shm->magic, PH_MAGIC);
    atomic_store(&p->shm->version, PH_VERSION);
    atomic_store(&p->shm->heartbeat, 0);

    pp_fd wake = -1;
    intptr_t wake_child = -1;
    if (pp_wake_pair(&wake, &wake_child) != 0) {
        pp_shm_unmap(p->shm, p->shm_size); pp_shm_drop(shm_handle); p->shm = NULL;
        snprintf(err, errlen, "can't make the protected plugin's wakeup");
        return -1;
    }
    pp_fd ctrl_parent = -1;
    intptr_t ctrl_child = -1;
    if (pp_ctrl_pair(&ctrl_parent, &ctrl_child) != 0) {
        pp_close_fd(wake); pp_close_fd((pp_fd)wake_child);
        pp_shm_unmap(p->shm, p->shm_size); pp_shm_drop(shm_handle); p->shm = NULL;
        snprintf(err, errlen, "can't make the protected plugin's control pipe");
        return -1;
    }

    char exe[1100] = "";
    if (!GetModuleFileNameA(NULL, exe, sizeof exe)) exe[0] = 0;
    char pidarg[24], shmarg[8], ctrlarg[8], wakearg[8];
    snprintf(pidarg, sizeof pidarg, "%lu", (unsigned long)GetCurrentProcessId());
    snprintf(shmarg, sizeof shmarg, "0");
    snprintf(ctrlarg, sizeof ctrlarg, "0");
    snprintf(wakearg, sizeof wakearg, "0");
    char *argv[] = {exe, "--plugin-host", shmarg, ctrlarg, wakearg, pidarg, NULL};
    pp_process proc = NULL;
    int rc = pp_spawn(exe, argv, shm_handle, ctrl_child, wake_child, &proc);
    pp_close_fd((pp_fd)ctrl_child);
    pp_close_fd((pp_fd)wake_child);
    pp_shm_drop(shm_handle);
    if (rc != 0) {
        pp_close_fd(wake); pp_close_fd(ctrl_parent);
        pp_shm_unmap(p->shm, p->shm_size); p->shm = NULL;
        snprintf(err, errlen, "can't start the protected plugin host");
        return -1;
    }
    snprintf(p->id, sizeof p->id, "%s", info->id);
    p->offline = pi->offline;
    p->fd = ctrl_parent;
    p->wake = wake;
    p->proc = proc;
    p->pid = pp_process_id(proc);
    atomic_store_explicit(&p->worker_proc, (uintptr_t)proc, memory_order_release);
    p->seq = 0;
    p->hb_seen = p->audio_seen = p->seq_seen = 0;
    p->hb_time = p->audio_time = p->seq_time = p->busy_time = now_ms();
    p->busy_prev = 0;
    p->fade_pos = p->last_n = 0;
    atomic_store_explicit(&p->crashed, 0, memory_order_release);
    return 0;
}

static int prot_handshake(PlugInst *pi, const PlugInfo *info, const void *state, size_t n, Prot *p,
                          char *err, size_t errlen)
{
    size_t il = strlen(info->id);
    if (il > 127 || n > PLUG_STATE_MAX) {
        snprintf(err, errlen, "the plugin's identity or state is too large");
        return -1;
    }
    size_t pl = strlen(info->path);
    if (pl >= PH_PATH_LIMIT || pl < 1) { snprintf(err, errlen, "the plugin's path is too long"); return -1; }
    PhOpen o = {.magic = PH_MAGIC, .rate = pi->rate, .offline = (uint32_t)pi->offline, .id_len = (uint32_t)il,
                .state_len = (uint32_t)n, .path_len = (uint32_t)pl, .format = (uint32_t)info->format,
                .index = (uint32_t)info->index};
    unsigned char *body = malloc(sizeof o + il + pl + n);
    if (!body) { snprintf(err, errlen, "out of memory"); return -1; }
    memcpy(body, &o, sizeof o);
    memcpy(body + sizeof o, info->id, il);
    memcpy(body + sizeof o + il, info->path, pl);
    if (n) memcpy(body + sizeof o + il + pl, state, n);
    int bad = send_msg_timeout(p->fd, PHM_OPEN, body, (uint32_t)(sizeof o + il + pl + n), PROT_TIMEOUT_MS);
    free(body);
    if (bad) { snprintf(err, errlen, "can't send the protected plugin's open message"); return -1; }

    void *rb = NULL; uint32_t rn = 0;
    if (recv_msg_open(p, p->fd, PHM_OPEN_REPLY, &rb, &rn, PROT_OPEN_TIMEOUT_MS) != 0 || rn < sizeof(PhOpenReply)) {
        free(rb);
        snprintf(err, errlen, "the protected plugin host didn't answer within 10 s");
        return -1;
    }
    PhOpenReply *r = rb;
    if (r->magic != PH_MAGIC || r->status != 0) {
        snprintf(err, errlen, "%s", r->error[0] ? r->error : "the protected plugin wouldn't start");
        free(rb);
        return -1;
    }
    if (rn < sizeof *r + r->nparams * sizeof(PhParamWire) || r->nparams > 4096) {
        snprintf(err, errlen, "the protected plugin sent bad parameter data");
        free(rb);
        return -1;
    }
    int np = (int)r->nparams;
    PlugParam *npinfo = calloc((size_t)(np > 0 ? np : 1), sizeof *npinfo);
    double *nval = calloc((size_t)(np > 0 ? np : 1), sizeof *nval);
    double *naval = calloc((size_t)(np > 0 ? np : 1), sizeof *naval);
    if (!npinfo || !nval || !naval) {
        free(npinfo); free(nval); free(naval);
        snprintf(err, errlen, "out of memory");
        free(rb);
        return -1;
    }
    for (uint32_t i = 0; i < r->nparams; i++) {
        PhParamWire w;
        memcpy(&w, (unsigned char *)rb + sizeof *r + (size_t)i * sizeof w, sizeof w);
        snprintf(npinfo[i].name, sizeof npinfo[i].name, "%s", w.name);
        npinfo[i].min = w.min; npinfo[i].max = w.max; npinfo[i].def = w.def;
        npinfo[i].id = w.id; npinfo[i].stepped = (int)w.stepped; npinfo[i].hidden = (int)w.hidden;
        nval[i] = naval[i] = w.current;
    }
    free(p->next_pinfo); free(p->next_val); free(p->next_aval);
    p->next_pinfo = npinfo; p->next_val = nval; p->next_aval = naval; p->next_np = np;
    p->next_in_ch = (int)r->in_ch; p->next_out_ch = (int)r->out_ch; p->next_instrument = (int)r->instrument;
    p->next_latency = (int)r->latency;
    p->next_tail = (long)r->tail;
    p->next_has_gui = (int)r->has_gui;
    p->L = 2;
    p->silent_until = 0;
    if (p->shm) {
        atomic_store(&p->shm->latency, p->next_latency);
        atomic_store(&p->shm->in_ch, p->next_in_ch);
        atomic_store(&p->shm->out_ch, p->next_out_ch);
        atomic_store(&p->shm->instrument, p->next_instrument);
        atomic_store(&p->shm->has_gui, p->next_has_gui);
    }
    free(rb);
    if (read_state_copy(pi, p, &p->next_state, &p->next_nstate) != 0) {
        snprintf(err, errlen, "the protected plugin couldn't save its state");
        return -1;
    }
    return 0;
}

/* ---- open/restart on a worker thread ---- */

typedef struct {
    Prot *p;
    PlugInst *pi;
    PlugInfo info;
    unsigned char *state;
    size_t n;
} ProtStart;

static DWORD WINAPI prot_start_thread(LPVOID arg)
{
    ProtStart *a = arg;
    Prot *p = a->p;
    p->worker_ok = prot_handshake(a->pi, &a->info, a->state, a->n, p, p->worker_err, sizeof p->worker_err) == 0;
    free(a->state);
    free(a);
    atomic_store_explicit(&p->worker_done, 1, memory_order_release);
    return 0;
}

static int prot_start_worker(PlugInst *pi, Prot *p, const PlugInfo *info, const void *state, size_t n,
                             char *err, size_t errlen)
{
    ProtStart *a = calloc(1, sizeof *a);
    if (!a) { snprintf(err, errlen, "out of memory"); return -1; }
    a->p = p; a->pi = pi; a->info = *info;
    if (n) {
        a->state = malloc(n);
        if (!a->state) {
            free(a);
            snprintf(err, errlen, "out of memory");
            return -1;
        }
        memcpy(a->state, state, n);
        a->n = n;
    }
    p->worker_ok = 0;
    p->worker_err[0] = 0;
    atomic_store_explicit(&p->worker_done, 0, memory_order_release);
    atomic_store_explicit(&p->cancel, 0, memory_order_release);
    atomic_store_explicit(&p->start_failed, 0, memory_order_release);
    atomic_store_explicit(&p->ready, 0, memory_order_release);
    atomic_store_explicit(&p->starting, 1, memory_order_release);
    p->worker = CreateThread(NULL, 0, prot_start_thread, a, 0, NULL);
    if (!p->worker) {
        free(a->state);
        free(a);
        atomic_store_explicit(&p->starting, 0, memory_order_release);
        snprintf(err, errlen, "can't start the protected plugin's worker thread");
        return -1;
    }
    p->worker_running = 1;
    return 0;
}

static void prot_stop_worker(Prot *p)
{
    if (!p->worker_running) return;
    atomic_store_explicit(&p->cancel, 1, memory_order_release);
    double end = now_ms() + PROT_CLOSE_JOIN_MS;
    while (!atomic_load_explicit(&p->worker_done, memory_order_acquire) && now_ms() < end)
        Sleep(1);
    if (!atomic_load_explicit(&p->worker_done, memory_order_acquire)) {
        pp_process proc = (pp_process)(uintptr_t)atomic_load_explicit(&p->worker_proc, memory_order_acquire);
        if (proc) pp_kill(proc);
    }
    WaitForSingleObject(p->worker, INFINITE);
    CloseHandle(p->worker);
    p->worker = NULL;
    p->worker_running = 0;
}

static void prot_publish_start(PlugInst *pi, Prot *p);

static void prot_publish_start(PlugInst *pi, Prot *p)
{
    if (!atomic_load_explicit(&p->worker_done, memory_order_acquire)) return;
    if (p->worker_running) {
        WaitForSingleObject(p->worker, INFINITE);
        CloseHandle(p->worker);
        p->worker = NULL;
        p->worker_running = 0;
    }
    int was_restart = p->was_restart;
    if (!p->worker_ok) {
        free(p->next_state); p->next_state = NULL; p->next_nstate = 0;
        free(p->next_pinfo); p->next_pinfo = NULL;
        free(p->next_val); p->next_val = NULL;
        free(p->next_aval); p->next_aval = NULL;
        p->next_np = 0;
        free(p->restart_vals); p->restart_vals = NULL; p->restart_np = 0;
        p->was_restart = 0;
        if (!atomic_load_explicit(&p->crashed, memory_order_acquire))
            prot_crash(p, p->worker_err[0] ? p->worker_err : "the protected plugin wouldn't start");
        atomic_store_explicit(&p->start_failed, 1, memory_order_release);
        atomic_store_explicit(&p->starting, 0, memory_order_release);
        atomic_store_explicit(&p->ready, 1, memory_order_release);
        return;
    }
    free(pi->pinfo); pi->pinfo = p->next_pinfo; p->next_pinfo = NULL;
    free(pi->val); pi->val = p->next_val; p->next_val = NULL;
    free(pi->aval); pi->aval = p->next_aval; p->next_aval = NULL;
    pi->np = p->next_np;
    pi->in_ch = p->next_in_ch; pi->out_ch = p->next_out_ch; pi->instrument = p->next_instrument;
    p->base_latency = p->next_latency;
    p->base_tail = p->next_tail;
    pi->latency = p->base_latency + (pi->offline ? 0 : 2 * PROT_BLOCK);
    p->tail = p->base_tail + (pi->offline ? 0 : 2 * PROT_BLOCK);
    free(p->state);
    p->state = p->next_state; p->nstate = p->next_nstate;
    p->next_state = NULL; p->next_nstate = 0;
    if (was_restart) {
        for (int i = 0; p->restart_vals && i < p->restart_np && i < pi->np; i++)
            pi->val[i] = pi->aval[i] = p->restart_vals[i];
        free(p->restart_vals); p->restart_vals = NULL; p->restart_np = 0;
        pi->npend = 0;
        for (int i = 0; i < pi->np && pi->npend < PLUG_MAX_PEND; i++)
            pi->pend[pi->npend++] = (PlugPend){i, pi->val[i], 0};
        p->was_restart = 0;
    }
    atomic_store_explicit(&p->ready, 1, memory_order_release);
    atomic_store_explicit(&p->starting, 0, memory_order_release);
    if (was_restart && p->gui_was) {
        int w = 0, h = 0;
        prot_gui_open(pi, 0, &w, &h);
    }
}

static int prot_open(PlugInst *pi, const PlugInfo *info, const void *state, size_t n, char *err, size_t errlen)
{
    Prot *p = calloc(1, sizeof *p);
    if (!p) { snprintf(err, errlen, "out of memory"); return -1; }
    p->fd = -1; p->wake = -1;
    pi->impl = p;
    if (plug_params_alloc(pi, 0) != 0) {
        snprintf(err, errlen, "out of memory");
        free(p);
        pi->impl = NULL;
        return -1;
    }
    if (spawn_proc(pi, info, err, errlen) != 0) {
        prot_cleanup(p);
        free(p);
        pi->impl = NULL;
        return -1;
    }
    if (prot_start_worker(pi, p, info, state, n, err, errlen) != 0) {
        prot_stop_worker(p);
        prot_cleanup(p);
        free(p);
        pi->impl = NULL;
        return -1;
    }
    if (pi->offline) {
        while (!atomic_load_explicit(&p->worker_done, memory_order_acquire)) Sleep(1);
        prot_publish_start(pi, p);
    }
    return 0;
}

static void prot_close(PlugInst *pi)
{
    Prot *p = pi->impl;
    if (!p) return;
    prot_stop_worker(p);
    if (p->fd != -1) (void)send_msg_timeout(p->fd, PHM_CLOSE, NULL, 0, PROT_CLOSE_SEND_MS);
    if (p->proc) {
        for (int i = 0; i < 50; i++) {
            if (pp_wait(p->proc, 0, NULL) == 1) { pp_close_process(p->proc); p->proc = NULL; break; }
            Sleep(1);
        }
        if (p->proc) {
            pp_kill(p->proc);
            pp_wait(p->proc, -1, NULL);
            pp_close_process(p->proc);
            p->proc = NULL;
        }
    }
    prot_cleanup(p);
    free(p);
    pi->impl = NULL;
}

static void prot_run(PlugInst *pi, int k, int n0, int n1, int first)
{
    Prot *p = pi->impl;
    if (!p || !atomic_load_explicit(&p->ready, memory_order_acquire) || !p->shm) {
        for (int c = 0; c < 2; c++) for (int i = 0; i < k; i++) pi->out[c][i] = 0;
        return;
    }
    if (atomic_load_explicit(&p->crashed, memory_order_acquire)) {
        for (int c = 0; c < 2; c++)
            for (int i = 0; i < k; i++) {
                int at = p->fade_pos + i;
                float g = at < 256 ? 1.0f - at / 256.0f : 0.0f;
                pi->out[c][i] = i < p->last_n ? p->last[c][i] * g : 0.0f;
            }
        p->fade_pos += k;
        return;
    }
    int cb = pi->cb_frames > 0 ? pi->cb_frames : plug_live_callback_frames();
    if (cb < k) cb = k;
    if (cb < PROT_BLOCK) cb = PROT_BLOCK;
    int L = (cb + PROT_BLOCK - 1) / PROT_BLOCK + 1;
    if (L > PH_BUFS - 2) L = PH_BUFS - 2;
    if (L > 6) L = 6;
    unsigned N = ++p->seq, b = N % PH_BUFS;
    if (N == 1) {
        p->L = L;
        p->silent_until = pi->offline ? 0 : (int)(N + (unsigned)L);
        pi->latency = p->base_latency + (pi->offline ? 0 : L * PROT_BLOCK);
        p->tail = p->base_tail + (pi->offline ? 0 : L * PROT_BLOCK);
    } else if (L != p->L) {
        p->L = L;
        p->silent_until = pi->offline ? 0 : (int)(N + (unsigned)L);
        p->rearms++;
        p->rearm_blocks += L;
        pi->latency = p->base_latency + (pi->offline ? 0 : L * PROT_BLOCK);
        p->tail = p->base_tail + (pi->offline ? 0 : L * PROT_BLOCK);
    }
    p->last_frame = pi->song_frame;
    PhShm *s = p->shm;
    uint32_t ec = 0;
    for (int i = n0; i < n1 && ec < PH_MAX_EVENTS; i++) {
        PhEvent *e = &s->ev[b][ec++];
        e->frame = (uint32_t)(pi->notes[i].frame < 0 ? 0 : pi->notes[i].frame >= k ? k - 1 : pi->notes[i].frame);
        e->kind = PH_EV_NOTE; e->key = (uint16_t)pi->notes[i].key; e->on = (uint16_t)(pi->notes[i].on != 0);
        e->vel = pi->notes[i].vel; e->param = 0; e->val = 0;
    }
    if (first)
        for (int i = 0; i < pi->npend && ec < PH_MAX_EVENTS; i++) {
            PhEvent *e = &s->ev[b][ec++];
            e->frame = (uint32_t)(pi->pend[i].frame < 0 ? 0 : pi->pend[i].frame >= k ? k - 1 : pi->pend[i].frame);
            e->kind = PH_EV_PARAM; e->param = (uint32_t)pi->pend[i].param; e->val = pi->pend[i].v;
        }
    s->ev_n[b] = ec;
    for (int c = 0; c < 2; c++) {
        int src = c;
        if (pi->in_ch == 1 && c == 1) src = 0;
        for (int i = 0; i < k; i++) s->in[b][c][i] = pi->in[src][i];
    }
    s->frames = (uint32_t)k;
    s->bpm = pi->bpm;
    s->beats = pi->beats;
    s->song_frame = pi->song_frame;
    s->playing = pi->playing;
    atomic_store_explicit(&s->seq_in, N, memory_order_release);
    (void)pp_wake_signal(p->wake);
    if (pi->offline) {
        double end = now_ms() + 30000.0;
        while (atomic_load_explicit(&s->seq_out, memory_order_acquire) < N) {
            if (p->proc && pp_wait(p->proc, 0, NULL) == 1) {
                pp_close_process(p->proc); p->proc = NULL; p->pid = 0;
                prot_crash(p, "plugin host crashed");
                break;
            }
            unsigned long long hb = atomic_load_explicit(&s->main_beat, memory_order_acquire);
            unsigned long long ab = atomic_load_explicit(&s->audio_beat, memory_order_acquire);
            if (hb && hb != p->hb_seen) { p->hb_seen = hb; p->hb_time = now_ms(); }
            if (!ab) ab = hb;
            if (ab != p->audio_seen) { p->audio_seen = ab; p->audio_time = now_ms(); }
            if (now_ms() - p->audio_time > PROT_HB_MS) { prot_crash(p, "plugin audio thread stopped responding"); break; }
            if (now_ms() > end) { prot_crash(p, "the plugin host didn't finish an offline block"); break; }
            Sleep(1);
        }
        if (atomic_load_explicit(&p->crashed, memory_order_acquire)) {
            for (int c = 0; c < 2; c++) for (int i = 0; i < k; i++) pi->out[c][i] = 0;
            return;
        }
        for (int c = 0; c < 2; c++) for (int i = 0; i < k; i++) pi->out[c][i] = s->out[b][c][i];
    } else if (N <= (unsigned)p->silent_until) {
        for (int c = 0; c < 2; c++) for (int i = 0; i < k; i++) pi->out[c][i] = 0;
    } else {
        unsigned src = N - (unsigned)p->L;
        if (atomic_load_explicit(&s->seq_out, memory_order_acquire) >= src) {
            unsigned prev = src % PH_BUFS;
            for (int c = 0; c < 2; c++) for (int i = 0; i < k; i++) pi->out[c][i] = s->out[prev][c][i];
            p->last_n = k;
            for (int c = 0; c < 2; c++) for (int i = 0; i < k; i++) p->last[c][i] = pi->out[c][i];
        } else {
            p->underruns++;
            for (int c = 0; c < 2; c++) for (int i = 0; i < k; i++) pi->out[c][i] = 0;
        }
    }
}

static unsigned long long prot_state_get(Prot *p)
{
    if (!p || p->fd == -1 || p->ctrl_qn >= PROT_CTRL_Q) return 0;
    if (send_msg(p->fd, PHM_STATE_GET, NULL, 0) != 0) return 0;
    unsigned long long gen = ++p->state_req_gen;
    int at = p->ctrl_qn++;
    p->ctrl_q[at] = PROT_REPLY_STATE_GET;
    p->ctrl_gen[at] = gen;
    p->state_time = now_ms();
    return gen;
}

static unsigned char *prot_state_copy(Prot *p, size_t *n)
{
    *n = 0;
    if (!p->state) return NULL;
    unsigned char *copy = malloc(p->nstate ? p->nstate : 1);
    if (!copy) return NULL;
    if (p->nstate) memcpy(copy, p->state, p->nstate);
    *n = p->nstate;
    return copy;
}

static unsigned char *prot_save(PlugInst *pi, size_t *n)
{
    *n = 0;
    Prot *p = pi->impl;
    if (!p) return NULL;
    if (atomic_load_explicit(&p->ready, memory_order_acquire) &&
        !atomic_load_explicit(&p->starting, memory_order_acquire) &&
        !atomic_load_explicit(&p->crashed, memory_order_acquire) && p->fd != -1) {
        if (pp_ctrl_wait(p->fd, 0) > 0) (void)prot_ctrl_pump(pi, p);
        if ((p->state_req_gen == p->state_done_gen || now_ms() - p->state_time > PROT_STATE_OLD_MS) &&
            p->ctrl_qn < PROT_CTRL_Q)
            (void)prot_state_get(p);
    }
    return prot_state_copy(p, n);
}

static unsigned char *prot_save_wait(PlugInst *pi, size_t *n, int ms)
{
    *n = 0;
    Prot *p = pi ? pi->impl : NULL;
    if (!p) return NULL;
    if (atomic_load_explicit(&p->ready, memory_order_acquire) &&
        !atomic_load_explicit(&p->starting, memory_order_acquire) &&
        !atomic_load_explicit(&p->crashed, memory_order_acquire) && p->fd != -1) {
        unsigned long long gen = prot_state_get(p);
        double end = now_ms() + (ms > 0 ? ms : 0);
        while (gen && p->state_done_gen < gen && now_ms() < end) {
            if (pp_ctrl_wait(p->fd, 10) > 0 && prot_ctrl_pump(pi, p) != 0) break;
        }
    }
    return prot_state_copy(p, n);
}

static int prot_set_state(PlugInst *pi, const void *data, size_t n, char *err, size_t errlen)
{
    Prot *p = pi->impl;
    if (!p || atomic_load_explicit(&p->starting, memory_order_acquire) ||
        !atomic_load_explicit(&p->ready, memory_order_acquire) ||
        atomic_load_explicit(&p->crashed, memory_order_acquire)) {
        snprintf(err, errlen, p && atomic_load_explicit(&p->starting, memory_order_acquire) ?
                 "the plugin is starting" : "the plugin is offline");
        return -1;
    }
    if (n > PLUG_STATE_MAX) { snprintf(err, errlen, "state is too large"); return -1; }
    if (p->ctrl_qn >= PROT_CTRL_Q) { snprintf(err, errlen, "the plugin host is busy"); return -1; }
    uint32_t len = (uint32_t)(sizeof(PhStateReply) + n);
    PhStateReply h = {0, (uint32_t)n};
    unsigned char *body = malloc(len);
    if (!body) { snprintf(err, errlen, "out of memory"); return -1; }
    memcpy(body, &h, sizeof h); if (n) memcpy(body + sizeof h, data, n);
    p->sync_done = 0;
    p->sync_status = -1;
    int bad = send_msg(p->fd, PHM_STATE_SET, body, len);
    free(body);
    if (bad) { snprintf(err, errlen, "the plugin host stopped"); return -1; }
    p->ctrl_q[p->ctrl_qn++] = PROT_REPLY_STATE_SET;
    return 0;
}

static int prot_value_text(const PlugInst *pi, int i, double v, char *buf, size_t n)
{
    (void)pi; (void)i;
    snprintf(buf, n, "%.2f", v);
    return 1;
}

static void prot_idle(PlugInst *pi)
{
    Prot *p = pi->impl;
    if (!p) return;
    if (atomic_load_explicit(&p->starting, memory_order_acquire)) return;
    if (!atomic_load_explicit(&p->ready, memory_order_acquire)) return;
    if (p->proc) {
        int st;
        int wr = pp_wait(p->proc, 0, &st);
        if (wr == 1) {
            pp_close_process(p->proc);
            p->proc = NULL;
            p->pid = 0;
            prot_crash(p, st ? "plugin host crashed" : "plugin host exited");
        }
    }
    if (!atomic_load_explicit(&p->crashed, memory_order_acquire) && p->fd != -1) {
        if (prot_ctrl_pump(pi, p) != 0)
            prot_crash(p, "plugin host closed its control pipe");
    }
    if (!atomic_load_explicit(&p->crashed, memory_order_acquire) && p->shm) {
        unsigned long long hb = atomic_load_explicit(&p->shm->main_beat, memory_order_acquire);
        unsigned long long ab = atomic_load_explicit(&p->shm->audio_beat, memory_order_acquire);
        if (!hb) hb = atomic_load_explicit(&p->shm->heartbeat, memory_order_acquire);
        if (hb && hb != p->hb_seen) { p->hb_seen = hb; p->hb_time = now_ms(); }
        if (!ab) ab = hb;
        if (ab != p->audio_seen) { p->audio_seen = ab; p->audio_time = now_ms(); }
        int busy = atomic_load_explicit(&p->shm->main_busy, memory_order_acquire);
        if (busy && !p->busy_prev) p->busy_time = now_ms();
        p->busy_prev = busy;
        double limit = busy ? 30000.0 : PROT_HB_MS;
        double since = busy ? p->busy_time : p->hb_time;
        if (now_ms() - since > limit) prot_crash(p, busy ? "plugin host's long call stopped" : "plugin host's main thread stopped");
        if (!atomic_load_explicit(&p->crashed, memory_order_acquire) && now_ms() - p->audio_time > PROT_HB_MS)
            prot_crash(p, "plugin host's audio thread stopped");
        unsigned seq = atomic_load_explicit(&p->shm->seq_in, memory_order_acquire);
        if (seq != p->seq_seen) { p->seq_seen = seq; p->seq_time = now_ms(); }
        if (!atomic_load_explicit(&p->crashed, memory_order_acquire) && seq > 0 &&
            atomic_load_explicit(&p->shm->seq_out, memory_order_acquire) < seq &&
            now_ms() - p->seq_time > PROT_HB_MS)
            prot_crash(p, "plugin host's audio thread is stuck");
        unsigned head = atomic_load_explicit(&p->shm->fb_head, memory_order_acquire);
        unsigned tail = atomic_load_explicit(&p->shm->fb_tail, memory_order_acquire);
        while (tail != head) {
            PhEvent *e = &p->shm->fb[tail % PH_MAX_FEEDBACK];
            if (e->kind == PH_EV_PARAM) {
                int k = plug_param_index(pi, e->param);
                if (k >= 0) pi->val[k] = e->val;
            } else if (e->kind == PH_EV_RESTART) atomic_store(&pi->want_restart, 1);
            tail++;
        }
        atomic_store_explicit(&p->shm->fb_tail, tail, memory_order_release);
    }
}

static void prot_stop(PlugInst *pi) { (void)pi; }

static int prot_restart(PlugInst *pi)
{
    Prot *p = pi->impl;
    if (!p) return 0;
    prot_stop_worker(p);
    free(p->next_state); p->next_state = NULL; p->next_nstate = 0;
    free(p->next_pinfo); p->next_pinfo = NULL;
    free(p->next_val); p->next_val = NULL;
    free(p->next_aval); p->next_aval = NULL;
    p->next_np = 0;
    int np = pi->np;
    double *vals = NULL;
    if (np > 0) {
        vals = malloc((size_t)np * sizeof *vals);
        if (vals) for (int i = 0; i < np; i++) vals[i] = pi->val[i];
    }
    free(p->restart_vals);
    p->restart_vals = vals;
    p->restart_np = vals ? np : 0;
    if (p->proc) {
        pp_kill(p->proc);
        pp_wait(p->proc, -1, NULL);
        pp_close_process(p->proc);
        p->proc = NULL;
        p->pid = 0;
        atomic_store_explicit(&p->worker_proc, 0, memory_order_release);
    }
    pp_close_fd(p->fd); p->fd = -1;
    prot_ctrl_reset(p);
    pp_close_fd(p->wake); p->wake = -1;
    pp_shm_unmap(p->shm, p->shm_size); p->shm = NULL;
    atomic_store_explicit(&p->crashed, 0, memory_order_release);
    p->fade = 0; p->fade_pos = 0; p->last_n = 0; p->seq = 0;
    p->was_restart = 1;
    PlugInfo info;
    memset(&info, 0, sizeof info);
    snprintf(info.id, sizeof info.id, "%s", pi->id);
    int idx = plug_find(pi->id);
    if (idx >= 0) info = *plug_info(idx);
    char err[200] = "";
    if (spawn_proc(pi, &info, err, sizeof err) != 0 ||
        prot_start_worker(pi, p, &info, p->state, p->nstate, err, sizeof err) != 0) {
        prot_crash(p, err);
        atomic_store_explicit(&p->start_failed, 1, memory_order_release);
        atomic_store_explicit(&p->ready, 1, memory_order_release);
        free(p->restart_vals); p->restart_vals = NULL; p->restart_np = 0;
        p->was_restart = 0;
        return 0;
    }
    return 1;
}

static void prot_flush(PlugInst *pi) { (void)pi; }

static long prot_tail(PlugInst *pi)
{
    Prot *p = pi->impl;
    if (!p || !atomic_load_explicit(&p->ready, memory_order_acquire)) return 0;
    return p->tail;
}

static int prot_gui_open(PlugInst *pi, uintptr_t parent, int *w, int *h)
{
    (void)parent;
    Prot *p = pi->impl;
    *w = *h = 0;
    if (!p || !atomic_load_explicit(&p->ready, memory_order_acquire) ||
        atomic_load_explicit(&p->starting, memory_order_acquire) ||
        atomic_load_explicit(&p->crashed, memory_order_acquire)) return 0;
    p->gui_wanted = 1;
    if (!p->gui_pending && p->fd != -1 && p->ctrl_qn < PROT_CTRL_Q) {
        if (send_msg(p->fd, PHM_GUI_OPEN, NULL, 0) != 0) {
            prot_crash(p, "plugin host stopped");
            return 0;
        }
        p->ctrl_q[p->ctrl_qn++] = PROT_REPLY_GUI_OPEN;
        p->gui_pending = 1;
        p->gui_status = 0;
        p->gui_w = p->gui_h = 0;
    }
    return 1;
}

static void prot_gui_close(PlugInst *pi)
{
    Prot *p = pi->impl;
    if (!p) return;
    p->gui_was = 0;
    p->gui_wanted = 0;
    if (!p->gui_pending &&
        atomic_load_explicit(&p->ready, memory_order_acquire) &&
        !atomic_load_explicit(&p->starting, memory_order_acquire) &&
        !atomic_load_explicit(&p->crashed, memory_order_acquire) && p->fd != -1)
        send_msg(p->fd, PHM_GUI_CLOSE, NULL, 0);
}
static int prot_gui_resizable(PlugInst *pi) { (void)pi; return 0; }
static void prot_gui_set_size(PlugInst *pi, int *w, int *h) { (void)pi; (void)w; (void)h; }
static int prot_has_gui(PlugInst *pi)
{
    Prot *p = pi->impl;
    if (!p || !atomic_load_explicit(&p->ready, memory_order_acquire) || !p->shm ||
        atomic_load_explicit(&p->crashed, memory_order_acquire)) return 0;
    return atomic_load(&p->shm->has_gui) ? 2 : 0;
}

const PlugOps PLUG_PROTECTED_OPS = {.open = prot_open, .close = prot_close, .run = prot_run, .save = prot_save,
                                    .set_state = prot_set_state, .value_text = prot_value_text, .idle = prot_idle,
                                    .stop = prot_stop, .restart = prot_restart, .flush = prot_flush, .tail = prot_tail,
                                    .gui_open = prot_gui_open, .gui_close = prot_gui_close, .gui_resizable = prot_gui_resizable,
                                    .gui_set_size = prot_gui_set_size, .has_gui = prot_has_gui};

#endif /* _WIN32 */

int plug_protected_supported(void)
{
    return 1;
}

int plug_is_protected(const PlugInst *pi)
{
    return pi && pi->ops == &PLUG_PROTECTED_OPS;
}

int plug_starting(const PlugInst *pi)
{
    Prot *p = prot_of(pi);
    return p && atomic_load_explicit(&p->starting, memory_order_acquire);
}

unsigned char *plug_protected_save_wait(PlugInst *pi, size_t *n, int ms)
{
    return prot_save_wait(pi, n, ms);
}

int plug_protected_start_ready(const PlugInst *pi)
{
    Prot *p = prot_of(pi);
    return p && atomic_load_explicit(&p->starting, memory_order_acquire) &&
           atomic_load_explicit(&p->worker_done, memory_order_acquire);
}

void plug_protected_publish(PlugInst *pi)
{
    Prot *p = prot_of(pi);
    if (p) prot_publish_start(pi, p);
}

int plug_crashed(const PlugInst *pi)
{
    Prot *p = prot_of(pi);
    return p && atomic_load_explicit(&p->crashed, memory_order_acquire);
}

void plug_set_callback_frames(PlugInst *pi, int frames) { if (pi) pi->cb_frames = frames > 0 ? frames : 256; }

void plug_reset_underruns(PlugInst *pi)
{
    Prot *p = prot_of(pi);
    if (p) p->underruns = 0;
}

int plug_child_pid(const PlugInst *pi)
{
    Prot *p = prot_of(pi);
    if (!p) return 0;
#ifdef _WIN32
    if (atomic_load_explicit(&p->starting, memory_order_acquire)) {
        pp_process proc = (pp_process)(uintptr_t)atomic_load_explicit(&p->worker_proc, memory_order_acquire);
        return pp_process_id(proc);
    }
    return p->pid > 0 ? p->pid : 0;
#else
    if (atomic_load_explicit(&p->starting, memory_order_acquire))
        return atomic_load_explicit(&p->worker_pid, memory_order_acquire);   /* spawned by the worker */
    return p->pid > 0 ? (int)p->pid : 0;
#endif
}

int plug_rearms(const PlugInst *pi)
{
    Prot *p = prot_of(pi);
    return p ? p->rearms : 0;
}

int plug_rearm_blocks(const PlugInst *pi)
{
    Prot *p = prot_of(pi);
    return p ? p->rearm_blocks : 0;
}

int plug_underruns(const PlugInst *pi)
{
    Prot *p = prot_of(pi);
    return p ? p->underruns : 0;
}

const char *plug_crash_text(const PlugInst *pi)
{
    Prot *p = prot_of(pi);
    return p && atomic_load_explicit(&p->crashed, memory_order_acquire) ? p->error : "";
}

void plug_request_restart(PlugInst *pi)
{
    if (pi) atomic_store(&pi->want_restart, 1);
}
