/* SPDX-License-Identifier: MIT */
/* tinydaw: audio devices, the microphone and the demo. */
#include "ui.h"
#include "recovery.h"

/* How the callback keeps up (for --stress-plugins): how many, how long the slowest took, how many took
 * longer than their buffer lasts, and how many came more than two buffers after the one before (stalled,
 * say by the interface holding the audio lock). */
AudioTiming audio_timing;

/* Device-loss policy: one attempt (saved then default) per episode.  The callback runs whenever the
 * device is open and not paused, playing or stopped (a stopped transport still plays the keyboard),
 * so the watchdog looks at any unpaused device unless an export owns the audio path. */
int audio_reopen_attempts;          /* for the self-test: how many episodes reached open_audio() */
static int audio_reopen_done;       /* this episode already tried saved+default */
static SDL_atomic_t audio_cb_count;
static SDL_atomic_t audio_in_cb;
static Uint32 audio_watchdog_seen;
static Uint32 audio_watchdog_cb_time;
static Uint32 audio_watchdog_last;
static int input_waiting;            /* a lost microphone waits for the next add/settings action */
static int audio_pending_loss;      /* a removal seen while export/headless owns the path */

/* --null-tests: the callback's output while playing, from the first block that plays (set under the lock). */
float *rt_capture;
long rt_capture_len, rt_capture_pos;

/* Built with SAN=realtime, the callback is a real-time region: RealtimeSanitizer reports anything in it
 * (tinydaw's or a plugin's) that could block: allocating, locking, waiting. */
#if defined(__has_feature)
#if __has_feature(realtime_sanitizer)
#define REALTIME __attribute__((nonblocking))
#endif
#endif
#ifndef REALTIME
#define REALTIME
#endif

/* Hearing yourself: each armed track's chosen input, through that track's fader and pan. */
static void monitor_inputs(float *out, int frames)
{
    if (!cap_ring || cap_channels < 1) return;
    unsigned w = (unsigned)SDL_AtomicGet(&cap_w);
    if (w - mon_r > (unsigned)(2 * frames + 1024)) mon_r = w - (unsigned)frames;
    for (int i = 0; i < frames && mon_r != w; i++, mon_r++) {
        const float *src = cap_ring + (size_t)(mon_r % CAP_RING) * (size_t)cap_channels;
        for (int t = 0; t < P.ntracks; t++) {
            if (!track_arm[t]) continue;
            const Track *tr = &P.tracks[t];
            int a = track_rec_first(tr) - 1, b = a + (track_rec_channels(tr) == 2 ? 1 : 0);
            if (a < 0) a = 0;
            if (a >= cap_channels) a = cap_channels - 1;
            if (b >= cap_channels) b = cap_channels - 1;
            if (b < a) b = a;
            float vol = tr->volume, pan = tr->pan;
            float ang = (pan + 1) * 3.14159265358979323846f / 4;
            out[2 * i] += src[a] * vol * cosf(ang) * 1.41421356f;
            out[2 * i + 1] += src[b] * vol * sinf(ang) * 1.41421356f;
        }
    }
}

static void audio_cb_body(void *ud, Uint8 *stream, int len) REALTIME;

void audio_cb(void *ud, Uint8 *stream, int len)
{
    recovery_audio_heartbeat();
    SDL_AtomicSet(&audio_in_cb, 1);
    SDL_AtomicAdd(&audio_cb_count, 1);
    Uint64 t0 = SDL_GetPerformanceCounter(), f = SDL_GetPerformanceFrequency();
    plug_audio_enter();                         /* this thread runs the plugins now (docs/plugin-contract.md) */
    audio_cb_body(ud, stream, len);
    plug_audio_leave();
    SDL_AtomicSet(&audio_in_cb, 0);
    Uint64 t1 = SDL_GetPerformanceCounter();
    AudioTiming *a = &audio_timing;
    double period = (double)len / (2 * sizeof(float)) / SR, took = (double)(t1 - t0) / f;
    if (a->last_start && (double)(t0 - a->last_start) / f > 2 * period) a->stalled++;
    if (took > period) a->slow++;
    if (took > a->max_took) a->max_took = took;
    int bin = (int)(took / period * 100);              /* a histogram, in hundredths of a buffer */
    a->hist[bin < 0 ? 0 : bin > 399 ? 399 : bin]++;
    a->last_start = t0;
    a->period = period;
    a->count++;
}

