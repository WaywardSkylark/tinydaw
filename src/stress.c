/* SPDX-License-Identifier: MIT */
/* tinydaw: --stress-plugins SECONDS, a developer's tool. Real plugins (found through CLAP_PATH and VST3_PATH)
 * on six tracks, playing a loop, while the interface does what a busy user would: drags their parameters
 * every frame, saves their state every second and the song every few. The audio callback's timing is
 * counted (audio_timing) and printed at the end: how often it fell behind.
 * TINYDAW_STRESS_ONLY="Name:clap|vst3[:inst],..." uses those plugins instead (one a track; a judge plugin
 * like Steinberg's HostChecker).  TINYDAW_STRESS_PROTECTED=1 opens every CLAP one protected. The run ends with the song saved and opened again, and exported. */
#include "ui.h"

#ifdef _WIN32
#include <windows.h>
#include <psapi.h>
#endif

/* Process RSS for the soak's leak threshold.  Linux /proc; Windows the process counters. */
static long stress_rss_kb(void)
{
#ifdef _WIN32
    PROCESS_MEMORY_COUNTERS c;
    if (GetProcessMemoryInfo(GetCurrentProcess(), &c, sizeof c)) return (long)(c.WorkingSetSize / 1024);
    return -1;
#else
    FILE *f = fopen("/proc/self/statm", "r");
    if (!f) return -1;
    long pages = 0, resident = 0;
    int got = fscanf(f, "%ld %ld", &pages, &resident);
    fclose(f);
    return got == 2 ? resident * (sysconf(_SC_PAGESIZE) / 1024) : -1;
#endif
}

static int find(const char *name, int format)
{
    for (int i = 0; i < plug_count(); i++)
        if (plug_info(i)->format == format && !strcmp(plug_info(i)->name, name)) return i;
    return -1;
}

static int add_plugin(int track, const char *name, int format, int instrument)
{
    int i = find(name, format);
    if (i < 0) {
        printf("  (no %s %s)\n", PLUG_FORMAT_NAMES[format], name);
        return -1;
    }
    LOCK();
    int ref = plugref_add(&P, plug_info(i)->id, plug_info(i)->name);
    if (ref >= 0 && getenv("TINYDAW_STRESS_PROTECTED")) P.plugs[ref].protected = 1;
    if (ref >= 0 && instrument) P.tracks[track].instrument = ref + 1;
    else if (ref >= 0 && P.tracks[track].rack.n < RACK_SLOTS) P.tracks[track].rack.fx[P.tracks[track].rack.n++] = (RackFx){FXR_PLUGIN, 1, {(float)ref}};
    UNLOCK();
    return ref;
}

static void notes(int track, int snd, long bar, int step16, const int *keys, int nkeys)
{
    LOCK();
    int pat = pattern_new_id(&P);
    P.clips[P.nclips++] = (Clip){snd, track, 0, 0, 8 * bar, 0, 0, 0, pat, 60, 0};
    for (long f = 0, k = 0; f < 8 * bar; f += bar / 16 * step16, k++)
        P.notes[P.nnotes++] = (Note){pat, keys[k % nkeys], f, bar / 16 * step16 * 3 / 4, 0.8f, 0, 0};
    UNLOCK();
}

