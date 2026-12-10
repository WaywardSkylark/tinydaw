/* SPDX-License-Identifier: MIT */
#include "tuning.h"
/* tinydaw audio engine: sample storage, tone generation, file import, sample-rate changes,
 * mixing and export. libsndfile reads and writes files; libsamplerate converts rates. */
#include "daw.h"
#include "plugin.h"
#include "compat.h"
#include "recovery.h"

#include <math.h>
#include <samplerate.h>
#include <sndfile.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <sys/mman.h>
#endif

#define PI 3.14159265358979323846
#define MAX_IMPORT_SECONDS 7200L       /* two hours at the file's rate */
#define MAX_IMPORT_CHANNELS 16
#define CLIP_FADE 64        /* frames of fade at clip edges, so cuts don't click */

_Atomic int g_rate = 48000;

const char *WAVE_NAMES[WAVE_COUNT] = {"sine", "square", "saw", "tri", "noise", "kick", "snare", "hat"};
const int PROJECT_RATES[6] = {44100, 48000, 88200, 96000, 176400, 192000};

const ExportFormat EXPORT_FORMATS[EXP_COUNT] = {
    {"WAV",  "wav",  SF_FORMAT_WAV,                              0, 0,     0,     32},
    {"AIFF", "aiff", SF_FORMAT_AIFF,                             0, 0,     0,     32},
    {"FLAC", "flac", SF_FORMAT_FLAC,                             0, 0,     0,     24},
    {"OGG",  "ogg",  SF_FORMAT_OGG | SF_FORMAT_VORBIS,           1, 0,     0,     0},
    {"Opus", "opus", SF_FORMAT_OGG | SF_FORMAT_OPUS,             1, 48000, 48000, 0},
    {"MP3",  "mp3",  SF_FORMAT_MPEG | SF_FORMAT_MPEG_LAYER_III,  1, 48000, 0,     0},
};

static void track_defaults(Track *t)
{
    memset(t, 0, sizeof *t);
    t->volume = 0.8f;
    t->cutoff = 1200;
    t->reso = 0.2f;
    t->width = 1;
    t->comp_thresh = -18;
    t->comp_ratio = 3;
    t->comp_attack = 10;
    t->comp_release = 120;
}

/* The project's lists, laid out in one block (see daw.h). */
#define STORE_PARTS(X) X(samples, Sample, MAX_SAMPLES) X(clips, Clip, MAX_CLIPS) X(notes, Note, MAX_NOTES) \
    X(autos, AutoPoint, MAX_AUTO) X(drums, DrumPat, MAX_DRUMS) X(chords, SongChord, MAX_CHORDS) X(bends, Bend, MAX_BENDS)
#define STORE_SIZE(f, T, n) + (((size_t)(n) * sizeof(T) + 63) & ~(size_t)63)
static const size_t STORE_BYTES = 0 STORE_PARTS(STORE_SIZE);

/* Zeroed address space that only takes memory as pages are touched, and never moves: the UI keeps
 * pointers into these lists and the audio thread reads them while they grow. */