static void audio_cb_body(void *ud, Uint8 *stream, int len)
{
    (void)ud;
    float *out = (float *)stream;
    int frames = len / (int)(2 * sizeof(float));
    memset(stream, 0, (size_t)len);
    plug_set_callback_frames_all(frames);      /* the device buffer, not a loop/count-in split */
    int done = 0;
    if (P.playing && countin_left > 0) {        /* the count-in: clicks only, the song waits */
        int n = countin_left < frames ? (int)countin_left : frames;
        mixer_run(MX, &P, P.playhead, 0, out, n, -1, 1);
        metronome_mix_ex(out, countin_total - countin_left, n, 1, 1);
        countin_left -= n;
        done = n;
    }
    if (!P.playing) mixer_run(MX, &P, P.playhead, 0, out, frames, -1, 1);   /* pads, instrument, tails */
    if (P.playing) {
        while (done < frames) {
            int n = frames - done;
            int looping = P.loop && P.loop_end > P.loop_start && P.playhead < P.loop_end;
            if (looping && P.playhead + n > P.loop_end) n = (int)(P.loop_end - P.playhead);
            if (n <= 0) {
                P.playhead = P.loop_start;
                continue;
            }
            mixer_run(MX, &P, P.playhead, 1, out + 2 * done, n, -1, 1);
            metronome_mix(out + 2 * done, P.playhead, n, 0);
            P.playhead += n;
            done += n;
            if (looping && P.playhead >= P.loop_end) P.playhead = P.loop_start;
        }
    }
    if (P.preview >= 0) {
        const Sample *s = &P.samples[P.preview];
        for (int i = 0; i < frames && P.preview_pos < s->frames; i++, P.preview_pos++) {
            out[2 * i] += s->data[2 * P.preview_pos] * 0.9f;
            out[2 * i + 1] += s->data[2 * P.preview_pos + 1] * 0.9f;
        }
        if (P.preview_pos >= s->frames) P.preview = -1;
    }
    if (scratch) {
        for (int i = 0; i < frames && scratch_pos < scratch_len; i++, scratch_pos++) {
            out[2 * i] += scratch[2 * scratch_pos];
            out[2 * i + 1] += scratch[2 * scratch_pos + 1];
        }
    }
    for (int i = 0; i < 2 * frames; i++) out[i] *= P.master;
    master_dynamics(MX, &P, out, frames);         /* the master's compressor and limiter */
    if (monitor_on && cap_ring && (cap_dev || cap_fake)) monitor_inputs(out, frames);
    for (int i = 0; i < 2 * frames; i++) out[i] = soft_clip(out[i]);
    if (rt_capture && P.playing)
        for (int i = 0; i < 2 * frames && rt_capture_pos < 2 * rt_capture_len; i++) rt_capture[rt_capture_pos++] = out[i];
    for (int i = 0; i < frames; i++) {          /* for the meters and the visualizer */
        vis_ring[2 * vis_pos] = out[2 * i];
        vis_ring[2 * vis_pos + 1] = out[2 * i + 1];
        vis_pos = (vis_pos + 1) % VIS_RING;
    }
}