int stress_plugins(double seconds)
{
    plug_scan(NULL);
    printf("stress: %d plugins found\n", plug_count());
    new_project();
    GenParams g = {WAVE_SAW, 45, 8.0, 0.5, 5, 50, 440};
    int snd = sample_generate(&P, &g);
    long bar = meter_bar_frame(&P, 1);
    static const int chords[] = {60, 64, 67, 72, 62, 65, 69, 74}, bass[] = {36, 36, 48, 43, 41, 41, 53, 48};
    const char *only = getenv("TINYDAW_STRESS_ONLY");
    if (only) {
        char list[1024];
        snprintf(list, sizeof list, "%s", only);
        int t = 0;
        for (char *item = strtok(list, ","); item && t < 6; item = strtok(NULL, ","), t++) {
            char *fmt = strchr(item, ':'), *inst = fmt ? strchr(fmt + 1, ':') : NULL;
            if (fmt) *fmt++ = 0;
            if (inst) *inst++ = 0;
            int instrument = inst && !strcmp(inst, "inst");
            add_plugin(t, item, fmt && !strcmp(fmt, "clap") ? PLUG_CLAP : PLUG_VST3, instrument);
            if (instrument) notes(t, snd, bar, 2, chords, 8);
            else clip_add(snd, t, 0, 0, 8 * bar);
        }
        goto ready;
    }
    add_plugin(0, "Dexed", PLUG_VST3, 1);
    notes(0, snd, bar, 4, chords, 8);
    add_plugin(1, "JC303", PLUG_VST3, 1);
    notes(1, snd, bar, 1, bass, 8);
    for (int t = 2; t < 6; t++) clip_add(snd, t, 0, 0, 8 * bar);
    add_plugin(2, "Compressor Stereo", PLUG_CLAP, 0);
    add_plugin(2, "Dragonfly Room Reverb", PLUG_CLAP, 0);
    add_plugin(3, "Parametric Equalizer x8 Stereo", PLUG_VST3, 0);
    add_plugin(3, "Dragonfly Hall Reverb", PLUG_VST3, 0);
    add_plugin(4, "Multiband Compressor Stereo x8", PLUG_CLAP, 0);
    add_plugin(4, "Limiter Stereo", PLUG_CLAP, 0);
    add_plugin(5, "Spectrum Analyzer x2", PLUG_VST3, 0);
ready:
    LOCK();
    P.loop = 1, P.loop_start = 0, P.loop_end = 8 * bar, P.playing = 1;
    P.playhead = 0;
    UNLOCK();
    frame();                                    /* opens them */
    int open = 0;
    for (int r = 0; r < P.nplugs; r++) {
        PlugInst *pi = mixer_plugin(MX, r);
        open += pi != NULL;
        plug_reset_underruns(pi);              /* the opening blocks are not the session's missed blocks */
    }
    printf("stress: %d of %d plugins running, %.0f s\n", open, P.nplugs, seconds);
    memset(&audio_timing, 0, sizeof audio_timing);
    unsigned rng = 12345;
    Uint32 start = SDL_GetTicks(), last_cap = start, last_save = start;
    char path[1100];
    const char *td = getenv("TMPDIR") ? getenv("TMPDIR") : "/tmp";
    snprintf(path, sizeof path, "%s/tinydaw-stress-%u.tdaw", td, (unsigned)start);
    long sets = 0, caps = 0;
    long rss0 = stress_rss_kb();
    int no_save = getenv("TINYDAW_STRESS_NO_SAVE") != NULL;
    int cycle_s = getenv("TINYDAW_STRESS_DEVICE_CYCLE") ? atoi(getenv("TINYDAW_STRESS_DEVICE_CYCLE")) : 0;
    Uint32 last_cycle = start;
    long cycles = 0, cycle_fail = 0;
    while (SDL_GetTicks() - start < (Uint32)(seconds * 1000)) {
        for (int r = 0; r < P.nplugs; r++) {    /* a user dragging sliders: three moves a plugin a frame */
            PlugInst *pi = mixer_plugin(MX, r);
            for (int k = 0; k < 3 && plug_nparams(pi) > 0; k++) {
                rng = rng * 1103515245u + 12345u;
                int i = (int)((rng >> 8) % (unsigned)plug_nparams(pi));
                const PlugParam *q = plug_param(pi, i);
                if (q->hidden || q->max <= q->min || q->stepped) continue;
                rng = rng * 1103515245u + 12345u;
                plugin_ui_set(pi, i, q->min + (q->max - q->min) * (0.3 + 0.4 * ((rng >> 8) % 1000) / 1000.0));
                sets++;
            }
        }
        Uint32 now = SDL_GetTicks();
        if (getenv("TINYDAW_STRESS_RATES")) {   /* the lifecycle across rate changes: 96 kHz halfway, then back */
            static int stage;
            if (stage == 0 && now - start > seconds * 500) set_rate(96000), stage = 1;
            if (stage == 1 && now - start > seconds * 750) set_rate(48000), stage = 2;
        }
        if (!no_save && now - last_cap > 1000) {            /* their state, as before saving */
            plugins_capture();
            caps++;
            last_cap = now;
        }
        if (!no_save && now - last_save > 5000) {
            char msg[256];
            project_save(&P, path, msg, sizeof msg);
            last_save = now;
        }
        if (cycle_s > 0 && now - last_cycle > (Uint32)cycle_s * 1000) {
            last_cycle = now;
            open_audio();
            cycles++;
            if (!dev) cycle_fail++;
        }
        frame();
        SDL_Delay(16);
    }
    LOCK();                                     /* (the timed session ends here: what follows isn't counted) */
    AudioTiming a = audio_timing;
    UNLOCK();
    LOCK();
    P.playing = 0;
    UNLOCK();
    char msg[256];
    project_save(&P, path, msg, sizeof msg);    /* saved, opened again (new copies from their state), exported */
    int reopened = open_project(path, 0);
    frame();
    char out[1100];
    snprintf(out, sizeof out, "%s/tinydaw-stress-%u", td, (unsigned)start);
    ExportOptions eo;
    export_defaults(&eo);
    int exported = project_export(&P, &eo, out, msg, sizeof msg);
    printf("stress: saved and opened again: %s; exported: %s (%s)\n", reopened == 0 ? "yes" : "no", exported == 0 ? "yes" : "no", msg);
    for (int k = 0; k < 6; k++) frame();
    remove(path);
    long missed = 0, rearms = 0, rearm_blocks = 0;
    for (int r = 0; r < P.nplugs; r++) {
        missed += plug_underruns(mixer_plugin(MX, r));
        rearms += plug_rearms(mixer_plugin(MX, r));
        rearm_blocks += plug_rearm_blocks(mixer_plugin(MX, r));
    }
    printf("stress: protected missed blocks: %ld, re-arms: %ld (%ld silent blocks)\n", missed, rearms, rearm_blocks);
    Uint64 n = 0, p99 = 0, p999 = 0;
    for (int b = 0; b < 400; b++) {
        n += a.hist[b];
        if (!p99 && n >= a.count * 0.99) p99 = (Uint64)b;
        if (!p999 && n >= a.count * 0.999) p999 = (Uint64)b;
    }
    printf("stress: %ld parameter moves, %ld state saves\n", sets, caps);
    printf("stress: %llu callbacks of %.1f ms: %llu slower than their buffer, %llu stalled (over two buffers apart)\n",
           (unsigned long long)a.count, a.period * 1000, (unsigned long long)a.slow, (unsigned long long)a.stalled);
    printf("stress: slowest %.2f ms (%.0f%% of a buffer); 99%% under %llu%%, 99.9%% under %llu%%\n", a.max_took * 1000,
           a.max_took / (a.period > 0 ? a.period : 1) * 100, (unsigned long long)p99, (unsigned long long)p999);
    long rss1 = stress_rss_kb();
    long growth = rss0 > 0 && rss1 > 0 ? rss1 - rss0 : 0;
    printf("stress: RSS %ld -> %ld KiB (growth %ld); device cycles %ld, failed %ld\n", rss0, rss1, growth, cycles, cycle_fail);
    int fail = 0;
    /* Thresholds from the 10 s baseline: 954 callbacks, 0 slow, 0 stalled, max 0.50 ms (5%),
     * 0 protected missed, 0 re-arms.  Keep the soak's hard limits below that noise: no stalled
     * callback, no protected missed block, and a bounded worst callback/RSS. */
    long stalled_limit = cycles * 2;    /* measured: one close/reopen produces one callback gap */
    if (a.stalled > (Uint64)stalled_limit) {
        printf("stress: FAIL: %llu stalled callbacks > %ld allowed for %ld device cycles\n",
               (unsigned long long)a.stalled, stalled_limit, cycles);
        fail = 1;
    }
    if (a.max_took > 0.100) { printf("stress: FAIL: worst callback %.1f ms > 100 ms\n", a.max_took * 1000); fail = 1; }
    if (missed > 0) { printf("stress: FAIL: %ld protected missed blocks\n", missed); fail = 1; }
    if (cycles && cycle_fail) { printf("stress: FAIL: %ld device reopen failures\n", cycle_fail); fail = 1; }
    if (growth > 128 * 1024) { printf("stress: FAIL: RSS grew %ld KiB > 128 MiB\n", growth); fail = 1; }
    printf("stress: %s\n", fail ? "soak thresholds FAILED" : "soak thresholds passed");
    return fail;
}