static void *store_alloc(size_t n)
{
#ifdef _WIN32
    return VirtualAlloc(NULL, n, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
#else
    void *m = mmap(NULL, n, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    return m == MAP_FAILED ? NULL : m;
#endif
}

void project_store_free(Project *p)
{
    if (!p->store) return;
#ifdef _WIN32
    VirtualFree(p->store, 0, MEM_RELEASE);
#else
    munmap(p->store, STORE_BYTES);
#endif
    p->store = NULL;
#define STORE_NULL(f, T, n) p->f = NULL;
    STORE_PARTS(STORE_NULL)
    p->nsamples = p->nclips = p->nnotes = p->nautos = p->ndrums = p->nchords = p->nbends = 0;
}

void project_init(Project *p)
{
    memset(p, 0, sizeof *p);
    p->store = store_alloc(STORE_BYTES);
    if (!p->store) {
        fprintf(stderr, "tinydaw: out of memory for a project\n");
        exit(1);
    }
    char *at = p->store;
#define STORE_CARVE(f, T, n) p->f = (T *)at; at += 0 STORE_SIZE(f, T, n);
    STORE_PARTS(STORE_CARVE)
    p->bpm = 120;
    session_reset(p);
    project_buses_default(p);
    p->ts_num = p->ts_den = 4;
    p->nchanges = 0;
    p->a4 = 440;
    tuning_equal(&p->tuning);
    p->master = 0.8f;
    p->preview = -1;
    p->ntracks = DEFAULT_TRACKS;
    p->inst_sample = -1;
    p->inst_root = 60;
    for (int i = 0; i < NPADS; i++) p->pads[i] = (Pad){-1, PAD_ONESHOT, 0.8f, 0, 0, 0, PAD_SAMPLE, 0};
    for (int i = 0; i < MAX_TRACKS; i++) {
        track_defaults(&p->tracks[i]);
        snprintf(p->tracks[i].name, sizeof p->tracks[i].name, "Track %d", i + 1);
    }
    p->fx = (MasterFx){.delay_div = 4, .delay_feedback = 0.35f, .delay_tone = 0.5f, .delay_level = 0.8f,
                       .reverb_size = 0.6f, .reverb_damp = 0.4f, .reverb_level = 0.8f,
                       .sc_source = -1, .sc_release = 180, .bend_range = 2,
                       .comp_thresh = -18, .comp_ratio = 2.5f, .comp_attack = 15, .comp_release = 180,
                       .comp_makeup = 3, .limit_ceiling = -1};
}


int project_add_track(Project *p, const char *name)
{
    if (p->ntracks >= MAX_TRACKS) return -1;
    Track *t = &p->tracks[p->ntracks];
    track_defaults(t);
    if (name) snprintf(t->name, sizeof t->name, "%s", name);
    else snprintf(t->name, sizeof t->name, "Track %d", p->ntracks + 1);
    return p->ntracks++;
}

long project_end(const Project *p)
{
    long end = 0;
    for (int i = 0; i < p->nclips; i++)
        if (p->clips[i].start + p->clips[i].length > end)
            end = p->clips[i].start + p->clips[i].length;
    return end;
}

void note_name(int note, char *buf, size_t n)
{
    static const char *names[12] = {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};
    if (note < 0) note = 0;
    snprintf(buf, n, "%s%d", names[note % 12], note / 12 - 1);
}

/* ---------------------------------------------------------------- resampling */

/* Converts interleaved audio by `ratio` (out rate / in rate). Returns malloc'd data. */
static float *resample(const float *in, long frames, int channels, double ratio, long *out_frames,
                       int quality)
{
    long cap = (long)ceil(frames * ratio) + 64;
    float *out = malloc((size_t)cap * channels * sizeof(float));
    if (!out) return NULL;
    SRC_DATA d;
    memset(&d, 0, sizeof d);
    d.data_in = in;
    d.input_frames = frames;
    d.data_out = out;
    d.output_frames = cap;
    d.src_ratio = ratio;
    d.end_of_input = 1;
    if (src_simple(&d, quality, channels) != 0) {
        free(out);
        return NULL;
    }
    *out_frames = d.output_frames_gen;
    return out;
}

/* ---------------------------------------------------------------- samples */

static int build_peaks(Sample *s)
{
    free(s->peak_min);
    free(s->peak_max);
    s->npeaks = (s->frames + PEAK_BLOCK - 1) / PEAK_BLOCK;
    s->peak_min = malloc(s->npeaks * sizeof(float));
    s->peak_max = malloc(s->npeaks * sizeof(float));
    if (!s->peak_min || !s->peak_max) return -1;
    for (long b = 0; b < s->npeaks; b++) {
        float lo = 1, hi = -1;
        long end = (b + 1) * PEAK_BLOCK < s->frames ? (b + 1) * PEAK_BLOCK : s->frames;
        for (long i = b * PEAK_BLOCK; i < end; i++) {
            float v = 0.5f * (s->data[2 * i] + s->data[2 * i + 1]);
            if (v < lo) lo = v;
            if (v > hi) hi = v;
        }
        s->peak_min[b] = lo;
        s->peak_max[b] = hi;
    }
    return 0;
}

int sample_add(Project *p, const char *name, float *data, long frames)
{
    if (p->nsamples >= MAX_SAMPLES || frames <= 0) {
        free(data);
        return -1;
    }
    Sample *s = &p->samples[p->nsamples];
    memset(s, 0, sizeof *s);
    snprintf(s->name, sizeof s->name, "%s", name);
    s->data = data;
    s->frames = frames;
    if (build_peaks(s) != 0) {
        free(s->peak_min);
        free(s->peak_max);
        free(data);
        memset(s, 0, sizeof *s);
        return -1;
    }
    return p->nsamples++;
}

void sample_minmax(const Sample *s, long f0, long f1, float *lo, float *hi)
{
    if (f0 < 0) f0 = 0;
    if (f1 > s->frames) f1 = s->frames;
    *lo = 0;
    *hi = 0;
    if (f1 <= f0) return;
    float a = 1, b = -1;
    if (f1 - f0 >= 2 * PEAK_BLOCK) {             /* wide range: use the overview */
        for (long i = f0 / PEAK_BLOCK; i <= (f1 - 1) / PEAK_BLOCK; i++) {
            if (s->peak_min[i] < a) a = s->peak_min[i];
            if (s->peak_max[i] > b) b = s->peak_max[i];
        }
    } else {                                     /* zoomed in: read the frames */
        for (long i = f0; i < f1; i++) {
            float v = 0.5f * (s->data[2 * i] + s->data[2 * i + 1]);
            if (v < a) a = v;
            if (v > b) b = v;
        }
    }
    *lo = a;
    *hi = b;
}

/* ---------------------------------------------------------------- generation */

static uint32_t rng_state = 0x9E3779B9u;

static float noise(void)
{
    rng_state ^= rng_state << 13;
    rng_state ^= rng_state >> 17;
    rng_state ^= rng_state << 5;
    return (float)(rng_state / 2147483647.5 - 1.0);
}

/* Band-limited step correction, so square and saw don't alias badly. */
static double polyblep(double t, double dt)
{
    if (t < dt) {
        t /= dt;
        return t + t - t * t - 1.0;
    }
    if (t > 1.0 - dt) {
        t = (t - 1.0) / dt;
        return t * t + t + t + 1.0;
    }
    return 0.0;
}

/* Synthesizes a sound at the current project rate. */
static float *render_gen(const GenParams *g, double bpm, long *frames)
{
    long n = (long)(g->beats * 60.0 / bpm * SR);
    if (n < 16) n = 16;
    float *d = malloc((size_t)n * 2 * sizeof(float));
    if (!d) return NULL;

    int drum = g->wave >= WAVE_KICK;
    double freq = tuning_hz_current(g->a4, g->note);
    double dt = freq / SR, phase = 0, prev_noise = 0;
    long attack = drum ? 0 : (long)(g->attack_ms * SR / 1000);
    long release = drum ? SR / 200 : (long)(g->release_ms * SR / 1000);
    if (attack + release > n) {                  /* keep both ramps inside the sound */
        double k = (double)n / (attack + release);
        attack = (long)(attack * k);
        release = (long)(release * k);
    }
    /* the hat's brightness comes from differencing noise, which depends on the rate;
     * scale it so the hat sounds the same at 44.1 kHz and 192 kHz */
    double hat_gain = 0.5 * sqrt(48000.0 / SR);

    for (long i = 0; i < n; i++) {
        double t = (double)i / SR, s = 0;
        switch (g->wave) {
        case WAVE_SINE:
            s = sin(2 * PI * phase);
            break;
        case WAVE_SQUARE:
            s = (phase < 0.5 ? 1.0 : -1.0) + polyblep(phase, dt) - polyblep(fmod(phase + 0.5, 1.0), dt);
            s *= 0.7;
            break;
        case WAVE_SAW:
            s = (2 * phase - 1) - polyblep(phase, dt);
            s *= 0.7;
            break;
        case WAVE_TRIANGLE:
            s = 2 * fabs(2 * phase - 1) - 1;
            break;
        case WAVE_NOISE:
            s = noise() * 0.6;
            break;
        case WAVE_KICK: {                        /* sine with a falling pitch */
            double f = 48 + 120 * exp(-t * 30);
            phase += f / SR;
            s = sin(2 * PI * phase) * exp(-t * 7);
            break;
        }
        case WAVE_SNARE:                         /* noise burst over a short tone */
            s = noise() * exp(-t * 20) * 0.7 + sin(2 * PI * 185 * t) * exp(-t * 28) * 0.5;
            break;
        case WAVE_HAT: {                         /* differentiated noise = bright hiss */
            double w = noise();
            s = (w - prev_noise) * hat_gain * exp(-t * 45);
            prev_noise = w;
            break;
        }
        }
        if (!drum) {
            phase += dt;
            if (phase >= 1.0) phase -= 1.0;
        }
        double env = 1.0;
        if (attack > 0 && i < attack) env = (double)i / attack;
        if (release > 0 && i >= n - release) env = fmin(env, (double)(n - 1 - i) / release);
        float v = (float)(s * env * g->volume);
        d[2 * i] = v;
        d[2 * i + 1] = v;
    }
    *frames = n;
    return d;
}

int sample_generate(Project *p, const GenParams *g)
{
    long n;
    tuning_set_current(p->tuning.kind ? &p->tuning : NULL, p->key_root);
    float *d = render_gen(g, p->bpm, &n);
    if (!d) return -1;
    char name[96], nn[16];
    if (g->wave >= WAVE_KICK) {
        snprintf(name, sizeof name, "%s %gb", WAVE_NAMES[g->wave], g->beats);
    } else {
        note_name(g->note, nn, sizeof nn);
        snprintf(name, sizeof name, "%s %s %gb", WAVE_NAMES[g->wave], nn, g->beats);
    }
    int idx = sample_add(p, name, d, n);
    if (idx >= 0) {
        p->samples[idx].generated = 1;
        p->samples[idx].gen = *g;
        p->samples[idx].gen_bpm = p->bpm;
    }
    return idx;
}

float *render_notes(const GenParams *g, double bpm, const int *notes, int n, long *frames)
{
    float *acc = NULL;
    long len = 0;
    float gain = 0.8f / sqrtf((float)(n > 0 ? n : 1));   /* keeps 3-5 note chords near unity */
    for (int k = 0; k < n; k++) {
        GenParams one = *g;
        one.note = notes[k];
        long l;
        float *d = render_gen(&one, bpm, &l);
        if (!d) {
            free(acc);
            return NULL;
        }
        if (!acc) {
            acc = d;
            len = l;
            for (long i = 0; i < 2 * len; i++) acc[i] *= gain;
        } else {
            for (long i = 0; i < 2 * len && i < 2 * l; i++) acc[i] += d[i] * gain;
            free(d);
        }
    }
    *frames = len;
    return acc;
}

int sample_generate_notes(Project *p, const GenParams *g, const int *notes, int n, const char *name)
{
    tuning_set_current(p->tuning.kind ? &p->tuning : NULL, p->key_root);
    if (n < 1 || n > 6) return -1;
    long len;
    float *d = render_notes(g, p->bpm, notes, n, &len);
    if (!d) return -1;
    int idx = sample_add(p, name, d, len);
    if (idx >= 0) {
        Sample *s = &p->samples[idx];
        s->generated = 1;
        s->gen = *g;
        s->gen_bpm = p->bpm;
        s->nchord = n;
        memcpy(s->chord, notes, (size_t)n * sizeof(int));
    }
    return idx;
}

/* A cycle drawn on the canvas, played as a tone: the stroke is one period of the oscillator, read
 * with a straight line between its points, and everything else (pitch, length, envelope, volume)
 * comes from the Generator's own settings. The middle of the canvas is silence, so the shape's
 * offset is taken out first: a stroke that sits high still sings rather than thumping. */
float *render_drawn(const GenParams *g, double bpm, const float *cycle, int ncycle, long *frames)
{
    *frames = 0;
    if (!cycle || ncycle < 2) return NULL;
    long n = (long)(g->beats * 60.0 / bpm * SR);
    if (n < 16) n = 16;
    float *d = malloc((size_t)n * 2 * sizeof(float));
    if (!d) return NULL;
    float *shape = malloc((size_t)ncycle * sizeof(float));
    if (!shape) {
        free(d);
        return NULL;
    }
    double mean = 0;
    for (int k = 0; k < ncycle; k++) mean += cycle[k];
    mean /= ncycle;
    for (int k = 0; k < ncycle; k++) shape[k] = (float)(cycle[k] - mean);
    double freq = tuning_hz_current(g->a4, g->note), dt = freq / SR, phase = 0;
    long attack = (long)(g->attack_ms * SR / 1000), release = (long)(g->release_ms * SR / 1000);
    if (attack + release > n) {                  /* keep both ramps inside the sound */
        double k = (double)n / (attack + release);
        attack = (long)(attack * k);
        release = (long)(release * k);
    }
    for (long i = 0; i < n; i++) {
        double x = phase * ncycle, k0 = floor(x), f = x - k0;
        int a = (int)k0 % ncycle, b = (a + 1) % ncycle;
        double s = shape[a] + (shape[b] - shape[a]) * f;
        double env = 1.0;
        if (attack > 0 && i < attack) env = (double)i / attack;
        if (release > 0 && i >= n - release) env = fmin(env, (double)(n - 1 - i) / release);
        float v = (float)(s * env * g->volume);
        d[2 * i] = v;
        d[2 * i + 1] = v;
        phase += dt;
        if (phase >= 1.0) phase -= 1.0;
    }
    free(shape);
    *frames = n;
    return d;
}

int sample_generate_wave(Project *p, const GenParams *g, const float *cycle, int ncycle, const char *name)
{
    tuning_set_current(p->tuning.kind ? &p->tuning : NULL, p->key_root);
    if (ncycle < 2) return -1;
    if (ncycle > DRAWN_POINTS) ncycle = DRAWN_POINTS;
    long len;
    float *d = render_drawn(g, p->bpm, cycle, ncycle, &len);
    if (!d) return -1;
    int idx = sample_add(p, name, d, len);
    if (idx >= 0) {
        Sample *s = &p->samples[idx];
        s->drawn = 1;
        s->gen = *g;
        s->gen_bpm = p->bpm;
        s->ncycle = ncycle;
        memcpy(s->cycle, cycle, (size_t)ncycle * sizeof(float));
    }
    return idx;
}

/* ---------------------------------------------------------------- drum loops */

/* One drum hit (mono) for a lane, synthesized at the project rate. */
static float *drum_hit(int lane, const BeatSpec *b, long *len)
{
    static const double seconds[DRUM_LANES] = {0, 0.35, 0.45, 0.2, 0.9, 0.15};
    double secs = lane == 0 ? fmin(2.2, 7.0 / b->kick_decay) : seconds[lane];
    long n = (long)(secs * SR);
    float *d = calloc((size_t)n, sizeof(float));
    if (!d) return NULL;
    double phase = 0, prev = 0, prev2 = 0, lp = 0, bright = sqrt(48000.0 / SR);
    for (long i = 0; i < n; i++) {
        double t = (double)i / SR, s = 0, w = noise();
        double hp = (w - prev) * bright, hp2 = (hp - prev2);   /* brighter and brighter noise */
        prev = w;
        prev2 = hp;
        switch (lane) {
        case 0: {                                /* kick: pitch drop onto a tuned body, short click */
            double f = b->kick_hz * (1 + 2.5 * exp(-t * 65));   /* settles on pitch within ~50 ms */
            phase += f / SR;
            s = sin(2 * PI * phase) * exp(-t * b->kick_decay) + w * exp(-t * 400) * 0.25;
            s = tanh(1.6 * s) / tanh(1.6);
            break;
        }
        case 1:                                  /* snare: two tuned modes and a noise burst */
            s = sin(2 * PI * b->snare_hz * t) * exp(-t * 30) * 0.45 +
                sin(2 * PI * b->snare_hz * 1.6 * t) * exp(-t * 38) * 0.2 + w * exp(-t * 21) * 0.6;
            break;
        case 2: {                                /* clap: three quick bursts and a tail */
            double env = 0;
            for (int k = 0; k < 3; k++) {
                double tk = t - k * 0.011;
                if (tk >= 0) env += exp(-tk * 320);
            }
            if (t > 0.03) env += 0.55 * exp(-(t - 0.03) * 16);
            lp += 0.35 * (hp - lp);                /* band-limit the hiss to mid-highs */
            s = lp * env * 1.6;
            break;
        }
        case 3:                                  /* closed hat */
            s = hp2 * 0.5 * exp(-t * b->hat_decay);
            break;
        case 4:                                  /* open hat */
            s = hp2 * 0.45 * exp(-t * b->open_decay);
            break;
        case 5:                                  /* percussion: rim/woodblock */
            s = sin(2 * PI * 1700 * t) * exp(-t * 60) * 0.5 + sin(2 * PI * 820 * t) * exp(-t * 80) * 0.3 +
                w * exp(-t * 300) * 0.3;
            break;
        }
        d[i] = (float)s;
    }
    *len = n;
    return d;
}

float *render_beat(const BeatSpec *b, int mask, double bpm, long *frames)
{
    static const float lane_gain[DRUM_LANES] = {0.9f, 0.7f, 0.65f, 0.38f, 0.32f, 0.45f};
    int steps = b->steps == 32 ? 32 : 16;
    double sd = 60.0 / bpm / 4 * SR;             /* frames per 16th */
    long n = (long)llround(steps * sd);
    float *out = calloc((size_t)n * 2, sizeof(float));
    if (!out) return NULL;
    /* where every hit lands, for all lanes (chokes need them even for lanes not rendered) */
    long at[DRUM_LANES][96];
    float vel[DRUM_LANES][96];
    int count[DRUM_LANES] = {0};
    for (int lane = 0; lane < DRUM_LANES; lane++) {
        for (int st = 0; st < steps && b->lanes[lane][st]; st++) {
            char c = b->lanes[lane][st];
            float v = c == 'X' ? 1.2f : c == 'x' ? 1.0f : c == 'o' ? 0.42f : c == 'r' ? 0.65f : 0;
            if (v == 0) continue;
            double pos = st * sd;
            if (b->swing8 && st % 4 == 2) pos += b->swing * 2 * sd;      /* late off-beat 8ths */
            else if (!b->swing8 && st % 2 == 1) pos += b->swing * sd;    /* late off-beat 16ths */
            for (int h = 0; h < (c == 'r' ? 3 : 1); h++) {
                at[lane][count[lane]] = (long)llround(pos + h * sd / 3) % n;
                vel[lane][count[lane]++] = v * (h ? 0.8f : 1.0f);
            }
        }
    }
    for (int lane = 0; lane < DRUM_LANES; lane++) {
        if (!(mask & (1 << lane)) || !count[lane]) continue;
        long hl;
        float *hit = drum_hit(lane, b, &hl);
        if (!hit) continue;
        for (int k = 0; k < count[lane]; k++) {
            /* chokes, as on a drum machine: a new kick cuts off the last one, and a closed
             * or open hat cuts off a ringing open hat */
            long limit = hl;
            int chokers[2] = {lane == 0 ? 0 : lane == 4 ? 3 : -1, lane == 4 ? 4 : -1};
            for (int c = 0; c < 2; c++) {
                if (chokers[c] < 0) continue;
                for (int j = 0; j < count[chokers[c]]; j++) {
                    long d = ((at[chokers[c]][j] - at[lane][k]) % n + n) % n;
                    if (d > 0 && d < limit) limit = d;
                }
            }
            float g = vel[lane][k] * lane_gain[lane] * (float)b->volume;
            long fade = limit < hl ? (limit < 96 ? limit : 96) : 0;
            for (long i = 0; i < limit; i++) {   /* tails wrap round, so the loop repeats seamlessly */
                float e = fade && i >= limit - fade ? (float)(limit - i) / fade : 1.0f;
                long idx = (at[lane][k] + i) % n;
                out[2 * idx] += hit[i] * g * e;
                out[2 * idx + 1] += hit[i] * g * e;
            }
        }
        free(hit);
    }
    *frames = n;
    return out;
}

float *render_hit(const BeatSpec *b, int lane, long *frames)
{
    static const float lane_gain[DRUM_LANES] = {0.9f, 0.7f, 0.65f, 0.38f, 0.32f, 0.45f};
    if (lane < 0 || lane >= DRUM_LANES) return NULL;
    long n;
    float *mono = drum_hit(lane, b, &n);
    if (!mono) return NULL;
    float *d = malloc((size_t)n * 2 * sizeof(float));
    if (d) {
        float g = lane_gain[lane] * (float)b->volume;
        for (long i = 0; i < n; i++) {
            float e = n - i < 96 ? (float)(n - i) / 96 : 1.0f;   /* no click at the end */
            d[2 * i] = d[2 * i + 1] = mono[i] * g * e;
        }
    }
    free(mono);
    *frames = n;
    return d;
}

int sample_generate_hit(Project *p, const BeatSpec *b, int lane, const char *name)
{
    long len;
    float *d = render_hit(b, lane, &len);
    if (!d) return -1;
    int idx = sample_add(p, name, d, len);
    if (idx >= 0) {
        Sample *s = &p->samples[idx];
        s->generated = 1;
        s->is_beat = 2;
        s->beat = *b;
        s->beat_mask = lane;
        s->gen_bpm = p->bpm;
    }
    return idx;
}

int sample_generate_beat(Project *p, const BeatSpec *b, int mask, const char *name)
{
    long len;
    float *d = render_beat(b, mask, p->bpm, &len);
    if (!d) return -1;
    int idx = sample_add(p, name, d, len);
    if (idx >= 0) {
        Sample *s = &p->samples[idx];
        s->generated = 1;
        s->is_beat = 1;
        s->beat = *b;
        s->beat_mask = mask;
        s->gen_bpm = p->bpm;
    }
    return idx;
}

/* ---------------------------------------------------------------- import */

/* Reads a file as stereo float at the project rate. */
static float *load_file(const char *path, long *frames, char *err, size_t errlen)
{
    SF_INFO info;
    memset(&info, 0, sizeof info);
    SNDFILE *sf = sf_open(path, SFM_READ, &info);
    if (!sf) {
        snprintf(err, errlen, "%s", sf_strerror(NULL));
        return NULL;
    }
    if (info.frames <= 0 || info.channels <= 0 || info.samplerate <= 0) {
        sf_close(sf);
        snprintf(err, errlen, "file has no audio");
        return NULL;
    }
    if (info.channels > MAX_IMPORT_CHANNELS) {
        sf_close(sf);
        snprintf(err, errlen, "file has too many channels (%d; at most %d)", info.channels, MAX_IMPORT_CHANNELS);
        return NULL;
    }
    if ((sf_count_t)info.frames > (sf_count_t)MAX_IMPORT_SECONDS * info.samplerate) {
        sf_close(sf);
        snprintf(err, errlen, "file is too long (at most %ld hours)", MAX_IMPORT_SECONDS / 3600);
        return NULL;
    }
    if ((uint64_t)info.frames > SIZE_MAX / ((uint64_t)info.channels * sizeof(float))) {
        sf_close(sf);
        snprintf(err, errlen, "file is too large");
        return NULL;
    }
    float *raw = malloc((size_t)info.frames * info.channels * sizeof(float));
    if (!raw) {
        sf_close(sf);
        snprintf(err, errlen, "out of memory");
        return NULL;
    }
    long got = (long)sf_readf_float(sf, raw, info.frames);
    sf_close(sf);
    if (got <= 0) {
        free(raw);
        snprintf(err, errlen, "could not read audio");
        return NULL;
    }

    float *st = malloc((size_t)got * 2 * sizeof(float));   /* mono -> both sides, >2 -> first two */
    if (!st) {
        free(raw);
        snprintf(err, errlen, "out of memory");
        return NULL;
    }
    int ch = info.channels;
    for (long i = 0; i < got; i++) {
        st[2 * i] = raw[i * ch];
        st[2 * i + 1] = raw[i * ch + (ch > 1)];
    }
    free(raw);

    if (info.samplerate == SR) {
        if (got > MAX_PROJECT_FRAME) {
            free(st);
            snprintf(err, errlen, "file is longer than a 2-hour song");
            return NULL;
        }
        *frames = got;
        return st;
    }
    float *out = resample(st, got, 2, (double)SR / info.samplerate, frames, SRC_SINC_MEDIUM_QUALITY);
    if (out && *frames > MAX_PROJECT_FRAME) {
        free(out);
        out = NULL;
        snprintf(err, errlen, "file is longer than a 2-hour song");
    }
    free(st);
    if (!out) snprintf(err, errlen, "could not convert the sample rate");
    return out;
}

int sample_import(Project *p, const char *path, char *err, size_t errlen)
{
    long n;
    float *d = load_file(path, &n, err, errlen);
    if (!d) return -1;
    int idx = sample_add(p, path_base(path), d, n);
    if (idx < 0) {
        snprintf(err, errlen, "library is full");
        return -1;
    }
    char *full = full_path(path);
    snprintf(p->samples[idx].path, sizeof p->samples[idx].path, "%s", full ? full : path);
    free(full);
    return idx;
}

/* ---------------------------------------------------------------- variants: pitched and reversed copies */

/* The audio of `src` shifted `semis` semitones and/or reversed, at the project rate.
 * Plain synthesized tones and chords are made again at the new pitch (exact); anything else is
 * resampled with libsamplerate. */
/* WSOLA: the sound cut into overlapping 46 ms frames, each taken from where it lines up best
 * with the one before (within 12 ms of where time alone would put it), and laid down at the new
 * spacing. Rhythm stretches, pitch stays. */
float *time_stretch(const float *in, long n, double factor, long *out_n)
{
    long on = (long)(n * factor);
    if (on < 16) on = 16;
    float *out = calloc((size_t)on * 2, sizeof(float));
    if (!out) return NULL;
    int N = (int)(SR * 0.046) & ~1, Ho = N / 2, D = (int)(SR * 0.012);
    double *win = malloc((size_t)N * sizeof(double));
    if (!win) {
        free(out);
        return NULL;
    }
    for (int i = 0; i < N; i++) win[i] = 0.5 - 0.5 * cos(2 * PI * i / N);
    long prev = 0;                               /* where the last frame came from */
    for (long k = 0; k * Ho < on; k++) {
        long nominal = (long)(k * Ho / factor), best = nominal;
        if (k > 0) {                             /* line it up with the natural continuation */
            long want = prev + Ho;
            double bc = -1e30;
            for (long d = -D; d <= D; d += 2) {
                long cand = nominal + d;
                if (cand < 0 || cand + N / 2 >= n) continue;
                double c = 0;
                for (int i = 0; i < N / 2; i += 4) {
                    long a = want + i, b = cand + i;
                    if (a >= n) break;
                    c += (in[2 * a] + in[2 * a + 1]) * (in[2 * b] + in[2 * b + 1]);
                }
                if (c > bc) {
                    bc = c;
                    best = cand;
                }
            }
        }
        prev = best;
        long o = k * Ho;
        for (int i = 0; i < N && o + i < on; i++) {
            long si = best + i;
            if (si < 0 || si >= n) continue;
            out[2 * (o + i)] += (float)(in[2 * si] * win[i]);
            out[2 * (o + i) + 1] += (float)(in[2 * si + 1] * win[i]);
        }
    }
    free(win);
    *out_n = on;
    return out;
}

static float *layer_render(const Sample *s, int lvl, int n, int rr, long *frames);

static float *variant_render(const Sample *s, int semis, int reverse, double stretch, long *frames)
{
    float *d = NULL;
    long n = 0;
    if (semis == 0) {
        d = malloc((size_t)s->frames * 2 * sizeof(float));
        if (d) memcpy(d, s->data, (size_t)s->frames * 2 * sizeof(float));
        n = s->frames;
    } else if (s->synth) {                       /* made again at the new pitch */
        SynthSound q = s->syn;
        q.note += semis;
        d = render_synth(&q, &n);
    } else if (s->drawn) {                       /* the drawn shape, made again at the new pitch */
        GenParams g = s->gen;
        g.note += semis;
        d = render_drawn(&g, s->gen_bpm, s->cycle, s->ncycle, &n);
    } else if (s->generated && !s->is_beat && s->gen.wave < WAVE_KICK) {
        GenParams g = s->gen;
        if (s->nchord) {
            int notes[6];
            for (int k = 0; k < s->nchord; k++) notes[k] = s->chord[k] + semis;
            d = render_notes(&g, s->gen_bpm, notes, s->nchord, &n);
        } else {
            g.note += semis;
            d = render_gen(&g, s->gen_bpm, &n);
        }
    } else {
        d = resample(s->data, s->frames, 2, pow(2.0, -semis / 12.0), &n, SRC_SINC_MEDIUM_QUALITY);
    }
    if (d && stretch > 0 && fabs(stretch - 1) > 1e-6) {
        long sn;
        float *st = time_stretch(d, n, stretch, &sn);
        free(d);
        d = st;
        n = sn;
    }
    if (d && reverse) {
        for (long i = 0, j = n - 1; i < j; i++, j--) {
            float l = d[2 * i], r = d[2 * i + 1];
            d[2 * i] = d[2 * j];
            d[2 * i + 1] = d[2 * j + 1];
            d[2 * j] = l;
            d[2 * j + 1] = r;
        }
    }
    *frames = n;
    return d;
}

int sample_base(const Project *p, int s)
{
    while (s >= 0 && s < p->nsamples && p->samples[s].pitched) s = p->samples[s].src;
    return s;
}

static double stretch_of(const Sample *s) { return s->stretch > 0 ? s->stretch : 1; }

int sample_variant(Project *p, int src, int semis, int reverse)
{
    double st = src >= 0 && src < p->nsamples && p->samples[src].pitched ? stretch_of(&p->samples[src]) : 1;
    return sample_variant_ex(p, src, semis, reverse, st);
}

int sample_variant_ex(Project *p, int src, int semis, int reverse, double stretch)
{
    tuning_set_current(p->tuning.kind ? &p->tuning : NULL, p->key_root);
    src = sample_base(p, src);
    if (src < 0 || src >= p->nsamples) return -1;
    if (fabs(stretch - 1) < 1e-6) stretch = 1;
    if (semis == 0 && !reverse && stretch == 1) return src;
    for (int i = 0; i < p->nsamples; i++) {
        const Sample *o = &p->samples[i];
        if (o->pitched && o->src == src && o->semis == semis && o->reversed == !!reverse &&
            fabs(stretch_of(o) - stretch) < 1e-6)
            return i;
    }
    char name[96];
    snprintf(name, sizeof name, "%.70s%s%s", p->samples[src].name, reverse ? " rev" : "", "");
    if (semis) snprintf(name + strlen(name), sizeof name - strlen(name), " %+d", semis);
    if (stretch != 1) snprintf(name + strlen(name), sizeof name - strlen(name), " x%.2f", stretch);
    long n;
    float *d = variant_render(&p->samples[src], semis, reverse, stretch, &n);
    if (!d) return -1;
    int idx = sample_add(p, name, d, n);
    if (idx >= 0) {
        Sample *t = &p->samples[idx];
        t->pitched = 1;
        t->src = src;
        t->semis = semis;
        t->reversed = !!reverse;
        t->stretch = stretch;
    }
    return idx;
}

/* A recipe sound made again at `bpm` (beat loops, chords, tones and sung lines are made in beats),
 * reusing one made before. -1 when `s` isn't made at a tempo. */
static int remake_at_bpm(Project *p, int s, double bpm)
{
    tuning_set_current(p->tuning.kind ? &p->tuning : NULL, p->key_root);
    const Sample *b = &p->samples[s];
    int kind = b->drawn ? 4 : b->vocal ? 3 : b->is_beat == 1 ? 1 : b->generated && !b->is_beat && b->gen.wave < WAVE_KICK ? 2 : 0;
    if (!kind) return -1;
    for (int i = 0; i < p->nsamples; i++) {      /* made at this tempo already? */
        const Sample *o = &p->samples[i];
        if (o->removed || o->pitched) continue;
        if (kind == 3 && o->vocal && fabs(o->voc.bpm - bpm) < 1e-6) {
            VocalSpec a = o->voc, c = b->voc;
            a.bpm = c.bpm = 0;
            if (!memcmp(&a, &c, sizeof a)) return i;
        } else if (kind == 1 && o->is_beat == 1 && fabs(o->gen_bpm - bpm) < 1e-6 && o->beat_mask == b->beat_mask &&
                   !memcmp(&o->beat, &b->beat, sizeof o->beat)) {
            return i;
        } else if (kind == 2 && o->generated && !o->is_beat && fabs(o->gen_bpm - bpm) < 1e-6 &&
                   !memcmp(&o->gen, &b->gen, sizeof o->gen) && o->nchord == b->nchord &&
                   !memcmp(o->chord, b->chord, sizeof o->chord)) {
            return i;
        } else if (kind == 4 && o->drawn && fabs(o->gen_bpm - bpm) < 1e-6 && o->ncycle == b->ncycle &&
                   !memcmp(&o->gen, &b->gen, sizeof o->gen) && !memcmp(o->cycle, b->cycle, sizeof o->cycle)) {
            return i;
        }
    }
    char name[96];
    snprintf(name, sizeof name, "%s", b->name);
    double keep = p->bpm;
    int idx = -1;
    if (kind == 3) {
        VocalSpec v = b->voc;
        v.bpm = bpm;
        char err[200];
        idx = sample_generate_vocal(p, &v, name, err, sizeof err);
    } else {
        p->bpm = bpm;
        if (kind == 1) {
            BeatSpec spec = b->beat;
            idx = sample_generate_beat(p, &spec, b->beat_mask, name);
        } else if (kind == 4) {
            GenParams g = b->gen;
            idx = sample_generate_wave(p, &g, b->cycle, b->ncycle, name);
        } else if (b->nchord) {
            GenParams g = b->gen;
            int chord[6];
            memcpy(chord, b->chord, sizeof chord);
            idx = sample_generate_notes(p, &g, chord, b->nchord, name);
        } else {
            GenParams g = b->gen;
            idx = sample_generate(p, &g);
        }
        p->bpm = keep;
    }
    if (idx >= 0) {
        snprintf(p->samples[idx].name, sizeof p->samples[idx].name, "%s", name);
        p->samples[idx].hidden = 1;              /* a copy for clips, not a new library sound */
    }
    return idx;
}

int sample_at_tempo(Project *p, int s, double ratio)
{
    if (s < 0 || s >= p->nsamples || ratio <= 0) return -1;
    const Sample *cur = &p->samples[s];
    int base = sample_base(p, s);
    int semis = cur->pitched ? cur->semis : 0, rev = cur->pitched ? cur->reversed : 0;
    double st = cur->pitched ? stretch_of(cur) : 1;
    const Sample *b = &p->samples[base];
    if (b->vocal) {
        int nb = remake_at_bpm(p, base, b->voc.bpm / ratio);
        return nb < 0 ? -1 : sample_variant_ex(p, nb, semis, rev, st);
    }
    if (b->is_beat == 1 || b->drawn || (b->generated && !b->is_beat && b->gen.wave < WAVE_KICK)) {
        int nb = remake_at_bpm(p, base, b->gen_bpm / ratio);
        return nb < 0 ? -1 : sample_variant_ex(p, nb, semis, rev, st);
    }
    if (b->synth || b->is_beat == 2 || b->generated) return -1;   /* one-shots keep their length */
    return sample_variant_ex(p, base, semis, rev, st * ratio);     /* audio: stretched */
}

int sample_pitched(Project *p, int src, int semis)
{
    int base = sample_base(p, src);
    int rev = src >= 0 && src < p->nsamples && p->samples[src].pitched ? p->samples[src].reversed : 0;
    int have = src >= 0 && src < p->nsamples && p->samples[src].pitched ? p->samples[src].semis : 0;
    return sample_variant(p, base, have + semis, rev);
}

/* ---------------------------------------------------------------- rate change */

int project_set_rate(Project *p, int rate, char *msg, size_t msglen)
{
    if (rate == g_rate) {
        snprintf(msg, msglen, "Project rate is already %d Hz", rate);
        return 0;
    }
    double ratio = (double)rate / g_rate;
    int old_rate = g_rate, rebuilt = 0, resampled = 0, failed = 0;
    g_rate = rate;                               /* render_gen and load_file use it */
    tuning_set_current(p->tuning.kind ? &p->tuning : NULL, p->key_root);

    for (int i = 0; i < p->nsamples; i++) {
        Sample *s = &p->samples[i];
        float *nd = NULL;
        long nf = 0;
        char err[128];
        if (s->synth) nd = render_synth(&s->syn, &nf);
        else if (s->vocal) nd = render_vocal(&s->voc, &nf, err, sizeof err);
        else if (s->is_beat == 2) nd = render_hit(&s->beat, s->beat_mask, &nf);
        else if (s->is_beat) nd = render_beat(&s->beat, s->beat_mask, s->gen_bpm, &nf);
        else if (s->drawn) nd = render_drawn(&s->gen, s->gen_bpm, s->cycle, s->ncycle, &nf);
        else if (s->generated && s->nchord) nd = render_notes(&s->gen, s->gen_bpm, s->chord, s->nchord, &nf);
        else if (s->generated) nd = render_gen(&s->gen, s->gen_bpm, &nf);
        else if (s->path[0]) nd = load_file(s->path, &nf, err, sizeof err);
        else if (s->pitched && s->src >= 0 && s->src < i)
            nd = variant_render(&p->samples[s->src], s->semis, s->reversed, s->stretch, &nf);
        else if (s->is_layer && s->src >= 0 && s->src < i)
            nd = layer_render(&p->samples[s->src], s->layer_lvl, s->layer_n, s->layer_rr, &nf);
        if (nd) {
            rebuilt++;
        } else {
            nd = resample(s->data, s->frames, 2, ratio, &nf, SRC_SINC_BEST_QUALITY);
            if (!nd) {
                failed++;
                continue;
            }
            resampled++;
        }
        free(s->data);
        s->data = nd;
        s->frames = nf;
        build_peaks(s);
    }
    for (int i = 0; i < p->nnotes; i++) {
        p->notes[i].start = llround(p->notes[i].start * ratio);
        p->notes[i].length = llround(p->notes[i].length * ratio);
        if (p->notes[i].length < 1) p->notes[i].length = 1;
        p->notes[i].fade_in = llround(p->notes[i].fade_in * ratio);
        p->notes[i].fade_out = llround(p->notes[i].fade_out * ratio);
        if (p->notes[i].fade_in > p->notes[i].length) p->notes[i].fade_in = p->notes[i].length;
        if (p->notes[i].fade_out > p->notes[i].length) p->notes[i].fade_out = p->notes[i].length;
    }
    for (int i = 0; i < p->nautos; i++) p->autos[i].at = llround(p->autos[i].at * ratio);
    for (int c = 0; c < p->nclips; c++) {
        Clip *cl = &p->clips[c];
        long frames = p->samples[cl->sample].frames;
        cl->start = llround(cl->start * ratio);
        cl->offset = llround(cl->offset * ratio);
        cl->length = llround(cl->length * ratio);
        if (cl->pattern) continue;               /* note and drum clips aren't bound by a sound's length */
        if (cl->offset > frames - 1) cl->offset = frames - 1;
        if (cl->offset + cl->length > frames) cl->length = frames - cl->offset;
        if (cl->length < 1) cl->length = 1;
    }
    p->playhead = llround(p->playhead * ratio);
    p->loop_start = llround(p->loop_start * ratio);
    p->loop_end = llround(p->loop_end * ratio);
    p->preview = -1;
    voices_clear(p);

    int n = snprintf(msg, msglen, "Project rate %g kHz (was %g): %d sounds rebuilt at full quality",
                     rate / 1000.0, old_rate / 1000.0, rebuilt);
    if (resampled && n > 0 && (size_t)n < msglen)
        n += snprintf(msg + n, msglen - n, ", %d resampled (source file missing)", resampled);
    if (failed && n > 0 && (size_t)n < msglen)
        snprintf(msg + n, msglen - n, ", %d FAILED (out of memory)", failed);
    return failed ? -1 : 0;
}

/* ---------------------------------------------------------------- mixing */

/* Linear below 0.8, then a smooth knee that never quite reaches full scale, so
 * stacked sounds get louder gently instead of hard-clipping. */
float soft_clip(float v)
{
    const float knee = 0.8f;
    float a = fabsf(v);
    if (a <= knee) return v;
    float shaped = knee + (1.0f - knee) * tanhf((a - knee) / (1.0f - knee));
    return v < 0 ? -shaped : shaped;
}


/* ---------------------------------------------------------------- velocity layers and round-robins */

static float *layer_render(const Sample *s, int lvl, int n, int rr, long *frames)
{
    float *d = NULL;
    long nf = s->frames;
    if (rr > 0) {                                /* a few cents away, alternating up and down */
        double cents = (rr % 2 ? 1 : -1) * (5.0 + 3.0 * (rr / 2));
        d = resample(s->data, s->frames, 2, pow(2.0, -cents / 1200), &nf, SRC_SINC_MEDIUM_QUALITY);
    } else {
        d = malloc((size_t)nf * 2 * sizeof(float));
        if (d) memcpy(d, s->data, (size_t)nf * 2 * sizeof(float));
    }
    if (!d) return NULL;
    double t = n > 1 ? (double)lvl / (n - 1) : 1;
    float g = rr > 0 ? (float)pow(10, -0.35 * rr / 20) : 1;
    if (t < 1) {                                 /* softer: darker, and a gentler start */
        double fc = 18000 * pow(0.22, 1 - t);
        if (fc > SR * 0.45) fc = SR * 0.45;
        double a = 1 - exp(-2 * PI * fc / SR);
        long ramp = (long)((1 - t) * 0.0025 * SR);
        for (int c = 0; c < 2; c++) {
            double y1 = 0, y2 = 0;
            for (long i = 0; i < nf; i++) {      /* two one-pole low-passes */
                y1 += a * (d[2 * i + c] - y1);
                y2 += a * (y1 - y2);
                double e = ramp > 0 && i < ramp ? (double)i / ramp : 1;
                d[2 * i + c] = (float)(y2 * e) * g;
            }
        }
    } else if (g != 1) {
        for (long i = 0; i < 2 * nf; i++) d[i] *= g;
    }
    *frames = nf;
    return d;
}

int sample_layer(Project *p, int src, int lvl, int n, int rr)
{
    if (src < 0 || src >= p->nsamples || !p->samples[src].data) return -1;
    for (int i = 0; i < p->nsamples; i++) {
        const Sample *o = &p->samples[i];
        if (o->is_layer && o->src == src && o->layer_lvl == lvl && o->layer_n == n && o->layer_rr == rr) return i;
    }
    long nf;
    float *d = layer_render(&p->samples[src], lvl, n, rr, &nf);
    if (!d) return -1;
    char name[96];
    snprintf(name, sizeof name, "%.70s v%d r%d", p->samples[src].name, (lvl + 1) % 10, (rr + 1) % 10);
    int idx = sample_add(p, name, d, nf);
    if (idx >= 0) {
        Sample *t = &p->samples[idx];
        t->is_layer = 1;
        t->hidden = 1;
        t->src = src;
        t->layer_lvl = lvl;
        t->layer_n = n;
        t->layer_rr = rr;
    }
    return idx;
}

int sample_make_layers(Project *p, int s, int nvel, int nrr)
{
    if (s < 0 || s >= p->nsamples) return -1;
    nvel = nvel < 1 ? 1 : nvel > MAX_VEL ? MAX_VEL : nvel;
    nrr = nrr < 1 ? 1 : nrr > MAX_RR ? MAX_RR : nrr;
    int table[MAX_VEL][MAX_RR];
    for (int l = 0; l < MAX_VEL; l++)
        for (int r = 0; r < MAX_RR; r++) table[l][r] = s;
    for (int l = 0; l < nvel; l++)
        for (int r = 0; r < nrr; r++) {
            if (l == nvel - 1 && r == 0) continue;   /* the hardest, first: the sound itself */
            int k = sample_layer(p, s, l, nvel, r);
            if (k < 0) return -1;
            table[l][r] = k;
        }
    Sample *o = &p->samples[s];
    o->nvel = 0;                                 /* the audio thread sees the table only once it's whole */
    o->nrr = 0;
    memcpy(o->layer, table, sizeof table);
    o->nrr = nvel * nrr > 1 ? nrr : 0;
    o->nvel = nvel * nrr > 1 ? nvel : 0;
    return 0;
}

int sample_pick(const Project *p, int s, float vel, unsigned rr)
{
    if (s < 0 || s >= p->nsamples) return s;
    const Sample *o = &p->samples[s];
    int nv = o->nvel, nr = o->nrr;
    if (nv < 1 || nr < 1 || nv * nr < 2) return s;
    int l = (int)(vel * nv);
    l = l < 0 ? 0 : l >= nv ? nv - 1 : l;
    int k = o->layer[l][rr % (unsigned)nr];
    return k >= 0 && k < p->nsamples && p->samples[k].data ? k : s;
}

int sample_for_note(const Project *p, int s, int note, int *root)
{
    if (s < 0 || s >= p->nsamples || !p->samples[s].set || p->samples[s].nset < 1) {
        if (root) *root = 0;
        return s;
    }
    const Sample *h = &p->samples[s];
    int best = 0, bestd = 1000;
    for (int i = 0; i < h->nset; i++) {
        int d = abs(h->setnote[i] - note);
        if (d < bestd) {
            bestd = d;
            best = i;
        }
    }
    if (root) *root = h->setnote[best];
    int c = h->setchild[best];
    return c >= 0 && c < p->nsamples && p->samples[c].data ? c : s;
}

/* ---------------------------------------------------------------- live voices */

#define VOICE_FADE (SR / 100)       /* 10 ms fade when a voice is stopped early */

void voices_clear(Project *p)
{
    for (int i = 0; i < MAX_VOICES; i++) p->voices[i].active = 0;
}

int voice_start(Project *p, int sample, double step, float gain, int loop, int pad, int note)
{
    if (sample < 0 || sample >= p->nsamples || p->samples[sample].frames <= 0 || step <= 0) return -1;
    int best = -1;
    for (int i = 0; i < MAX_VOICES && best < 0; i++)
        if (!p->voices[i].active) best = i;
    if (best < 0) {                              /* all busy: take the one furthest through */
        double most = -1;
        for (int i = 0; i < MAX_VOICES; i++) {
            const Voice *v = &p->voices[i];
            double done = v->pos / p->samples[v->sample].frames;
            if (done > most) {
                most = done;
                best = i;
            }
        }
    }
    int track = pad >= 0 ? p->pads[pad].track : p->inst_track;
    float pan = pad >= 0 ? p->pads[pad].pan : 0;
    if (track < 0 || track >= p->ntracks) track = 0;
    p->voices[best] = (Voice){1, sample, pad, note, track, pan, 0, step > 0 ? step : 1, gain, loop, 0};
    return best;
}

void voice_stop(Project *p, int pad, int note)
{
    for (int i = 0; i < MAX_VOICES; i++) {
        Voice *v = &p->voices[i];
        if (v->active && !v->fade && ((pad >= 0 && v->pad == pad) || (note >= 0 && v->pad < 0 && v->note == note)))
            v->fade = VOICE_FADE > 0 ? VOICE_FADE : 1;
    }
}

int voice_playing(const Project *p, int pad)
{
    for (int i = 0; i < MAX_VOICES; i++)
        if (p->voices[i].active && p->voices[i].pad == pad && !p->voices[i].fade) return 1;
    return 0;
}

/* ---------------------------------------------------------------- export */

void export_defaults(ExportOptions *o)
{
    memset(o, 0, sizeof *o);
    o->format = EXP_WAV;
    o->bits = 24;
    o->quality = 0.7;
    o->dither = 1;
}

void export_effective(const ExportOptions *o, int *rate, int *bits)
{
    const ExportFormat *f = &EXPORT_FORMATS[o->format];
    int r = o->rate ? o->rate : SR;
    if (f->fixed_rate) r = f->fixed_rate;
    if (f->max_rate && r > f->max_rate) r = r % 44100 == 0 ? 44100 : 48000;
    *rate = r;
    int b = o->bits;
    if (f->lossy) b = 0;
    else if (b > f->max_bits) b = f->max_bits;
    *bits = b;
}

/* Renders [a, b) through a fresh mixer, exactly like playback. With tail > 0, up to that many
 * extra frames are rendered for delay and reverb to ring out, trimmed where it goes silent;
 * *len gets the final length. */
/* tail < 0: exactly [a, b) (a loop). Otherwise at least `tail` more (the built-in effects'), and as long as a
 * plugin reports it keeps sounding (its tail and latency). Real plugins often report no tail at all (a reverb
 * saying 0), so with plugins it also goes on until a second of silence (under -80 dB): at most a minute. */
static float *render_range(const Project *p, long a, long b, int only_track, long tail, long *len)
{
    Mixer *m = mixer_new();
    if (!m) return NULL;
    mixer_plugins_sync(m, p, NULL);              /* its own copies of the plugins, from their saved state */
    {   /* Some plugins only apply their state, and learn their latency, once they process: a block of
         * silence while stopped, then whatever restart they asked for (latency.changed, kLatencyChanged)
         * is done before anything's rendered, so delay compensation knows every latency from frame 0. */
        float settle[2 * 256] = {0};            /* (exports run on the main thread: its callbacks run here) */
        for (int k = 0; k < 3; k++) {           /* (a plugin may ask for its main-thread callback first) */
            plug_audio_enter();                 /* the block in the audio role, the callbacks in the main one */
            mixer_run(m, (Project *)p, a, 0, settle, 256, only_track, 0);
            plug_audio_leave();
            plug_idle();
        }
        mixer_plugins_sync(m, p, NULL);
    }
    long until = b - a;                          /* render at least this far */
    if (tail >= 0) {
        long pt = mixer_plugins_tail(m);
        pt = pt >= PLUG_TAIL_INFINITE || pt > 60L * SR ? 60L * SR : pt;
        until += pt > tail ? pt : tail;
    }
    int listen = tail >= 0 && p->nplugs > 0;     /* then on until it's quiet */
    tail = listen ? 60L * SR : tail < 0 ? 0 : until - (b - a);
    long n = b - a + tail;
    float *buf = calloc((size_t)n * 2, sizeof(float));
    if (!buf) {
        mixer_free(m);
        return NULL;
    }
    plug_audio_enter();                          /* this thread renders: it takes the audio role (no one else has these copies) */
    long quiet = 0;
    for (long pos = 0; pos < n; pos += 4096) {
        int k = n - pos < 4096 ? (int)(n - pos) : 4096;
        mixer_run(m, (Project *)p, a + pos, 1, buf + 2 * pos, k, only_track, 0);
        if (!listen || pos + k <= until) continue;
        for (int i = 0; i < k; i++)               /* past every reported tail: stop after a second of silence */
            quiet = fabsf(buf[2 * (pos + i)]) > 1e-4f || fabsf(buf[2 * (pos + i) + 1]) > 1e-4f ? 0 : quiet + 1;
        if (quiet >= SR) {
            n = pos + k;
            break;
        }
    }
    for (long i = 0; i < 2 * n; i++) buf[i] *= p->master;
    if (only_track < 0 && (p->fx.comp_on || p->fx.limit_on)) {   /* the mix, through the master's dynamics */
        long look = p->fx.limit_on ? (long)(0.005 * SR) : 0;    /* the limiter's look-ahead, taken back out */
        float *all = calloc((size_t)(n + look) * 2, sizeof(float));
        if (all) {
            memcpy(all, buf, (size_t)n * 2 * sizeof(float));
            for (long pos = 0; pos < n + look; pos += 4096) {
                int k = n + look - pos < 4096 ? (int)(n + look - pos) : 4096;
                master_dynamics(m, p, all + 2 * pos, k);
            }
            memcpy(buf, all + 2 * look, (size_t)n * 2 * sizeof(float));
            free(all);
        }
    }
    mixer_free(m);                               /* (closing its plugins stops their processing: still the audio role) */
    plug_audio_leave();
    for (long i = 0; i < 2 * n; i++) buf[i] = soft_clip(buf[i]);
    long end = n;
    if (tail > 0) {                              /* trim the tail once it's inaudible */
        end = b - a;
        for (long i = n - 1; i >= b - a; i--)
            if (fabsf(buf[2 * i]) > 1e-4f || fabsf(buf[2 * i + 1]) > 1e-4f) {
                end = i + 1;
                break;
            }
    }
    *len = end;
    return buf;
}

/* One note of a track's instrument, offline, for "Keep as sounds". The track's effects and
 * sends are included, the release tail too. The caller must have captured the plugin state. */
float *render_track_note(Project *p, int track, int note, long length, long *frames)
{
    if (!p || track < 0 || track >= p->ntracks || length < 1) return NULL;
    Project *t = malloc(sizeof *t);
    if (!t) return NULL;
    memcpy(t, p, sizeof *t);
    t->clips = malloc(sizeof(Clip));
    t->notes = malloc(sizeof(Note));
    if (!t->clips || !t->notes) {
        free(t->clips);
        free(t->notes);
        free(t);
        return NULL;
    }
    int pat = 1;
    t->clips[0] = (Clip){p->nsamples > 0 ? 0 : -1, track, 0, 0, length, 0, 0, 0, pat, note, 0};
    t->notes[0] = (Note){pat, note, 0, length, 1.0f, 0, 0};
    t->nclips = t->nnotes = 1;
    t->tracks[track].mute = t->tracks[track].solo = 0;
    t->master = 1;
    t->fx.sc_source = -1;
    t->playing = 0;
    t->loop = 0;
    long tail = 6L * SR;
    float *b = render_range(t, 0, length, track, tail, frames);
    free(t->clips);
    free(t->notes);
    free(t);
    return b;
}

int sample_write_wav(const Sample *s, const char *path, char *err, size_t errlen)
{
    SF_INFO info = {.samplerate = SR, .channels = 2, .format = SF_FORMAT_WAV | SF_FORMAT_FLOAT};
    SNDFILE *f = sf_open(path, SFM_WRITE, &info);
    if (!f) {
        snprintf(err, errlen, "can't write %s: %s", path, sf_strerror(NULL));
        return -1;
    }
    sf_count_t w = sf_writef_float(f, s->data, s->frames);
    sf_close(f);
    if (w != s->frames) {
        snprintf(err, errlen, "couldn't write all of %s", path);
        return -1;
    }
    return 0;
}

/* Writes a complete WAV under a temporary name and renames it only after every frame and the
 * close succeeded. A partial take never replaces the previous file. */
static int write_wav_atomic(const char *path, const float *buf, long frames, int format, char *err, size_t errlen)
{
    char tmp[1200];
    snprintf(tmp, sizeof tmp, "%s.part", path);
    SF_INFO info = {.samplerate = SR, .channels = 2, .format = SF_FORMAT_WAV | format};
    SNDFILE *f = sf_open(tmp, SFM_WRITE, &info);
    if (!f) {
        snprintf(err, errlen, "can't write %s: %s", path, sf_strerror(NULL));
        return -1;
    }
    sf_count_t w = sf_writef_float(f, buf, frames);
    int close_bad = sf_close(f) != 0;
    if (w != frames || close_bad) {
        snprintf(err, errlen, "couldn't write all of %s (disk full?)", path);
        remove(tmp);
        return -1;
    }
    if (replace_file(tmp, path) != 0) {
        snprintf(err, errlen, "can't finish %s: %s", path, strerror(errno));
        remove(tmp);
        return -1;
    }
    return 0;
}

int sample_record(Project *p, const float *buf, long frames, const char *path, const char *name, char *err, size_t errlen)
{
    if (write_wav_atomic(path, buf, frames, SF_FORMAT_PCM_24, err, errlen) != 0) return -1;
    int idx = sample_import(p, path, err, errlen);
    if (idx < 0) remove(path);
    else snprintf(p->samples[idx].name, sizeof p->samples[idx].name, "%s", name);
    return idx;
}

int sample_bounce(Project *p, const int *clips, int n, const char *path, const char *name, char *err, size_t errlen)
{
    if (n <= 0) {
        snprintf(err, errlen, "no clips");
        return -1;
    }
    Project *t = malloc(sizeof *t);              /* a copy with only these clips (sounds shared, read only) */
    if (!t) {
        snprintf(err, errlen, "out of memory");
        return -1;
    }
    memcpy(t, p, sizeof *t);
    t->clips = malloc((size_t)n * sizeof(Clip));  /* its own clips: the rest is the song's, shared */
    if (!t->clips) {
        free(t);
        snprintf(err, errlen, "out of memory");
        return -1;
    }
    long a = LONG_MAX, b = 0;
    t->nclips = 0;
    for (int i = 0; i < n; i++) {
        if (clips[i] < 0 || clips[i] >= p->nclips) continue;
        const Clip *c = &p->clips[clips[i]];
        t->clips[t->nclips++] = *c;
        if (c->start < a) a = c->start;
        if (c->start + c->length > b) b = c->start + c->length;
    }
    for (int k = 0; k < t->ntracks; k++) {       /* heard even if muted, and whatever is soloed */
        t->tracks[k].mute = 0;
        t->tracks[k].solo = 0;
    }
    t->fx.sc_source = -1;                        /* nothing else is playing to duck it */
    t->playing = 0;
    long len = 0;
    float *buf = t->nclips && b > a ? render_range(t, a, b, -1, project_has_tails(t) ? 6L * SR : 0, &len) : NULL;
    free(t->clips);
    free(t);
    if (!buf) {
        snprintf(err, errlen, "nothing to render");
        return -1;
    }
    int wr = write_wav_atomic(path, buf, len, SF_FORMAT_FLOAT, err, errlen);
    free(buf);
    if (wr != 0) return -1;
    int idx = sample_import(p, path, err, errlen);
    if (idx < 0) remove(path);
    if (idx >= 0) snprintf(p->samples[idx].name, sizeof p->samples[idx].name, "%s", name);
    return idx;
}

static float tpdf(void)                           /* triangular noise, +-1 LSB at 16-bit */
{
    return (noise() + noise()) * 0.5f / 32768.0f;
}

/* Converts a rendered stereo buffer (project rate) according to the options and writes it. */
static int write_audio(const char *path, const ExportOptions *o, const float *buf, long n, int apply_norm,
                       char *err, size_t errlen)
{
    const ExportFormat *f = &EXPORT_FORMATS[o->format];
    int rate, bits;
    export_effective(o, &rate, &bits);

    long frames = n;
    float *data;
    if (rate != SR) {
        data = resample(buf, n, 2, (double)rate / SR, &frames, SRC_SINC_BEST_QUALITY);
    } else {
        data = malloc((size_t)n * 2 * sizeof(float));
        if (data) memcpy(data, buf, (size_t)n * 2 * sizeof(float));
    }
    if (!data) {
        snprintf(err, errlen, "out of memory");
        return -1;
    }
    int ch = 2;
    if (o->mono) {
        for (long i = 0; i < frames; i++) data[i] = 0.5f * (data[2 * i] + data[2 * i + 1]);
        ch = 1;
    }
    long count = frames * ch;
    if (apply_norm && o->normalize) {
        float peak = 0;
        for (long i = 0; i < count; i++) peak = fabsf(data[i]) > peak ? fabsf(data[i]) : peak;
        if (peak > 0) {
            float g = (float)pow(10.0, (o->normalize == 1 ? -1.0 : -0.1) / 20.0) / peak;
            for (long i = 0; i < count; i++) data[i] *= g;
        }
    }
    if (bits == 16 && o->dither)
        for (long i = 0; i < count; i++) data[i] += tpdf();

    SF_INFO info;
    memset(&info, 0, sizeof info);
    info.samplerate = rate;
    info.channels = ch;
    info.format = f->sf_format;
    if (!f->lossy)
        info.format |= bits == 16 ? SF_FORMAT_PCM_16 : bits == 24 ? SF_FORMAT_PCM_24 : SF_FORMAT_FLOAT;
    SNDFILE *sf = sf_open(path, SFM_WRITE, &info);
    if (!sf) {
        snprintf(err, errlen, "%s", sf_strerror(NULL));
        free(data);
        return -1;
    }
    sf_command(sf, SFC_SET_CLIPPING, NULL, SF_TRUE);
    if (f->lossy) {
        if (o->format == EXP_MP3) {
            int mode = SF_BITRATE_MODE_VARIABLE;
            sf_command(sf, SFC_SET_BITRATE_MODE, &mode, sizeof mode);
        }
        double q = o->quality;
        sf_command(sf, SFC_SET_VBR_ENCODING_QUALITY, &q, sizeof q);
    }
    int rc = 0;
    for (long pos = 0; pos < frames; pos += 8192) {
        long k = frames - pos < 8192 ? frames - pos : 8192;
        if (sf_writef_float(sf, data + pos * ch, k) != k) {
            snprintf(err, errlen, "write failed: %s", sf_strerror(sf));
            rc = -1;
            break;
        }
    }
    if (sf_close(sf) != 0 && rc == 0) {
        snprintf(err, errlen, "could not finish the file");
        rc = -1;
    }
    free(data);
    if (rc != 0) remove(path);
    return rc;
}

int project_export(const Project *p, const ExportOptions *o, const char *base, char *msg, size_t msglen)
{
    recovery_pause("exporting");
    plug_child_crash_clear();
    long a = 0, b = project_end(p);
    if (o->loop_only) {
        if (p->loop_end <= p->loop_start) {
            snprintf(msg, msglen, "no loop region set");
            recovery_resume();
            return -1;
        }
        a = p->loop_start;
        b = p->loop_end;
    }
    if (b <= a) {
        snprintf(msg, msglen, "nothing to export: the timeline is empty");
        recovery_resume();
        return -1;
    }
    const ExportFormat *f = &EXPORT_FORMATS[o->format];
    char path[1200], first[1200] = "", err[256];
    int files = 0;
    double measured = NAN;

    for (int t = o->stems ? 0 : -1; t < (o->stems ? p->ntracks : 0); t++) {
        if (t >= 0) {                            /* skip tracks with nothing in the range */
            int used = 0;
            for (int c = 0; c < p->nclips && !used; c++)
                used = p->clips[c].track == t && p->clips[c].start < b &&
                       p->clips[c].start + p->clips[c].length > a;
            if (!used) continue;
            snprintf(path, sizeof path, "%s-track%d.%s", base, t + 1, f->ext);
        } else {
            snprintf(path, sizeof path, "%s.%s", base, f->ext);
        }
        long len;
        long tail = o->loop_only ? -1 : project_has_tails(p) ? 6L * SR : 0;
        float *buf = render_range(p, a, b, t, tail, &len);
        if (!buf) {
            snprintf(msg, msglen, "out of memory");
            recovery_resume();
            return -1;
        }
        if (t < 0 && o->loudness) {              /* to a loudness, peaks under -1 dB */
            double before = loudness_match(buf, len, o->loudness == 1 ? -14 : -9, -1);
            measured = before;
        }
        int rc = write_audio(path, o, buf, len, t < 0 && !o->loudness, err, sizeof err);
        free(buf);
        if (rc != 0) {
            snprintf(msg, msglen, "%s: %s", path, err);
            recovery_resume();
            return -1;
        }
        if (!files++) snprintf(first, sizeof first, "%s", path);
    }
    if (!files) {
        snprintf(msg, msglen, "nothing to export in that range");
        recovery_resume();
        return -1;
    }
    int rate, bits;
    export_effective(o, &rate, &bits);
    char depth[24];
    if (f->lossy) snprintf(depth, sizeof depth, "q%.0f%%", o->quality * 100);
    else snprintf(depth, sizeof depth, bits == 32 ? "32-bit float" : "%d-bit", bits);
    if (files == 1 && o->loudness && isfinite(measured))
        snprintf(msg, msglen, "Exported %s (%s, %g kHz, %s, %s), brought from %.1f to %d LUFS", first, f->name,
                 rate / 1000.0, depth, o->mono ? "mono" : "stereo", measured, o->loudness == 1 ? -14 : -9);
    else if (files == 1)
        snprintf(msg, msglen, "Exported %s (%s, %g kHz, %s, %s)", first, f->name, rate / 1000.0, depth,
                 o->mono ? "mono" : "stereo");
    else
        snprintf(msg, msglen, "Exported %d stems like %s (%s, %g kHz, %s)", files, first, f->name,
                 rate / 1000.0, depth);
    char cid[128];
    long cf = 0;
    if (plug_child_crash_take(cid, sizeof cid, &cf)) {
        const char *name = cid;
        for (int i = 0; i < p->nplugs; i++)
            if (!strcmp(p->plugs[i].id, cid)) { name = p->plugs[i].name; break; }
        long sec = cf / (SR > 0 ? SR : 48000);
        size_t at = strlen(msg);
        snprintf(msg + at, msglen > at ? msglen - at : 0,
                 ". WARNING: %s crashed during export; its track is silent from %ld:%02ld", name, sec / 60, sec % 60);
    }
    recovery_resume();
    return 0;
}