/* (Re)opens the output at the project rate. SDL converts if the hardware runs at another rate. */
void open_audio(void)
{
    recovery_pause("opening audio");
    if (dev) {
        SDL_CloseAudioDevice(dev);
        dev = 0;
    }
    if (mixer_rate(MX) != SR) {         /* the device is closed: nothing is using the old one */
        plugins_capture();              /* (its plugins open again in the new one, as they were) */
        mixer_free(MX);
        MX = mixer_new();
    }
    SDL_AudioSpec want, have;
    SDL_zero(want);
    want.freq = SR;
    want.format = AUDIO_F32SYS;
    want.channels = 2;
    want.samples = SR > 96000 ? 2048 : SR > 48000 ? 1024 : 512;   /* about 10 ms */
    const char *bf = getenv("TINYDAW_AUDIO_FRAMES");               /* a test hook for device buffer sizes */
    if (bf) { int v = atoi(bf); if (v >= 64 && v <= 4096) want.samples = (Uint16)v; }
    want.callback = audio_cb;
    dev = SDL_OpenAudioDevice(audio_out[0] ? audio_out : NULL, 0, &want, &have, 0);
    if (!dev && audio_out[0]) {         /* that device has gone: use the default */
        status("Output \"%s\" isn't available: using the default", audio_out);
        dev = SDL_OpenAudioDevice(NULL, 0, &want, &have, 0);
    }
    if (dev) {
        out_buffer = have.samples;
        SDL_PauseAudioDevice(dev, 0);
    } else {
        status("No audio output: %s", SDL_GetError());
    }
    /* A non-NULL device is not proof that callbacks run.  Keep the episode closed until the watchdog
     * sees a callback after this open; a ghost endpoint must not be reopened forever. */
    audio_reopen_done = 1;
    SDL_AtomicSet(&audio_cb_count, 0);
    audio_watchdog_seen = 0;
    audio_watchdog_cb_time = SDL_GetTicks();
    audio_watchdog_last = audio_watchdog_cb_time;
    recovery_resume();
}

/* A device was removed (or the watchdog noticed the callback stopped).  Keep the project, playhead
 * and mixer; open_audio closes the old device and does the one saved-then-default try. */
void audio_output_lost(void)
{
    if (audio_reopen_done) return;                 /* one saved + one default per episode */
    if (export_pending || headless) { audio_pending_loss = 1; return; }
    audio_reopen_done = 1;
    audio_reopen_attempts++;
    status("Audio output lost: trying the saved device, then the default");
    open_audio();
    if (!dev) status("No audio output: plug the device back in or choose one in Settings");
}

/* A device appeared: if we are waiting with no output, allow one new episode. */
void audio_output_added(void)
{
    if (dev || export_pending || headless) return;
    audio_reopen_done = 0;
    open_audio();
}

/* Called once per UI frame.  The transport must be running, no export may own the path, and a long
 * UI frame (debugger, modal slow work) gets a fresh baseline instead of a false loss. */
void audio_watchdog(void)
{
    Uint32 now = SDL_GetTicks();
    if (audio_pending_loss && !export_pending && !headless) {
        audio_pending_loss = 0;
        audio_reopen_done = 0;
        audio_output_lost();
    }
    if (audio_watchdog_last && now - audio_watchdog_last > 500) {
        audio_watchdog_last = now;
        audio_watchdog_seen = SDL_AtomicGet(&audio_cb_count);
        audio_watchdog_cb_time = now;
        return;
    }
    audio_watchdog_last = now;
    if (!dev || export_pending || headless) {
        audio_watchdog_seen = SDL_AtomicGet(&audio_cb_count);
        audio_watchdog_cb_time = now;
        return;
    }
    int status = SDL_GetAudioDeviceStatus(dev);
    if (status == SDL_AUDIO_PAUSED) {
        audio_watchdog_seen = SDL_AtomicGet(&audio_cb_count);
        audio_watchdog_cb_time = now;
        return;
    }
    if (status == SDL_AUDIO_STOPPED) {             /* not merely paused: a real failure */
        audio_output_lost();
        return;
    }
    if (SDL_AtomicGet(&audio_in_cb)) {             /* a slow callback is not a dead device */
        audio_watchdog_seen = SDL_AtomicGet(&audio_cb_count);
        audio_watchdog_cb_time = now;
        return;
    }
    Uint32 count = (Uint32)SDL_AtomicGet(&audio_cb_count);
    if (count != audio_watchdog_seen) {
        audio_watchdog_seen = count;
        audio_watchdog_cb_time = now;
        audio_reopen_done = 0;                     /* callbacks prove the last open works */
        return;
    }
    /* a second: an audio server's hiccup must not cost a working device a reopen */
    if (!audio_reopen_done && now - audio_watchdog_cb_time > 1000) audio_output_lost();
}