/* ---- --null-tests DIR: renders that should come out the same, for tests/null.py to subtract.
 * Each scene is exported (each format's offline mode), saved, opened again and exported (state), exported
 * with a long-latency plugin added on another track (delay compensation), and played in real time with the
 * audio callback's output captured (offline against real time). All 32-bit float, no dither. */

static int export_to(const char *dir, const char *scene, const char *what)
{
    char base[1100], msg[300];
    snprintf(base, sizeof base, "%s/%s-%s", dir, scene, what);
    ExportOptions eo;
    export_defaults(&eo);
    eo.bits = 32, eo.dither = 0;
    int rc = project_export(&P, &eo, base, msg, sizeof msg);
    printf("null: %s %s: %s\n", scene, what, msg);
    eo.stems = 1;                               /* and each track's, to tell which one differs */
    snprintf(base, sizeof base, "%s/stems/%s-%s", dir, scene, what);
    project_export(&P, &eo, base, msg, sizeof msg);
    return rc;
}

static void play_captured(const char *dir, const char *scene, long frames)
{
    float *buf = calloc((size_t)frames * 2, sizeof(float));
    if (!buf) return;
    LOCK();
    P.loop = 0, P.playing = 0;
    P.playhead = 0;
    UNLOCK();
    for (int k = 0; k < 30; k++) {              /* a moment stopped first: the plugins settle, as a user's would */
        frame();
        SDL_Delay(10);
    }
    LOCK();
    rt_capture = buf, rt_capture_len = frames, rt_capture_pos = 0;
    P.playing = 1;
    UNLOCK();
    Uint32 t0 = SDL_GetTicks();
    while (SDL_GetTicks() - t0 < (Uint32)(frames * 1000 / SR) + 3000) {
        LOCK();
        long got = rt_capture_pos;
        UNLOCK();
        if (got >= 2 * frames) break;
        frame();
        SDL_Delay(5);
    }
    LOCK();
    P.playing = 0;
    rt_capture = NULL;
    UNLOCK();
    char path[1100];
    snprintf(path, sizeof path, "%s/%s-rt.f32", dir, scene);
    FILE *f = fopen(path, "wb");
    if (f) {
        fwrite(buf, sizeof(float), (size_t)frames * 2, f);
        fclose(f);
    }
    printf("null: %s rt: %ld frames played and captured\n", scene, frames);
    free(buf);
}