/* ---------------------------------------------------------------- the microphone
 *
 * One interface, as many input channels as it offers. The callback writes every channel into a
 * ring; each armed track drains its chosen channel(s) into its own take. */

int armed_track(void)
{
    for (int t = 0; t < P.ntracks; t++)
        if (track_arm[t]) return t;
    return -1;
}

int armed_count(void)
{
    int n = 0;
    for (int t = 0; t < P.ntracks; t++) n += track_arm[t] != 0;
    return n;
}

static int any_mic_on(void)
{
    for (int t = 0; t < MAX_TRACKS; t++) if (mic[t].on) return 1;
    return 0;
}

/* The ring for `ch` channels. The playback callback reads it (Hear yourself) with cap_channels as
 * its stride, so the two change together under the audio lock. */
static int ensure_cap_ring(int ch)
{
    if (ch < 1) ch = 1;
    if (ch > MAX_CAPTURE_CH) ch = MAX_CAPTURE_CH;
    float *p = calloc((size_t)CAP_RING * (size_t)ch, sizeof(float));
    if (!p) return 0;
    LOCK();
    float *old = cap_ring;
    cap_ring = p;
    cap_channels = ch;
    UNLOCK();
    free(old);
    return 1;
}

void cap_cb(void *ud, Uint8 *stream, int len)
{
    (void)ud;
    if (!cap_ring || cap_channels < 1) return;
    const float *in = (const float *)stream;
    int ch = cap_channels, frames = len / (int)(ch * sizeof(float));
    unsigned w = (unsigned)SDL_AtomicGet(&cap_w);
    int k = SDL_AtomicGet(&cap_nmark);
    cap_marks[k % 64].w = w;
    cap_marks[k % 64].playhead = P.playhead;
    cap_marks[k % 64].playing = P.playing && countin_left == 0;
    SDL_AtomicSet(&cap_nmark, k + 1);
    float g = powf(10, in_gain_db / 20), pk = in_peak;
    for (int i = 0; i < frames; i++) {
        unsigned j = (w + (unsigned)i) % CAP_RING;
        for (int c = 0; c < ch; c++) {
            float v = in[i * ch + c] * g;
            cap_ring[(size_t)j * (size_t)ch + (size_t)c] = v;
            float a = fabsf(v);
            if (a > in_peaks[c]) in_peaks[c] = a;
            if (a > pk) pk = a;
        }
    }
    in_peak = pk;
    SDL_AtomicSet(&cap_w, (int)(w + (unsigned)frames));
}

void close_input(void)
{
    if (cap_dev) SDL_CloseAudioDevice(cap_dev);
    cap_dev = 0;
}

int open_input(void)
{
    input_waiting = 0;
    close_input();
    SDL_AudioSpec want, have;
    SDL_zero(want);
    want.freq = SR;
    want.format = AUDIO_F32SYS;
    want.samples = SR > 96000 ? 2048 : SR > 48000 ? 1024 : 512;
    want.callback = cap_cb;
    /* Ask for the widest interface it will take; a driver that refuses 16 still gets 8/4/2/1. */
    for (int ch = MAX_CAPTURE_CH < 16 ? MAX_CAPTURE_CH : 16; ch >= 1 && !cap_dev; ch /= 2) {
        want.channels = ch;
        cap_dev = SDL_OpenAudioDevice(audio_in[0] ? audio_in : NULL, 1, &want, &have,
                                      SDL_AUDIO_ALLOW_CHANNELS_CHANGE);
        if (!cap_dev && audio_in[0])
            cap_dev = SDL_OpenAudioDevice(NULL, 1, &want, &have, SDL_AUDIO_ALLOW_CHANNELS_CHANGE);
    }
    if (!cap_dev) {
#ifdef _WIN32
        status("No microphone: %s (Windows Settings > Privacy > Microphone must let apps use it)", SDL_GetError());
#else
        status("No microphone: %s", SDL_GetError());
#endif
        return 0;
    }
    cap_buffer = have.samples;
    if (!ensure_cap_ring(have.channels)) {
        SDL_CloseAudioDevice(cap_dev);
        cap_dev = 0;
        status("Not enough memory for the input ring");
        return 0;
    }
    cap_r = mon_r = (unsigned)SDL_AtomicGet(&cap_w);
    SDL_PauseAudioDevice(cap_dev, 0);
    return 1;
}

static int input_wanted(void);

/* The interface went away.  Close it, keep every buffered take, and save the part recorded so far:
 * a USB microphone unplugged mid-take must not discard it.  input_update stays out of the way until
 * a device-added event (or Settings) makes one new attempt. */
void audio_input_lost(void)
{
    if (cap_dev) close_input();
    input_waiting = 1;
    if (any_mic_on()) {
        int saved = mic_take_end();
        status(saved >= 0 ? "Microphone lost: the part recorded so far was saved"
                          : "Microphone lost: the part recorded so far is kept in memory");
    } else {
        status("Microphone lost: reconnect it or choose an input in Settings > Audio");
    }
}

void audio_input_added(void)
{
    if (!input_wanted()) { input_waiting = 0; return; }
    input_waiting = 0;
    if (!cap_dev && !cap_fake && !open_input()) input_waiting = 1;
}

/* the automatic offset: one input buffer and one output buffer, in ms */
double rec_offset_auto(void) { return (double)(cap_buffer + out_buffer) * 1000.0 / SR; }

double rec_offset(void) { return rec_offset_ms >= 0 ? rec_offset_ms : rec_offset_auto(); }

static int any_armed(void) { return armed_count() > 0; }

static long take_start;
static int take_start_known;

static int input_wanted(void)
{
    return any_armed() || (panel_shown(RI_SETTINGS) && settings_sub == 1) || any_mic_on();
}

/* Every frame: open the input while it is wanted (but never retry a lost one until an add event or
 * the user acts), then meters and any new frames into the takes. */
void input_update(void)
{
    int want = input_wanted();
    if (want && !cap_dev && !cap_fake && !input_waiting) {
        static Uint32 tried;
        if (!tried || SDL_GetTicks() - tried > 3000) {
            tried = SDL_GetTicks();
            open_input();
        }
    } else if (!want && cap_dev) {
        close_input();
    }
    for (int c = 0; c < MAX_CAPTURE_CH; c++) {
        in_meters[c] = fmaxf(in_peaks[c], in_meters[c] * 0.85f);
        in_peaks[c] = 0;
    }
    in_meter = 0;
    for (int c = 0; c < cap_channels && c < MAX_CAPTURE_CH; c++) in_meter = fmaxf(in_meter, in_meters[c]);
    if (!cap_ring || cap_channels < 1) return;
    unsigned w = (unsigned)SDL_AtomicGet(&cap_w), n = w - cap_r;
    if (n > CAP_RING) {
        for (int t = 0; t < MAX_TRACKS; t++) if (mic[t].on) mic[t].lost = 1;
        cap_r = w - CAP_RING;
        n = CAP_RING;
    }
    if (n) {
        /* the first new frame's song position: the same for every take */
        if (!take_start_known) {
            int k = SDL_AtomicGet(&cap_nmark), best = -1;
            for (int i = 1; i <= 64 && i <= k; i++) {
                int m = (k - i) % 64;
                if (cap_marks[m].w <= cap_r && cap_marks[m].playing) { best = m; break; }
            }
            long ph = best >= 0 ? cap_marks[best].playhead + (long)(cap_r - cap_marks[best].w) : P.playhead;
            take_start = ph - (long)llround(rec_offset() / 1000.0 * SR);
            take_start_known = 1;
        }
        for (int t = 0; t < P.ntracks; t++) {
            T_mic *m = &mic[t];
            if (!m->on) continue;
            if (!m->start_known) { m->start = take_start; m->start_known = 1; }
            if (m->n + (long)n > m->cap) {
                long nc = m->cap ? m->cap * 2 : (long)SR * 30;
                while (nc < m->n + (long)n) nc *= 2;
                float *nb = realloc(m->buf, (size_t)nc * 2 * sizeof(float));
                if (!nb) { m->lost = 1; m->on = 0; continue; }
                m->buf = nb;
                m->cap = nc;
            }
            int a = m->first - 1, b = a + (m->ch == 2 ? 1 : 0);
            if (a < 0) a = 0;
            if (a >= cap_channels) a = cap_channels - 1;
            if (b >= cap_channels) b = cap_channels - 1;
            if (b < a) b = a;
            for (unsigned i = 0; i < n; i++) {
                unsigned j = (cap_r + i) % CAP_RING;
                const float *src = cap_ring + (size_t)j * (size_t)cap_channels;
                m->buf[2 * (m->n + i)] = src[a];
                m->buf[2 * (m->n + i) + 1] = src[b];
            }
            m->n += n;
        }
    }
    cap_r = w;
}