static void null_scene(const char *dir, const char *scene, long song_end)
{
    frame();                                    /* opens the plugins */
    unsigned rng = 777;                         /* settings away from their defaults, the same every run, so */
    int moved = 0;                              /* the saved state has something to carry */
    for (int r = 0; r < P.nplugs; r++) {
        PlugInst *pi = mixer_plugin(MX, r);
        for (int i = 0, k = 0; i < plug_nparams(pi) && k < 6; i++) {
            const PlugParam *q = plug_param(pi, i);
            if (q->hidden || q->max <= q->min || q->stepped || !strcmp(q->name, "Gain")) continue;   /* (the gains: automated) */
            rng = rng * 1103515245u + 12345u;
            plugin_ui_set(pi, i, q->min + (q->max - q->min) * (0.35 + 0.3 * ((rng >> 8) % 1000) / 1000.0));
            k++, moved++;
        }
    }
    for (int k = 0; k < 10; k++) {
        frame();
        SDL_Delay(5);
    }
    plugins_capture();                          /* their state into the song, as saving does */
    size_t bytes = 0;
    for (int r = 0; r < P.nplugs; r++) bytes += P.plugs[r].nstate;
    printf("null: %s: %d settings moved, %zu bytes of plugin state\n", scene, moved, bytes);
    char path[1100], msg[300];
    snprintf(path, sizeof path, "%s/%s.tdaw", dir, scene);
    project_save(&P, path, msg, sizeof msg);
    export_to(dir, scene, "a");
    export_to(dir, scene, "again");             /* nothing changed: a plugin that differs here isn't deterministic */
    play_captured(dir, scene, song_end + 6L * SR);
    if (getenv("TINYDAW_NULL_SOLO"))            /* each track alone in real time too (a stem to compare) */
        for (int t = 0; t < P.ntracks; t++) {
            LOCK();
            for (int u = 0; u < P.ntracks; u++) P.tracks[u].solo = u == t;
            UNLOCK();
            char name[200];
            snprintf(name, sizeof name, "stems/%s-track%d", scene, t + 1);
            play_captured(dir, name, song_end + 6L * SR);
        }
    LOCK();
    for (int u = 0; u < P.ntracks; u++) P.tracks[u].solo = 0;
    UNLOCK();
    if (open_project(path, 0) != 0) {
        printf("null: %s: couldn't open it again\n", scene);
        return;
    }
    frame();
    export_to(dir, scene, "b");                 /* from the saved state */
    char again[200];                            /* and played live by copies made from that state too */
    snprintf(again, sizeof again, "%s-b", scene);
    play_captured(dir, again, song_end + 6L * SR);
    LOCK();
    int t = project_add_track(&P, "late"), t2 = project_add_track(&P, "later");
    UNLOCK();
    if (t < 0 || t2 < 0) return;
    int ref = add_plugin(t, "tinydaw test synth", PLUG_CLAP, 1);   /* 64 frames late, on tracks of their own */
    int lim = add_plugin(t2, "Limiter Stereo", PLUG_CLAP, 0);       /* (its look-ahead) */
    frame();
    int lat = 0;
    for (int r = 0; r < P.nplugs; r++) lat = plug_latency(mixer_plugin(MX, r)) > lat ? plug_latency(mixer_plugin(MX, r)) : lat;
    printf("null: %s: latency added (largest now %d frames; refs %d %d)\n", scene, lat, ref, lim);
    export_to(dir, scene, "pdc");
}