void mic_track_removed(int t)
{
    for (int i = 0; i < MAX_TRACKS; i++) {
        if (mic[i].on && mic[i].track == t) { mic[i].on = 0; mic[i].track = -1; }
        else if (mic[i].track > t) mic[i].track--;
    }
    if (t >= 0 && t < MAX_TRACKS) free(mic[t].buf);   /* the deleted track's take buffer */
    /* keep the public per-track array aligned with the project */
    if (t >= 0 && t < MAX_TRACKS - 1) memmove(&mic[t], &mic[t + 1], (size_t)(MAX_TRACKS - t - 1) * sizeof mic[0]);
    memset(&mic[MAX_TRACKS - 1], 0, sizeof mic[0]);
}

void mic_take_start(void)
{
    if (!cap_dev && !cap_fake) return;
    for (int t = 0; t < MAX_TRACKS; t++)
        if (mic[t].save_pending) {               /* a take that couldn't be saved yet would be overwritten */
            status("A take is still waiting to be saved (the disk was full): free some space first");
            return;
        }
    for (int t = 0; t < MAX_TRACKS; t++) mic[t].on = 0;
    for (int t = 0; t < P.ntracks; t++) {
        if (!track_arm[t]) continue;
        mic[t].on = 1;
        mic[t].track = t;
        mic[t].first = track_rec_first(&P.tracks[t]);
        mic[t].ch = track_rec_channels(&P.tracks[t]);
        mic[t].n = 0;
        mic[t].lost = 0;
        mic[t].start_known = 0;
    }
    take_start = 0;
    take_start_known = 0;
    cap_r = (unsigned)SDL_AtomicGet(&cap_w);
}

static int mic_save_one(int t)
{
    T_mic *m = &mic[t];
    if (m->n < SR / 20) return -1;
    long start = m->start, skip = 0;
    if (start < 0) { skip = -start; start = 0; }
    if (skip >= m->n) return -1;
    char dir[900], path[1200], stamp[32], name[96], err[300], base[96];
    recordings_folder(dir, sizeof dir);
    ensure_dir(dir);
    snprintf(base, sizeof base, "%.60s", proj_path[0] ? path_base(proj_path) : "untitled");
    char *dot = strrchr(base, '.');
    if (dot) *dot = 0;
    for (char *q = base; *q; q++) if (!isalnum((unsigned char)*q) && *q != '-') *q = '_';
    time_t now = time(NULL);
    strftime(stamp, sizeof stamp, "%Y%m%d-%H%M%S", localtime(&now));
    char tn[40];                                 /* the track name, safe in a file name on every system */
    snprintf(tn, sizeof tn, "%.39s", P.tracks[t].name);
    for (char *q = tn; *q; q++) if (!isalnum((unsigned char)*q) && *q != '-') *q = '_';
    snprintf(path, sizeof path, "%s/%s-%s-take-%s-%d.wav", dir, base, tn, stamp, take.number);
    snprintf(name, sizeof name, "Mic take %d (%s)", take.number, P.tracks[t].name);
    int idx = sample_record(&P, m->buf + 2 * skip, m->n - skip, path, name, err, sizeof err);
    if (idx < 0) { status("Couldn't save the recording: %s", err); return -1; }
    return clip_add(idx, t, start, 0, P.samples[idx].frames);
}

int mic_takes_made, mic_first_clip;