int null_tests(const char *dir)
{
    plug_scan(NULL);
    GenParams g = {WAVE_SAW, 45, 8.0, 0.5, 5, 50, 440};
    static const int chords[] = {60, 64, 67, 72, 62, 65, 69, 74}, bass[] = {36, 36, 48, 43, 41, 41, 53, 48};

    /* 1. plugins that should be exact: the test synth (64 frames late) and gains (one automated, ramping),
     *    LSP's compressor and equalizer */
    new_project();
    int snd = sample_generate(&P, &g);
    long bar = meter_bar_frame(&P, 1);
    add_plugin(0, "tinydaw test synth", PLUG_CLAP, 1);
    notes(0, snd, bar, 2, chords, 8);
    clip_add(snd, 1, 0, 0, P.samples[snd].frames);   /* (clips no longer than their sound: a load trims them) */
    add_plugin(1, "tinydaw test gain", PLUG_CLAP, 0);
    add_plugin(1, "Compressor Stereo", PLUG_CLAP, 0);
    add_plugin(1, "Parametric Equalizer x8 Stereo", PLUG_VST3, 0);
    clip_add(snd, 2, 0, 0, P.samples[snd].frames);
    add_plugin(2, "tinydaw test vst3 gain", PLUG_VST3, 0);
    LOCK();
    P.tracks[1].macro[0].nlinks = 1;            /* the CLAP gain's Gain, -24 dB to 0 over two bars, by its macro */
    P.tracks[1].macro[0].link[0] = (MacroLink){TP_PLUG + 0, -24, 0, 7, 1};
    P.autos[P.nautos++] = (AutoPoint){1, AUTO_MACRO1, bar / 2, 0.0f};
    P.autos[P.nautos++] = (AutoPoint){1, AUTO_MACRO1, bar / 2 + 2 * bar, 1.0f};
    auto_sort(&P);
    UNLOCK();
    null_scene(dir, "exact", 8 * bar);

    if (getenv("TINYDAW_NULL_PARTS")) {         /* each of those plugins alone on a track (with TINYDAW_NULL_SOLO) */
        new_project();
        snd = sample_generate(&P, &g);
        for (int t = 0; t < 4; t++) clip_add(snd, t, 0, 0, P.samples[snd].frames);
        add_plugin(0, "tinydaw test gain", PLUG_CLAP, 0);
        add_plugin(1, "Compressor Stereo", PLUG_CLAP, 0);
        add_plugin(2, "Parametric Equalizer x8 Stereo", PLUG_VST3, 0);
        LOCK();
        P.tracks[0].macro[0].nlinks = 1;
        P.tracks[0].macro[0].link[0] = (MacroLink){TP_PLUG + 0, -24, 0, 7, 1};
        P.autos[P.nautos++] = (AutoPoint){0, AUTO_MACRO1, bar / 2, 0.0f};
        P.autos[P.nautos++] = (AutoPoint){0, AUTO_MACRO1, bar / 2 + 2 * bar, 1.0f};
        auto_sort(&P);
        UNLOCK();
        null_scene(dir, "parts", 4 * bar);
        return 0;
    }

    /* 2. instruments: Dexed and JC303 */
    new_project();
    snd = sample_generate(&P, &g);
    add_plugin(0, "Dexed", PLUG_VST3, 1);
    notes(0, snd, bar, 4, chords, 8);
    add_plugin(1, "JC303", PLUG_VST3, 1);
    notes(1, snd, bar, 1, bass, 8);
    null_scene(dir, "synths", 8 * bar);

    /* 3. reverbs: Dragonfly, both formats */
    new_project();
    snd = sample_generate(&P, &g);
    clip_add(snd, 0, 0, 0, P.samples[snd].frames);
    add_plugin(0, "Dragonfly Room Reverb", PLUG_CLAP, 0);
    clip_add(snd, 1, bar, 0, P.samples[snd].frames);
    add_plugin(1, "Dragonfly Hall Reverb", PLUG_VST3, 0);
    null_scene(dir, "reverbs", 3 * bar);

    /* 4. the same reverbs, formats swapped: whether a difference follows the plugin or the format */
    new_project();
    snd = sample_generate(&P, &g);
    clip_add(snd, 0, 0, 0, P.samples[snd].frames);
    add_plugin(0, "Dragonfly Room Reverb", PLUG_VST3, 0);
    clip_add(snd, 1, bar, 0, P.samples[snd].frames);
    add_plugin(1, "Dragonfly Hall Reverb", PLUG_CLAP, 0);
    null_scene(dir, "reverbs-swapped", 3 * bar);
    return 0;
}

/* ---- --reference DIR: the same plugins and automation as tests/judges/ardour-reference.lua sets up in
 * Ardour, on DIR/dry.wav (Ardour's own render of the source), for tests/judges/reference.py to compare.
 * One track at unity (fader, pan, master), the VST3 test gain stepping from -24 to 0 dB at frame 49037
 * by its macro, then Dragonfly Hall at its defaults. Writes DIR/tinydaw.wav, and DIR/tinydaw-dry.wav with
 * the plugins off (the path itself must give back dry.wav exactly). */
int reference_render(const char *dir)
{
    plug_scan(NULL);
    new_project();
    char path[1100], err[300];
    snprintf(path, sizeof path, "%s/dry.wav", dir);
    int snd = sample_import(&P, path, err, sizeof err);
    if (snd < 0) {
        printf("reference: %s\n", err);
        return 1;
    }
    long len = P.samples[snd].frames, X = 49037;
    clip_add(snd, 0, 0, 0, len);
    int g = add_plugin(0, "tinydaw test vst3 gain", PLUG_VST3, 0);
    int h = getenv("TINYDAW_REF_GAIN_ONLY") ? -1 : add_plugin(0, "Dragonfly Hall Reverb", PLUG_VST3, 0);   /* (the gain alone) */
    LOCK();
    P.master = 1.0f;
    P.tracks[0].volume = 1.0f, P.tracks[0].pan = 0;
    P.tracks[0].macro[0].nlinks = 1;            /* normalized: 0 is -24 dB, 0.5 is 0 dB */
    P.tracks[0].macro[0].link[0] = (MacroLink){TP_PLUG + 0, 0, 0.5f, 0, 1};
    P.autos[P.nautos++] = (AutoPoint){0, AUTO_MACRO1, X - 1, 0.0f};
    P.autos[P.nautos++] = (AutoPoint){0, AUTO_MACRO1, X, 1.0f};
    auto_sort(&P);
    UNLOCK();
    frame();
    printf("reference: %ld frames of source; plugins %d %d\n", len, g, h);
    char base[1100], msg[300];
    ExportOptions eo;
    export_defaults(&eo);
    eo.bits = 32, eo.dither = 0;
    snprintf(base, sizeof base, "%s/tinydaw", dir);
    project_export(&P, &eo, base, msg, sizeof msg);
    printf("reference: %s\n", msg);
    LOCK();
    for (int s = 0; s < P.tracks[0].rack.n; s++) P.tracks[0].rack.fx[s].on = 0;
    UNLOCK();
    snprintf(base, sizeof base, "%s/tinydaw-dry", dir);
    project_export(&P, &eo, base, msg, sizeof msg);
    printf("reference: %s\n", msg);
    return 0;
}