int mic_save_waiting(void)
{
    static Uint32 next;
    Uint32 now = SDL_GetTicks();
    if (now < next) return 0;
    next = now + 2000;
    int made = 0;
    for (int t = 0; t < MAX_TRACKS; t++) {
        if (!mic[t].save_pending || mic[t].n <= 0) continue;
        int c = mic_save_one(t);
        if (c >= 0) {
            mic[t].save_pending = 0;
            mic[t].n = 0;
            made++;
            status("Saved the take that was kept in memory");
        }
    }
    return made;
}

int mic_take_end(void)
{
    if (!any_mic_on()) { mic_takes_made = 0; mic_first_clip = -1; return -1; }
    input_update();
    int first = -1, made = 0;
    for (int t = 0; t < P.ntracks; t++) {
        if (!mic[t].on) continue;
        mic[t].on = 0;
        int c = mic_save_one(t);
        if (c >= 0) { if (first < 0) first = c; made++; mic[t].n = 0; mic[t].save_pending = 0; }
        else {
            mic[t].save_pending = 1;
            status("Couldn't save the recording; the take is still in memory and will retry (free some disk space)");
        }
    }
    mic_takes_made = made;
    mic_first_clip = first;
    return first;
}

void set_rate(int rate)
{
    char msg[300];
    double ratio = (double)rate / SR;
    recovery_pause("changing the project rate");
    if (dev) SDL_PauseAudioDevice(dev, 1);   /* no callback while every sample is rebuilt */
    project_set_rate(&P, rate, msg, sizeof msg);
    if (dev) SDL_PauseAudioDevice(dev, 0);
    recovery_resume();
    history_scale(ratio);
    open_audio();
    metronome_prepare();
    status("%s", msg);
}

/* ---------------------------------------------------------------- demo */

int gen(int wave, int note, double beats, double vol, double att, double rel)
{
    GenParams g = {wave, note, beats, vol, att, rel, P.a4};
    return sample_generate(&P, &g);
}

void make_demo(void)
{
    int kick = gen(WAVE_KICK, 36, 0.5, 0.75, 0, 0);
    int snare = gen(WAVE_SNARE, 60, 0.5, 0.5, 0, 0);
    int hat = gen(WAVE_HAT, 60, 0.25, 0.45, 0, 0);
    int bass[3] = {gen(WAVE_SAW, 33, 0.75, 0.35, 3, 60), gen(WAVE_SAW, 36, 0.75, 0.35, 3, 60),
                   gen(WAVE_SAW, 31, 0.75, 0.35, 3, 60)};
    int pad[3] = {gen(WAVE_TRIANGLE, 57, 4, 0.22, 400, 900), gen(WAVE_TRIANGLE, 60, 4, 0.22, 400, 900),
                  gen(WAVE_TRIANGLE, 64, 4, 0.22, 400, 900)};
    int lead = gen(WAVE_SQUARE, 76, 0.5, 0.16, 5, 120);
    long bf = beat_frames();
    for (int bar = 0; bar < 2; bar++) {
        long b0 = bar * 4 * bf;
        for (int b = 0; b < 4; b++) clip_add(kick, 0, b0 + b * bf, 0, P.samples[kick].frames);
        clip_add(snare, 1, b0 + bf, 0, P.samples[snare].frames);
        clip_add(snare, 1, b0 + 3 * bf, 0, P.samples[snare].frames);
        for (int h = 0; h < 8; h++) clip_add(hat, 2, b0 + h * bf / 2, 0, P.samples[hat].frames);
        static const double bass_at[4] = {0, 1.5, 2, 3};
        static const int bass_note[4] = {0, 0, 1, 2};
        for (int i = 0; i < 4; i++) {
            int s = bass[bass_note[i]];
            clip_add(s, 3, b0 + (long)(bass_at[i] * bf), 0, P.samples[s].frames);
        }
        for (int i = 0; i < 3; i++) clip_add(pad[i], 4 + i, b0, 0, P.samples[pad[i]].frames);
    }
    clip_add(lead, 7, 7 * bf, 0, P.samples[lead].frames);
    clip_add(lead, 7, (long)(7.5 * bf), 0, P.samples[lead].frames);
    P.loop_start = 0;
    P.loop_end = 8 * bf;
    P.loop = 1;
    status("Demo loaded: press Space to play");
}
