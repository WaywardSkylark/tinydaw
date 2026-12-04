/* SPDX-License-Identifier: MIT
 * tdaw-random-c: the random-song generator from tools/tdaw-random, in C.
 *
 * Generation is self-contained: it writes the tinydaw project format directly.
 * Rendering and playback use tinydaw's engine (tinydaw FILE --export OUT.wav);
 * this program does not render audio itself.
 */

#define _XOPEN_SOURCE 700
#define _DEFAULT_SOURCE

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <math.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define VERSION "1.0"
#define RATE 48000
#define A4 440.0
#define MAX_BARS 256
#define MAX_PLAN 64
#define MAX_VOICES 4
#define PATH_BUF 4096

#ifndef PATH_MAX
#define PATH_MAX PATH_BUF
#endif

enum { W_SINE = 0, W_SQUARE, W_SAW, W_TRI, W_NOISE, W_KICK, W_SNARE, W_HAT };
enum { K_GEN, K_CHORD, K_BEAT };

typedef struct {
    const char *name;
    int steps[7];
    int nsteps;
    int index;
} Scale;

/* tinydaw's scales, in its own index order (src/theory.c). */
static const Scale SCALES[] = {
    {"major", {0, 2, 4, 5, 7, 9, 11}, 7, 0},
    {"minor", {0, 2, 3, 5, 7, 8, 10}, 7, 1},
    {"harmonic minor", {0, 2, 3, 5, 7, 8, 11}, 7, 2},
    {"melodic minor", {0, 2, 3, 5, 7, 9, 11}, 7, 3},
    {"dorian", {0, 2, 3, 5, 7, 9, 10}, 7, 4},
    {"phrygian", {0, 1, 3, 5, 7, 8, 10}, 7, 5},
    {"lydian", {0, 2, 4, 6, 7, 9, 11}, 7, 6},
    {"mixolydian", {0, 2, 4, 5, 7, 9, 10}, 7, 7},
    {"locrian", {0, 1, 3, 5, 6, 8, 10}, 7, 8},
    {"pentatonic major", {0, 2, 4, 7, 9}, 5, 9},
    {"pentatonic minor", {0, 3, 5, 7, 10}, 5, 10},
    {"blues", {0, 3, 5, 6, 7, 10}, 6, 11},
};
#define NSCALES ((int)(sizeof SCALES / sizeof SCALES[0]))

static const char *const CHORD_NAMES[] = {
    "", "m", "dim", "aug", "sus2", "sus4", "maj7", "7", "m7", "m7b5", "dim7",
    "m(maj7)", "+maj7", "6", "m6", "add9", "9", "maj9", "m9",
};

typedef struct {
    int n;
    int iv[4];
    int index;
} ChordShape;

static const ChordShape CHORD_INDEX[] = {
    {2, {4, 7}, 0}, {2, {3, 7}, 1}, {2, {3, 6}, 2}, {2, {4, 8}, 3},
    {2, {2, 7}, 4}, {2, {5, 7}, 5}, {3, {4, 7, 11}, 6}, {3, {4, 7, 10}, 7},
    {3, {3, 7, 10}, 8}, {3, {3, 6, 10}, 9}, {3, {3, 6, 9}, 10},
    {3, {3, 8, 11}, 11}, {3, {4, 8, 11}, 12}, {3, {4, 7, 9}, 13},
    {3, {3, 7, 9}, 14}, {3, {2, 4, 7}, 15}, {4, {4, 7, 10, 14}, 16},
    {4, {4, 7, 11, 14}, 17}, {4, {3, 7, 10, 14}, 18},
};

typedef struct {
    const char *name;
    int bpm_lo, bpm_hi;
    const char *scales[4];
    int nscales;
    const char *drums, *bass, *chords;
    double arp, lead, pad, seventh;
    double swing_lo, swing_hi;
    int swing8;
    int nprogs;
    int progs[4][4];
    int prog_len[4];
    int bass_wave, lead_wave, arp_wave, pad_wave;
    double stab_gain, reverb, delay, drive, filter_cut;
} Genre;

/* The eleven styles, alphabetical so "random style" and "genres" agree. */
static const Genre GENRES[] = {
    {"ambient", 60, 76, {"major", "dorian", "lydian", "minor"}, 4, "ambient", "long", "sustain",
     0.4, 0.18, 0.95, 0.7, 0.0, 0.0, 0, 4,
     {{0, 3}, {0, 5}, {0, 4, 5, 3}, {0, 3, 5}}, {2, 2, 4, 3},
     W_SINE, W_SINE, W_TRI, W_SAW, -6.0, 0.70, 0.12, 0.00, 2200},
    {"chiptune", 140, 168, {"major", "minor"}, 2, "chiptune", "octave", "stabs",
     0.9, 0.65, 0.3, 0.15, 0.0, 0.02, 0, 4,
     {{0, 4, 5, 3}, {0, 5, 2, 6}, {0, 3, 4, 4}, {0, 4, 5, 5}}, {4, 4, 4, 4},
     W_SQUARE, W_SQUARE, W_SQUARE, W_TRI, -5.0, 0.18, 0.18, 0.00, 9000},
    {"disco", 112, 124, {"major", "minor", "dorian"}, 3, "disco", "octave", "stabs",
     0.8, 0.4, 0.45, 0.6, 0.0, 0.04, 0, 3,
     {{0, 4, 5, 3}, {0, 5, 3, 4}, {0, 4, 1, 5}}, {4, 4, 4, 4},
     W_SAW, W_SAW, W_SAW, W_SAW, -3.0, 0.28, 0.15, 0.05, 5200},
    {"dnb", 170, 176, {"minor", "dorian"}, 2, "dnb", "sub", "pad",
     0.5, 0.4, 0.65, 0.5, 0.0, 0.03, 0, 3,
     {{0, 5, 2, 6}, {0, 3, 5, 2}, {0, 5, 3, 6}}, {4, 4, 4, 4},
     W_SINE, W_SQUARE, W_SAW, W_SAW, -4.0, 0.40, 0.20, 0.10, 3600},
    {"hiphop", 84, 98, {"minor", "dorian"}, 2, "hiphop", "funk", "pad",
     0.25, 0.35, 0.7, 0.7, 0.08, 0.16, 1, 4,
     {{0, 5, 2, 6}, {0, 3, 5, 4}, {1, 4, 0, 5}, {0, 5, 3, 2}}, {4, 4, 4, 4},
     W_SINE, W_TRI, W_SINE, W_TRI, -4.0, 0.30, 0.08, 0.05, 3000},
    {"house", 118, 127, {"minor", "dorian"}, 2, "house", "pulse", "stabs",
     0.85, 0.45, 0.4, 0.45, 0.0, 0.05, 0, 4,
     {{0, 5, 2, 6}, {0, 3, 5, 2}, {0, 5, 3, 4}, {0, 5, 2, 4}}, {4, 4, 4, 4},
     W_SAW, W_SQUARE, W_SQUARE, W_SAW, -3.0, 0.30, 0.16, 0.00, 5200},
    {"lofi", 70, 86, {"major", "minor", "dorian"}, 3, "lofi", "long", "pad",
     0.3, 0.35, 0.8, 0.8, 0.10, 0.18, 1, 4,
     {{0, 5, 3, 4}, {0, 3, 5, 4}, {1, 4, 0, 5}, {0, 4, 5, 3}}, {4, 4, 4, 4},
     W_TRI, W_TRI, W_SINE, W_TRI, -4.0, 0.42, 0.10, 0.04, 2600},
    {"rock", 100, 132, {"major", "minor", "mixolydian"}, 3, "rock", "pulse", "pad",
     0.2, 0.6, 0.55, 0.2, 0.0, 0.02, 0, 3,
     {{0, 4, 5, 3}, {0, 3, 4, 4}, {0, 5, 3, 4}}, {4, 4, 4, 4},
     W_SAW, W_SAW, W_SQUARE, W_SAW, -3.0, 0.25, 0.10, 0.15, 6000},
    {"synthwave", 96, 114, {"minor", "major", "dorian"}, 3, "synthwave", "octave", "pad",
     0.85, 0.55, 0.75, 0.45, 0.0, 0.03, 0, 4,
     {{0, 5, 2, 6}, {0, 4, 5, 3}, {0, 5, 3, 4}, {0, 3, 5, 4}}, {4, 4, 4, 4},
     W_SAW, W_SAW, W_SQUARE, W_SAW, -3.0, 0.50, 0.20, 0.06, 4800},
    {"techno", 126, 140, {"minor", "phrygian", "dorian"}, 3, "techno", "pulse", "stabs",
     0.9, 0.22, 0.55, 0.25, 0.0, 0.03, 0, 4,
     {{0, 5, 2, 6}, {0, 5, 0, 6}, {0, 3, 0, 5}, {0, 5, 6, 4}}, {4, 4, 4, 4},
     W_SAW, W_SQUARE, W_SAW, W_SAW, -4.0, 0.35, 0.22, 0.08, 4200},
    {"trap", 132, 148, {"minor", "harmonic minor"}, 2, "trap", "sub", "pad",
     0.35, 0.5, 0.7, 0.7, 0.0, 0.04, 0, 4,
     {{0, 5, 2, 6}, {0, 3, 5, 4}, {0, 5, 3, 4}, {0, 5, 2, 3}}, {4, 4, 4, 4},
     W_SINE, W_SQUARE, W_TRI, W_SAW, -3.0, 0.28, 0.14, 0.05, 3800},
};
#define NGENRES ((int)(sizeof GENRES / sizeof GENRES[0]))

static const char *const TITLE_A[] = {
    "Neon", "Velvet", "Glass", "Static", "Midnight", "Paper", "Golden", "Hollow",
    "Electric", "Silver", "Slow", "After", "Distant", "Warm", "Faded", "Chrome",
    "Quiet", "Burning", "Lunar", "Salt", "Soft", "Wire", "Violet", "Blue",
};
static const char *const TITLE_B[] = {
    "Rain", "Bloom", "Signals", "Hours", "Streets", "Machines", "Gardens", "Tides",
    "Rooms", "Lights", "Wires", "Clouds", "Engines", "Windows", "Rivers", "Echoes",
    "Mornings", "Orbits", "Dust", "Radios", "Corners", "Sparks", "Lines", "Dreams",
};
#define NTITLE_A ((int)(sizeof TITLE_A / sizeof TITLE_A[0]))
#define NTITLE_B ((int)(sizeof TITLE_B / sizeof TITLE_B[0]))

/* ------------------------------------------------------------------ memory */

static void out_of_memory(void)
{
    fputs("tdaw-random: out of memory\n", stderr);
    exit(1);
}

static void internal_error(const char *what)
{
    fprintf(stderr, "tdaw-random: internal error: %s\n", what);
    exit(1);
}

static void copy_name(char *dst, size_t n, const char *src)
{
    int got = snprintf(dst, n, "%s", src);
    if (got < 0 || (size_t)got >= n) internal_error("name does not fit");
}

static void *xmalloc(size_t n)
{
    void *p = malloc(n ? n : 1);
    if (!p) out_of_memory();
    return p;
}

static void *xrealloc(void *p, size_t n)
{
    void *q = realloc(p, n ? n : 1);
    if (!q) out_of_memory();
    return q;
}

static char *xstrdup(const char *s)
{
    size_t n = strlen(s) + 1;
    char *p = xmalloc(n);
    memcpy(p, s, n);
    return p;
}

static void *grow(void *p, int *cap, int need, size_t size)
{
    int n;
    if (need <= *cap) return p;
    n = *cap ? *cap : 8;
    while (n < need) {
        if (n > INT_MAX / 2) out_of_memory();
        n *= 2;
    }
    if ((size_t)n > SIZE_MAX / size) out_of_memory();
    *cap = n;
    return xrealloc(p, (size_t)n * size);
}

/* ------------------------------------------------------------------- random */

/* PCG32 (XSH-RR): a 64-bit LCG with a 32-bit permuted output.  It is small,
 * has a fixed stream for a given seed, and does not depend on the C library. */
typedef struct {
    uint64_t state, inc;
} Rng;

static uint32_t rng_next(Rng *r)
{
    uint64_t old = r->state;
    uint32_t x, rot;
    r->state = old * 6364136223846793005ULL + r->inc;
    x = (uint32_t)(((old >> 18) ^ old) >> 27);
    rot = (uint32_t)(old >> 59);
    return (x >> rot) | (x << ((-rot) & 31));
}

static void rng_seed(Rng *r, uint64_t seed, uint64_t stream)
{
    r->state = 0;
    r->inc = (stream << 1) | 1;
    (void)rng_next(r);
    r->state += seed;
    (void)rng_next(r);
}

static uint32_t rng_below(Rng *r, uint32_t n)
{
    uint32_t threshold, x;
    if (n == 0) internal_error("random range of zero");
    threshold = (uint32_t)(-n) % n;
    do {
        x = rng_next(r);
    } while (x < threshold);
    return x % n;
}

static int rng_range(Rng *r, int lo, int hi)
{
    if (hi < lo) internal_error("random range backwards");
    return lo + (int)rng_below(r, (uint32_t)(hi - lo + 1));
}

static double rng_double(Rng *r)
{
    return (double)(rng_next(r) >> 8) * (1.0 / 16777216.0);
}

static int rng_pick_int(Rng *r, const int *v, int n)
{
    return v[rng_below(r, (uint32_t)n)];
}

static double rng_pick_double(Rng *r, const double *v, int n)
{
    return v[rng_below(r, (uint32_t)n)];
}

static void rng_sample(Rng *r, const int *from, int n, int k, int *out)
{
    int tmp[8];
    int i;
    if (n > (int)(sizeof tmp / sizeof tmp[0]) || k > n) internal_error("sample range");
    for (i = 0; i < n; i++) tmp[i] = from[i];
    for (i = 0; i < k; i++) {
        int j = i + (int)rng_below(r, (uint32_t)(n - i));
        int t = tmp[i];
        tmp[i] = tmp[j];
        tmp[j] = t;
        out[i] = tmp[i];
    }
}

/* ---------------------------------------------------------------- numbers */

/* Python's int(round(x)): ties go to the even neighbour. */
static long round_even(double x)
{
    double f = floor(x);
    double d = x - f;
    long fi = (long)f;
    if (d < 0.5) return fi;
    if (d > 0.5) return fi + 1;
    return (fi % 2 == 0) ? fi : fi + 1;
}

static void fmt_num(char *out, size_t n, double v, int prec)
{
    int got;
    if (prec == 9 && v == 0.0) v = 0.0;
    got = prec == 9 ? snprintf(out, n, "%.9g", v) : snprintf(out, n, "%.17g", v);
    if (got < 0 || (size_t)got >= n) internal_error("number does not fit");
}

static double clampd(double v, double lo, double hi)
{
    return v < lo ? lo : v > hi ? hi : v;
}

static int mod12(int n)
{
    n %= 12;
    return n < 0 ? n + 12 : n;
}

/* -------------------------------------------------------------- text buffer */

typedef struct {
    char *s;
    size_t len, cap;
} Buf;

static void buf_reserve(Buf *b, size_t need)
{
    size_t cap;
    if (need <= b->cap) return;
    cap = b->cap ? b->cap : 4096;
    while (cap < need) {
        if (cap > SIZE_MAX / 2) out_of_memory();
        cap *= 2;
    }
    b->s = xrealloc(b->s, cap);
    b->cap = cap;
}

static void buf_add(Buf *b, const char *s)
{
    size_t n = strlen(s);
    buf_reserve(b, b->len + n + 1);
    memcpy(b->s + b->len, s, n);
    b->len += n;
}

static void buf_addc(Buf *b, char c)
{
    buf_reserve(b, b->len + 2);
    b->s[b->len++] = c;
}

static void buf_addf(Buf *b, const char *fmt, ...)
{
    va_list ap, ap2;
    int n;
    va_start(ap, fmt);
    va_copy(ap2, ap);
    n = vsnprintf(NULL, 0, fmt, ap);
    va_end(ap);
    if (n < 0) internal_error("format");
    buf_reserve(b, b->len + (size_t)n + 1);
    if (vsnprintf(b->s + b->len, b->cap - b->len, fmt, ap2) != n) internal_error("format");
    va_end(ap2);
    b->len += (size_t)n;
}

/* ---------------------------------------------------------------- the song */

typedef struct {
    int kind;
    char *name;
    long frames;
    int wave, note;
    double beats, volume, attack, release;
    int notes[6], nnotes;
    char rows[6][17];
    int steps, swing8, mask;
    double swing, kick_hz, kick_decay, snare_hz, hat_decay, open_decay, beat_volume;
} Sample;

typedef struct {
    int sample, track;
    long start, off, length;
    double gain_db;
    long fade_in, fade_out;
    int pattern, root;
    int seq;
} Clip;

typedef struct {
    int pattern, note;
    long start, length;
    double vel;
    int seq;
} Note;

typedef struct {
    char *name;
    double volume, pan;
    int filt;
    double cutoff, reso, drive, delay, reverb, eq[3], width;
} Track;

typedef struct {
    int bar, bars;
    char *name;
} Section;

typedef struct {
    double at, len;
    int root, type, bass;
} Harmony;

typedef struct {
    char *title, *genre;
    double bpm;
    int key_root, key_scale, rate;
    double a4;
    Sample *samples;
    int nsamples, samples_cap;
    Clip *clips;
    int nclips, clips_cap;
    Note *notes;
    int nnotes, notes_cap;
    Track *tracks;
    int ntracks, tracks_cap;
    Section *sections;
    int nsections, sections_cap;
    Harmony *harmony;
    int nharmony, harmony_cap;
    int patterns;
} Song;

static long song_frames(const Song *s, double beats)
{
    long n = (long)(beats * 60.0 / s->bpm * s->rate);
    return n < 16 ? 16 : n;
}

static long song_bframe(const Song *s, double beats)
{
    return round_even(beats * 60.0 / s->bpm * s->rate);
}

static void song_init(Song *s, const char *title, double bpm, const char *genre,
                      int key_root, int key_scale)
{
    memset(s, 0, sizeof *s);
    s->title = xstrdup(title);
    s->genre = xstrdup(genre);
    s->bpm = bpm;
    s->key_root = key_root;
    s->key_scale = key_scale;
    s->a4 = A4;
    s->rate = RATE;
}

static int add_gen(Song *s, const char *name, int wave, int note, double beats,
                   double volume, double attack, double release)
{
    Sample smp;
    memset(&smp, 0, sizeof smp);
    smp.kind = K_GEN;
    smp.name = xstrdup(name);
    smp.frames = song_frames(s, beats);
    smp.wave = wave;
    smp.note = note;
    smp.beats = beats;
    smp.volume = volume;
    smp.attack = attack;
    smp.release = release;
    s->samples = grow(s->samples, &s->samples_cap, s->nsamples + 1, sizeof *s->samples);
    s->samples[s->nsamples] = smp;
    return s->nsamples++;
}

static int add_chord(Song *s, const char *name, const int *notes, int nnotes, int wave,
                     double beats, double volume, double attack, double release)
{
    Sample smp;
    int i;
    if (nnotes < 1 || nnotes > 6) internal_error("chord size");
    memset(&smp, 0, sizeof smp);
    smp.kind = K_CHORD;
    smp.name = xstrdup(name);
    smp.frames = song_frames(s, beats);
    smp.wave = wave;
    smp.beats = beats;
    smp.volume = volume;
    smp.attack = attack;
    smp.release = release;
    smp.nnotes = nnotes;
    for (i = 0; i < nnotes; i++) smp.notes[i] = notes[i];
    smp.note = notes[0];
    s->samples = grow(s->samples, &s->samples_cap, s->nsamples + 1, sizeof *s->samples);
    s->samples[s->nsamples] = smp;
    return s->nsamples++;
}

typedef struct {
    double kick_decay, snare_hz, hat_decay, open_decay, volume;
} Feel;

static int add_beat(Song *s, const char *name, char rows[6][17], double swing, int swing8,
                    const Feel *feel)
{
    Sample smp;
    int lane, step;
    memset(&smp, 0, sizeof smp);
    smp.kind = K_BEAT;
    smp.name = xstrdup(name);
    smp.steps = 16;
    smp.frames = round_even(16 * (60.0 / s->bpm / 4) * s->rate);
    smp.swing = swing;
    smp.swing8 = swing8;
    smp.kick_decay = feel->kick_decay;
    smp.snare_hz = feel->snare_hz;
    smp.hat_decay = feel->hat_decay;
    smp.open_decay = feel->open_decay;
    smp.beat_volume = feel->volume;
    smp.kick_hz = s->a4 * pow(2.0, (s->key_root - 9) / 12.0);
    while (smp.kick_hz >= 80.0) smp.kick_hz /= 2.0;
    while (smp.kick_hz < 40.0) smp.kick_hz *= 2.0;
    for (lane = 0; lane < 6; lane++) {
        for (step = 0; step < 16; step++) {
            smp.rows[lane][step] = rows[lane][step];
            if (rows[lane][step] != '.') smp.mask |= 1 << lane;
        }
        smp.rows[lane][16] = 0;
    }
    s->samples = grow(s->samples, &s->samples_cap, s->nsamples + 1, sizeof *s->samples);
    s->samples[s->nsamples] = smp;
    return s->nsamples++;
}

static int add_track(Song *s, const char *name, double volume, double pan, int filt,
                     double cutoff, double reso, double drive, double delay, double reverb,
                     const double eq[3], double width)
{
    Track tr;
    memset(&tr, 0, sizeof tr);
    tr.name = xstrdup(name);
    tr.volume = volume;
    tr.pan = pan;
    tr.filt = filt;
    tr.cutoff = cutoff;
    tr.reso = reso;
    tr.drive = drive;
    tr.delay = delay;
    tr.reverb = reverb;
    if (eq) memcpy(tr.eq, eq, sizeof tr.eq);
    tr.width = width;
    s->tracks = grow(s->tracks, &s->tracks_cap, s->ntracks + 1, sizeof *s->tracks);
    s->tracks[s->ntracks] = tr;
    return s->ntracks++;
}

static void add_clip(Song *s, int sample, int track, double at, int has_beats, double beats,
                     double gain_db, double fade_in, double fade_out)
{
    Clip c;
    long start, length, fi, fo;
    if (sample < 0 || sample >= s->nsamples) internal_error("clip sound");
    if (track < 0 || track >= s->ntracks) internal_error("clip track");
    memset(&c, 0, sizeof c);
    start = song_bframe(s, at);
    length = s->samples[sample].frames;
    if (has_beats) {
        long end = song_bframe(s, at + beats) - start;
        if (end < length) length = end;
    }
    fi = fade_in != 0.0 ? song_bframe(s, fade_in) : 0;
    fo = fade_out != 0.0 ? song_bframe(s, fade_out) : 0;
    if (fi + fo > length) fi = fo = length / 2;
    if (length < 1) length = 1;
    c.sample = sample;
    c.track = track;
    c.start = start;
    c.off = 0;
    c.length = length;
    c.gain_db = gain_db;
    c.fade_in = fi;
    c.fade_out = fo;
    c.seq = s->nclips;
    s->clips = grow(s->clips, &s->clips_cap, s->nclips + 1, sizeof *s->clips);
    s->clips[s->nclips++] = c;
}

typedef struct {
    int note;
    double start, len, vel;
} NoteIn;

static int add_note_clip(Song *s, int sample, int track, double at, double beats,
                         const NoteIn *in, int nnotes, int root)
{
    Clip c;
    int pat = ++s->patterns;
    long start, length;
    int i;
    if (sample < 0 || sample >= s->nsamples) internal_error("note clip sound");
    if (track < 0 || track >= s->ntracks) internal_error("note clip track");
    start = song_bframe(s, at);
    length = song_bframe(s, at + beats) - start;
    if (length < 1) length = 1;
    for (i = 0; i < nnotes; i++) {
        Note n;
        long a = song_bframe(s, in[i].start);
        long len = song_bframe(s, in[i].start + in[i].len) - a;
        if (len < 48) len = 48;
        n.pattern = pat;
        n.note = in[i].note;
        n.start = a;
        n.length = len;
        n.vel = in[i].vel;
        n.seq = s->nnotes;
        s->notes = grow(s->notes, &s->notes_cap, s->nnotes + 1, sizeof *s->notes);
        s->notes[s->nnotes++] = n;
    }
    memset(&c, 0, sizeof c);
    c.sample = sample;
    c.track = track;
    c.start = start;
    c.length = length;
    c.pattern = pat;
    c.root = root;
    c.seq = s->nclips;
    s->clips = grow(s->clips, &s->clips_cap, s->nclips + 1, sizeof *s->clips);
    s->clips[s->nclips++] = c;
    return pat;
}

static void add_section(Song *s, int bar, int bars, const char *name)
{
    Section sec;
    sec.bar = bar;
    sec.bars = bars;
    sec.name = xstrdup(name);
    s->sections = grow(s->sections, &s->sections_cap, s->nsections + 1, sizeof *s->sections);
    s->sections[s->nsections++] = sec;
}

static void add_harmony(Song *s, double at, double len, int root, int type, int bass)
{
    Harmony h;
    h.at = at;
    h.len = len;
    h.root = root;
    h.type = type;
    h.bass = bass;
    s->harmony = grow(s->harmony, &s->harmony_cap, s->nharmony + 1, sizeof *s->harmony);
    s->harmony[s->nharmony++] = h;
}

static void song_free(Song *s)
{
    int i;
    for (i = 0; i < s->nsamples; i++) free(s->samples[i].name);
    for (i = 0; i < s->ntracks; i++) free(s->tracks[i].name);
    for (i = 0; i < s->nsections; i++) free(s->sections[i].name);
    free(s->samples);
    free(s->clips);
    free(s->notes);
    free(s->tracks);
    free(s->sections);
    free(s->harmony);
    free(s->title);
    free(s->genre);
    memset(s, 0, sizeof *s);
}

/* ------------------------------------------------------------- music theory */

static int fold_pc(int pc, int lo, int hi)
{
    int n = lo + mod12(pc - lo);
    while (n > hi) n -= 12;
    return n;
}

static const Scale *find_scale(const char *name)
{
    int i;
    for (i = 0; i < NSCALES; i++)
        if (!strcmp(SCALES[i].name, name)) return &SCALES[i];
    return NULL;
}

static const Genre *find_genre(const char *name)
{
    int i;
    for (i = 0; i < NGENRES; i++)
        if (!strcmp(GENRES[i].name, name)) return &GENRES[i];
    return NULL;
}

typedef struct {
    int root, type;
    int iv[MAX_VOICES];
    int niv;
} Diatonic;

static void diatonic_chord(const Scale *scale, int degree, int seventh, Diatonic *d)
{
    int idx[4], vals[4], rel[4];
    int i, j, m = scale->nsteps;
    int deg = degree % m;
    int n = seventh ? 4 : 3;
    idx[0] = deg;
    idx[1] = deg + 2;
    idx[2] = deg + 4;
    if (seventh) idx[3] = deg + 6;
    for (i = 0; i < n; i++)
        vals[i] = scale->steps[idx[i] % m] + 12 * (idx[i] / m);
    d->root = vals[0];
    d->niv = n - 1;
    for (i = 1; i < n; i++) rel[i - 1] = vals[i] - vals[0];
    for (i = 0; i < n - 1; i++)
        for (j = i + 1; j < n - 1; j++)
            if (rel[j] < rel[i]) {
                int t = rel[i];
                rel[i] = rel[j];
                rel[j] = t;
            }
    for (i = 0; i < (int)(sizeof CHORD_INDEX / sizeof CHORD_INDEX[0]); i++) {
        const ChordShape *c = &CHORD_INDEX[i];
        if (c->n != n - 1) continue;
        for (j = 0; j < c->n; j++)
            if (c->iv[j] != rel[j]) break;
        if (j == c->n) {
            d->type = c->index;
            for (j = 0; j < n - 1; j++) d->iv[j] = rel[j];
            return;
        }
    }
    d->type = rel[0] == 3 ? 1 : 0;
    for (j = 0; j < n - 1; j++) d->iv[j] = rel[j];
}

static int pc_mask(int root, const int *iv, int niv)
{
    int mask = 0, i;
    mask |= 1 << mod12(root);
    for (i = 0; i < niv; i++) mask |= 1 << mod12(root + iv[i]);
    return mask;
}

typedef struct {
    int n, choices[4][3], nchoice[4];
    int cur[4], best[4], bestn;
    double best_score;
    const int *prev;
    int nprev;
    int root;
    const int *iv;
    int niv;
} Voice;

static void voice_try(Voice *v, int depth)
{
    int i, j;
    if (depth == v->n) {
        int notes[4];
        double spread, score = 0.0;
        memcpy(notes, v->cur, (size_t)v->n * sizeof(int));
        for (i = 0; i < v->n; i++)
            for (j = i + 1; j < v->n; j++)
                if (notes[j] < notes[i]) {
                    int t = notes[i];
                    notes[i] = notes[j];
                    notes[j] = t;
                }
        spread = notes[v->n - 1] - notes[0];
        score = 0.55 * spread;
        if (v->prev)
            for (i = 0; i < v->n && i < v->nprev; i++) score += abs(notes[i] - v->prev[i]);
        if (v->bestn == 0 || score < v->best_score) {
            v->best_score = score;
            v->bestn = v->n;
            memcpy(v->best, notes, (size_t)v->n * sizeof(int));
        }
        return;
    }
    for (i = 0; i < v->nchoice[depth]; i++) {
        v->cur[depth] = v->choices[depth][i];
        voice_try(v, depth + 1);
    }
}

/* One note per chord tone, nearest to the previous voicing's shape. */
static int voice_chord(int root, const int *iv, int niv, const int *prev, int nprev,
                       int lo, int hi, int *out)
{
    Voice v;
    int pcs[MAX_VOICES], i, n = niv + 1;
    memset(&v, 0, sizeof v);
    pcs[0] = mod12(root);
    for (i = 0; i < niv; i++) pcs[i + 1] = mod12(root + iv[i]);
    v.n = n;
    v.prev = prev;
    v.nprev = nprev;
    for (i = 0; i < n; i++) {
        int p;
        v.nchoice[i] = 0;
        for (p = lo; p <= hi && v.nchoice[i] < 3; p++)
            if (p % 12 == pcs[i]) v.choices[i][v.nchoice[i]++] = p;
        if (v.nchoice[i] == 0) {
            for (p = 0; p < n; p++) out[p] = root + 60 + (p == 0 ? 0 : iv[p - 1]);
            return n;
        }
    }
    voice_try(&v, 0);
    memcpy(out, v.best, (size_t)n * sizeof(int));
    return n;
}

static int nearest_in(int mask, int target, int lo, int hi)
{
    int n, best = -1;
    for (n = lo; n <= hi; n++) {
        if (!(mask & (1 << (n % 12)))) continue;
        if (best < 0 || abs(n - target) < abs(best - target)) best = n;
    }
    return best < 0 ? (target < lo ? lo : target > hi ? hi : target) : best;
}

static void put_step(char rows[6][17], int lane, int step, char ch)
{
    rows[lane][step % 16] = ch;
}

static void put_range(char rows[6][17], int lane, int from, int to, int by, char ch)
{
    int s;
    for (s = from; s < to; s += by) put_step(rows, lane, s, ch);
}

static void put_list(char rows[6][17], int lane, const int *steps, int n, char ch)
{
    int i;
    for (i = 0; i < n; i++) put_step(rows, lane, steps[i], ch);
}

/* ---------------------------------------------------------- the drum feels */

static void drum_rows(const char *style, int energy, Rng *rng, char rows[6][17],
                      double *swing, int *swing8, Feel *feel)
{
    static const int hat2[] = {2, 6, 10, 14};
    static const int hat4[] = {0, 4, 8, 12};
    static const int hat_all[] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15};
    static const int odd[] = {1, 3, 5, 7, 9, 11, 13, 15};
    static const int trap_kicks[5][4] = {
        {0, 7, 10, -1}, {0, 3, 10, -1}, {0, 6, 10, -1}, {0, 10, -1, -1}, {0, 3, 7, 10},
    };
    static const int pick4[] = {3, 7, 11, 15};
    static const int pick3[] = {3, 11, 15};
    int lane, step, i;
    for (lane = 0; lane < 6; lane++)
        for (step = 0; step < 16; step++) rows[lane][step] = '.';
    *swing = 0.0;
    *swing8 = 0;
    feel->kick_decay = 7.0;
    feel->snare_hz = 185.0;
    feel->hat_decay = 44.0;
    feel->open_decay = 9.0;
    feel->volume = 0.9;

    if (!strcmp(style, "house")) {
        put_list(rows, 0, hat4, 4, 'x');
        put_step(rows, 2, 4, energy >= 3 ? 'X' : 'x');
        put_step(rows, 2, 12, energy >= 3 ? 'X' : 'x');
        if (energy >= 1) put_list(rows, 3, hat2, 4, energy >= 3 ? 'X' : 'x');
        if (energy >= 2) {
            put_list(rows, 3, odd, 8, 'o');
            if (rng_double(rng) < 0.7) put_list(rows, 4, hat2, 4, 'o');
        }
        if (energy >= 3 && rng_double(rng) < 0.5) {
            int got[2];
            rng_sample(rng, pick4, 4, 2, got);
            put_list(rows, 5, got, 2, 'o');
        }
        feel->kick_decay = 6.5;
        feel->hat_decay = 38.0;
        feel->open_decay = 8.0;
    } else if (!strcmp(style, "techno")) {
        put_list(rows, 0, hat4, 4, 'x');
        put_step(rows, 2, 4, 'x');
        put_step(rows, 2, 12, 'x');
        put_range(rows, 3, 0, 16, 2, 'o');
        put_list(rows, 3, hat4, 4, 'x');
        if (energy >= 2) {
            put_step(rows, 4, 6, 'o');
            put_step(rows, 4, 14, 'o');
            {
                int got[2];
                rng_sample(rng, pick4, 4, 2, got);
                put_list(rows, 5, got, 2, 'o');
            }
        }
        if (energy >= 3) {
            put_list(rows, 3, hat_all, 16, 'o');
            put_list(rows, 3, hat2, 4, 'x');
        }
        feel->kick_decay = 8.0;
        feel->snare_hz = 190.0;
        feel->hat_decay = 30.0;
        feel->open_decay = 7.0;
    } else if (!strcmp(style, "trap")) {
        const int *kick = trap_kicks[rng_below(rng, 5)];
        for (i = 0; i < 4 && kick[i] >= 0; i++) put_step(rows, 0, kick[i], 'x');
        put_step(rows, 1, 8, 'X');
        if (rng_double(rng) < 0.6) put_step(rows, 2, 8, 'o');
        put_range(rows, 3, 0, 16, 2, 'o');
        put_list(rows, 3, hat4, 4, 'x');
        if (energy >= 2) {
            put_step(rows, 3, 13, 'r');
            put_step(rows, 3, 14, 'r');
        }
        if (energy >= 3) {
            put_list(rows, 3, hat_all, 16, 'o');
            put_step(rows, 3, 14, 'r');
        }
        if (rng_double(rng) < 0.5) {
            int got[1];
            rng_sample(rng, pick3, 3, 1, got);
            put_step(rows, 5, got[0], 'o');
        }
        feel->kick_decay = 5.5;
        feel->snare_hz = 210.0;
        feel->hat_decay = 26.0;
        feel->open_decay = 6.5;
    } else if (!strcmp(style, "lofi")) {
        if (rng_double(rng) < 0.5) {
            put_step(rows, 0, 0, 'x');
            put_step(rows, 0, 7, 'x');
        } else {
            put_step(rows, 0, 0, 'x');
            put_step(rows, 0, 10, 'x');
        }
        put_step(rows, 1, 4, 'x');
        put_step(rows, 1, 12, 'x');
        if (rng_double(rng) < 0.6) put_step(rows, 1, 15, 'o');
        put_range(rows, 3, 0, 16, 2, 'o');
        put_list(rows, 3, hat2, 4, 'x');
        if (energy >= 2) {
            put_list(rows, 3, odd, 8, '.');
            put_step(rows, 5, 15, 'o');
        }
        *swing = 0.10 + 0.08 * rng_double(rng);
        *swing8 = 1;
        feel->kick_decay = 7.5;
        feel->snare_hz = 170.0;
        feel->hat_decay = 54.0;
        feel->open_decay = 10.0;
        feel->volume = 0.85;
    } else if (!strcmp(style, "synthwave")) {
        put_list(rows, 0, hat4, 4, 'x');
        put_step(rows, 2, 4, 'X');
        put_step(rows, 2, 12, 'X');
        put_range(rows, 3, 0, 16, 2, 'x');
        if (energy >= 2) {
            put_list(rows, 4, hat2, 4, 'o');
            put_step(rows, 5, 15, 'o');
        }
        feel->kick_decay = 7.0;
        feel->snare_hz = 200.0;
        feel->hat_decay = 40.0;
        feel->open_decay = 9.0;
    } else if (!strcmp(style, "chiptune")) {
        put_step(rows, 0, 0, 'x');
        put_step(rows, 0, 8, 'x');
        put_step(rows, 1, 4, 'X');
        put_step(rows, 1, 12, 'X');
        put_list(rows, 3, hat_all, 16, 'o');
        put_list(rows, 3, hat4, 4, 'x');
        if (energy >= 2) {
            put_step(rows, 0, 3, 'o');
            put_step(rows, 0, 11, 'o');
            put_step(rows, 5, 7, 'o');
            put_step(rows, 5, 15, 'o');
        }
        feel->kick_decay = 8.5;
        feel->snare_hz = 215.0;
        feel->hat_decay = 30.0;
        feel->open_decay = 7.0;
        feel->volume = 0.82;
    } else if (!strcmp(style, "ambient")) {
        if (energy >= 2) {
            put_step(rows, 5, 6, 'o');
            put_step(rows, 5, 14, 'o');
            put_step(rows, 5, 3, 'o');
        }
        feel->volume = 0.6;
        feel->hat_decay = 60.0;
    } else if (!strcmp(style, "dnb")) {
        put_step(rows, 0, 0, 'x');
        put_step(rows, 0, 10, 'x');
        put_step(rows, 1, 4, 'X');
        put_step(rows, 1, 12, 'X');
        put_range(rows, 3, 0, 16, 2, 'o');
        put_list(rows, 3, hat4, 4, 'x');
        if (energy >= 2) {
            put_step(rows, 0, 6, 'o');
            put_step(rows, 5, 7, 'o');
            put_step(rows, 5, 15, 'o');
            put_list(rows, 3, odd, 8, 'o');
        }
        feel->kick_decay = 6.0;
        feel->snare_hz = 205.0;
        feel->hat_decay = 32.0;
        feel->open_decay = 7.5;
    } else if (!strcmp(style, "hiphop")) {
        put_step(rows, 0, 0, 'x');
        put_step(rows, 0, 10, 'x');
        put_step(rows, 1, 4, 'X');
        put_step(rows, 1, 12, 'X');
        put_range(rows, 3, 0, 16, 2, 'o');
        put_list(rows, 3, hat2, 4, 'x');
        if (energy >= 2) {
            put_step(rows, 1, 15, 'o');
            put_step(rows, 5, 7, 'o');
        }
        *swing = 0.08 + 0.08 * rng_double(rng);
        *swing8 = 1;
        feel->kick_decay = 7.0;
        feel->snare_hz = 180.0;
        feel->hat_decay = 48.0;
        feel->open_decay = 9.0;
        feel->volume = 0.88;
    } else if (!strcmp(style, "disco")) {
        put_list(rows, 0, hat4, 4, 'x');
        put_step(rows, 1, 4, 'X');
        put_step(rows, 1, 12, 'X');
        put_range(rows, 3, 0, 16, 2, 'x');
        put_list(rows, 4, hat2, 4, 'o');
        if (energy >= 2) {
            put_step(rows, 5, 15, 'o');
            put_step(rows, 5, 3, 'o');
            put_step(rows, 5, 7, 'o');
        }
        feel->kick_decay = 6.0;
        feel->snare_hz = 195.0;
        feel->hat_decay = 34.0;
        feel->open_decay = 8.5;
    } else if (!strcmp(style, "rock")) {
        put_step(rows, 0, 0, 'x');
        put_step(rows, 0, 8, 'x');
        put_step(rows, 1, 4, 'X');
        put_step(rows, 1, 12, 'X');
        put_range(rows, 3, 0, 16, 2, 'x');
        if (energy >= 2) {
            put_step(rows, 0, 10, 'o');
            put_step(rows, 5, 15, 'o');
        }
        feel->kick_decay = 6.5;
        feel->snare_hz = 200.0;
        feel->hat_decay = 36.0;
        feel->open_decay = 9.0;
        feel->volume = 0.95;
    } else {
        internal_error("unknown drum feel");
    }
}

static void with_fill(char rows[6][17])
{
    int st;
    for (st = 13; st <= 15; st++) rows[1][st] = 'x';
    for (st = 11; st <= 15; st++)
        if (rows[5][st] == '.') rows[5][st] = 'o';
}

/* ---------------------------------------------------------------- composer */

typedef struct {
    char name[16];
    int bars, energy, start;
} PlanSection;

typedef struct {
    int valid;
    int root, type, degree;
    int iv[MAX_VOICES];
    int niv;
    int notes[6], nnotes;
} BarChord;

typedef struct {
    Rng rng, title_rng;
    long long seed;
    const Genre *genre;
    int bars;
    double bpm;
    int key_root;
    const Scale *scale;
    char *title;
    Song *song;
    PlanSection plan[MAX_PLAN];
    int nplan;
} Composer;

static const char *KEY_NAMES[] = {
    "C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B",
};

static int key_note(const char *name)
{
    if (!strcmp(name, "C")) return 0;
    if (!strcmp(name, "C#") || !strcmp(name, "DB")) return 1;
    if (!strcmp(name, "D")) return 2;
    if (!strcmp(name, "D#") || !strcmp(name, "EB")) return 3;
    if (!strcmp(name, "E")) return 4;
    if (!strcmp(name, "F")) return 5;
    if (!strcmp(name, "F#") || !strcmp(name, "GB")) return 6;
    if (!strcmp(name, "G")) return 7;
    if (!strcmp(name, "G#") || !strcmp(name, "AB")) return 8;
    if (!strcmp(name, "A")) return 9;
    if (!strcmp(name, "A#") || !strcmp(name, "BB")) return 10;
    if (!strcmp(name, "B")) return 11;
    return -1;
}

static int is_alpha(int c) { return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z'); }
static int is_space(int c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' || c == '\f'; }

/* "'A minor', 'F# dorian' -> root pitch class and scale." */
static int parse_key(const char *text, int *root, const Scale **scale)
{
    const char *p = text, *start;
    char note[8], name[64];
    size_t i, n;
    int r;
    while (is_space((unsigned char)*p)) p++;
    if (!(*p >= 'A' && *p <= 'G') && !(*p >= 'a' && *p <= 'g')) goto bad;
    note[0] = (char)toupper((unsigned char)*p++);
    n = 1;
    if (*p == '#' || *p == 'b') note[n++] = *p++;
    note[n] = 0;
    if (!is_space((unsigned char)*p)) goto bad;
    while (is_space((unsigned char)*p)) p++;
    if (!is_alpha((unsigned char)*p)) goto bad;
    start = p;
    while (is_alpha((unsigned char)*p) || *p == ' ') p++;
    n = (size_t)(p - start);
    while (n > 0 && start[n - 1] == ' ') n--;
    while (is_space((unsigned char)*p)) p++;
    if (*p != 0) goto bad;
    if (n >= sizeof name) goto bad;
    for (i = 0; i < n; i++) {
        int c = (unsigned char)start[i];
        name[i] = (char)tolower(c);
    }
    name[n] = 0;
    r = key_note(note);
    if (r < 0) {
        fprintf(stderr, "tdaw-random: unknown note '%s'\n", note);
        return -1;
    }
    if (!strcmp(name, "natural minor") || !strcmp(name, "aeolian")) copy_name(name, sizeof name, "minor");
    else if (!strcmp(name, "ionian")) copy_name(name, sizeof name, "major");
    else if (!strcmp(name, "harm minor")) copy_name(name, sizeof name, "harmonic minor");
    else if (!strcmp(name, "mel minor")) copy_name(name, sizeof name, "melodic minor");
    else if (!strcmp(name, "pentatonic")) copy_name(name, sizeof name, "pentatonic minor");
    else if (!strcmp(name, "min pent")) copy_name(name, sizeof name, "pentatonic minor");
    else if (!strcmp(name, "maj pent")) copy_name(name, sizeof name, "pentatonic major");
    *scale = find_scale(name);
    if (!*scale) {
        fprintf(stderr, "tdaw-random: unknown scale '%s' (try 'A minor' or 'F# dorian')\n", name);
        return -1;
    }
    *root = r;
    return 0;
bad:
    fputs("tdaw-random: --key wants something like 'A minor' or 'F# dorian'\n", stderr);
    return -1;
}

static uint64_t fnv1a(const char *s)
{
    uint64_t h = 1469598103934665603ULL;
    while (*s) {
        h ^= (unsigned char)*s++;
        h *= 1099511628211ULL;
    }
    return h;
}

static uint64_t splitmix64(uint64_t x)
{
    x += 0x9e3779b97f4a7c15ULL;
    x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ULL;
    x = (x ^ (x >> 27)) * 0x94d049bb133111ebULL;
    return x ^ (x >> 31);
}

static char *strip_dup(const char *s)
{
    const char *a = s, *b = s + strlen(s);
    char *out;
    size_t n;
    while (a < b && is_space((unsigned char)*a)) a++;
    while (b > a && is_space((unsigned char)b[-1])) b--;
    n = (size_t)(b - a);
    out = xmalloc(n + 1);
    memcpy(out, a, n);
    out[n] = 0;
    return out;
}

static char *make_title(Composer *c)
{
    const char *a = TITLE_A[rng_below(&c->title_rng, NTITLE_A)];
    const char *b = TITLE_B[rng_below(&c->title_rng, NTITLE_B)];
    size_t n = strlen(a) + 1 + strlen(b) + 1;
    char *t = xmalloc(n);
    snprintf(t, n, "%s %s", a, b);
    return t;
}

static void plan_add(Composer *c, const char *name, int bars, int energy)
{
    if (c->nplan >= MAX_PLAN) internal_error("section plan");
    copy_name(c->plan[c->nplan].name, sizeof c->plan[c->nplan].name, name);
    c->plan[c->nplan].bars = bars;
    c->plan[c->nplan].energy = energy;
    c->nplan++;
}

static void make_plan(Composer *c)
{
    int bars = c->bars;
    c->nplan = 0;
    if (bars == 8) {
        plan_add(c, "Intro", 2, 0);
        plan_add(c, "Drop", 4, 3);
        plan_add(c, "Outro", 2, 0);
    } else if (bars < 16) {
        plan_add(c, "Intro", 4, 0);
        plan_add(c, "Drop", bars - 8, 3);
        plan_add(c, "Outro", 4, 0);
    } else if (bars < 32) {
        int rest = bars - 8, groove = rest / 2;
        if (groove < 4) groove = 4;
        plan_add(c, "Intro", 4, 0);
        plan_add(c, "Groove", groove, 1);
        plan_add(c, "Drop", rest - groove, 3);
        plan_add(c, "Outro", 4, 0);
    } else {
        int extra = bars - 32, k = 2;
        plan_add(c, "Intro", 4, 0);
        plan_add(c, "Groove", 8, 1);
        plan_add(c, "Drop", 8, 3);
        plan_add(c, "Break", 4, 0);
        plan_add(c, "Final", 8, 3);
        while (extra >= 16) {
            char name[16];
            snprintf(name, sizeof name, "Final%d", k);
            plan_add(c, name, 8, 3);
            snprintf(name, sizeof name, "Drop%d", k);
            plan_add(c, name, 8, 3);
            extra -= 16;
            k++;
        }
        if (extra > 0) {
            char name[16];
            if (k == 2) snprintf(name, sizeof name, "Outro");
            else snprintf(name, sizeof name, "Outro%d", k);
            plan_add(c, name, extra, 0);
        }
    }
}

static int comp_init(Composer *c, long long seed, const char *genre_arg, long long bars,
                     long long bpm_arg, int have_bpm, const char *key, const char *title)
{
    static const int wobble[] = {-1, 0, 1};
    char lower[64];
    size_t i, n;
    memset(c, 0, sizeof *c);
    c->seed = seed;
    rng_seed(&c->rng, (uint64_t)seed, 0xda3ULL);
    if (genre_arg && *genre_arg) {
        n = strlen(genre_arg);
        if (n >= sizeof lower) n = sizeof lower - 1;
        for (i = 0; i < n; i++) lower[i] = (char)tolower((unsigned char)genre_arg[i]);
        lower[n] = 0;
        c->genre = find_genre(lower);
        if (!c->genre) {
            fprintf(stderr, "tdaw-random: unknown genre '%s' (see: tdaw-random genres)\n", lower);
            return -1;
        }
    } else {
        int idx = (int)rng_below(&c->rng, NGENRES);
        c->genre = &GENRES[idx];
    }
    if (bars < 8 || bars > MAX_BARS || bars % 4 != 0) {
        fputs("tdaw-random: --bars must be a multiple of 4, from 8 to 256\n", stderr);
        return -1;
    }
    c->bars = (int)bars;
    if (!have_bpm) {
        bpm_arg = rng_range(&c->rng, c->genre->bpm_lo, c->genre->bpm_hi);
        if (rng_double(&c->rng) < 0.55)
            bpm_arg += rng_pick_int(&c->rng, wobble, 3);
    }
    if (bpm_arg < 20 || bpm_arg > 999) {
        fputs("tdaw-random: --bpm must be between 20 and 999\n", stderr);
        return -1;
    }
    c->bpm = (double)bpm_arg;
    if (key && *key) {
        if (parse_key(key, &c->key_root, &c->scale) < 0) return -1;
    } else {
        c->key_root = (int)rng_below(&c->rng, 12);
        c->scale = find_scale(c->genre->scales[rng_below(&c->rng, (uint32_t)c->genre->nscales)]);
        if (!c->scale) internal_error("genre scale");
    }
    rng_seed(&c->title_rng, (uint64_t)seed ^ fnv1a(c->genre->name), 0x51ed270bULL);
    c->title = (title && *title) ? strip_dup(title) : make_title(c);
    return 0;
}

static void comp_free(Composer *c)
{
    free(c->title);
    memset(c, 0, sizeof *c);
}

static void make_chords(Composer *c, BarChord *bar_chord)
{
    const Genre *p = c->genre;
    int prog[4], proglen, i, s, k;
    int bar0 = 0;
    int prev[4], nprev = 0;
    {
        int which = (int)rng_below(&c->rng, (uint32_t)p->nprogs);
        proglen = p->prog_len[which];
        for (i = 0; i < proglen; i++) prog[i] = p->progs[which][i];
    }
    if (proglen > 1 && rng_double(&c->rng) < 0.25) {
        int cut = (int)rng_below(&c->rng, (uint32_t)(proglen - 1)) + 1;
        int tmp[4];
        for (i = 0; i < proglen; i++) tmp[i] = prog[(cut + i) % proglen];
        for (i = 0; i < proglen; i++) prog[i] = tmp[i];
    }
    for (i = 0; i < c->nplan; i++) {
        const PlanSection *sec = &c->plan[i];
        int chord_bars = (strncmp(sec->name, "Break", 5) == 0 ||
                          strncmp(sec->name, "Outro", 5) == 0 ||
                          !strcmp(p->chords, "sustain")) ? 2 : 1;
        int count = (sec->bars + chord_bars - 1) / chord_bars;
        for (s = 0; s < count; s++) {
            int bar = bar0 + s * chord_bars;
            int length = chord_bars;
            int degree = prog[s % proglen];
            int seventh = p->seventh >= 1.0 || rng_double(&c->rng) < p->seventh;
            Diatonic d;
            int notes[4], nnotes;
            if (bar0 + sec->bars - bar < length) length = bar0 + sec->bars - bar;
            if (length <= 0) break;
            diatonic_chord(c->scale, degree, seventh, &d);
            d.root = mod12(d.root + c->key_root);
            nnotes = voice_chord(d.root, d.iv, d.niv, nprev ? prev : NULL, nprev, 50, 78, notes);
            memcpy(prev, notes, (size_t)nnotes * sizeof(int));
            nprev = nnotes;
            for (k = 0; k < length; k++) {
                BarChord *bc = &bar_chord[bar + k];
                bc->valid = 1;
                bc->root = d.root;
                bc->type = d.type;
                bc->degree = degree;
                bc->niv = d.niv;
                memcpy(bc->iv, d.iv, sizeof d.iv);
                bc->nnotes = nnotes;
                memcpy(bc->notes, notes, (size_t)nnotes * sizeof(int));
            }
            add_harmony(c->song, bar * 4.0, length * 4.0, d.root, d.type, -1);
        }
        bar0 += sec->bars;
    }
}

static void make_bass(Composer *c, const BarChord *bar_chord, int track)
{
    const Genre *p = c->genre;
    Rng *rng = &c->rng;
    NoteIn *notes = NULL;
    int nnotes = 0, cap = 0, i;
    char name[64];
    int base, root_note;
    snprintf(name, sizeof name, "Bass %s", p->bass_wave == W_SINE ? "sine" :
             p->bass_wave == W_SQUARE ? "square" : p->bass_wave == W_SAW ? "saw" :
             p->bass_wave == W_TRI ? "tri" : "noise");
    base = add_gen(c->song, name, p->bass_wave, fold_pc(c->key_root, 33, 45), 4.0, 0.5, 3.0, 40.0);
    root_note = c->song->samples[base].note;
    for (i = 0; i < c->nplan; i++) {
        const PlanSection *sec = &c->plan[i];
        int b;
        nnotes = 0;
        if (!strcmp(sec->name, "Intro") && rng_double(rng) < 0.5) continue;
        for (b = 0; b < sec->bars; b++) {
            const BarChord *ch = &bar_chord[sec->start + b];
            int root_pc, root, fifth, octv, st;
            double at;
            if (!ch->valid) continue;
            root_pc = ch->root;
            root = fold_pc(root_pc, 33, 45);
            fifth = fold_pc(mod12(root_pc + 7), 33, 45);
            octv = fold_pc(root_pc, 45, 57);
            at = b * 4.0;
            if (!strcmp(p->bass, "pulse")) {
                for (st = 0; st < 16; st += 2) {
                    int n;
                    if (rng_double(rng) < (sec->energy < 3 ? 0.10 : 0.04)) continue;
                    if ((st == 6 || st == 14) && rng_double(rng) < 0.45) n = octv;
                    else if (st == 10 && rng_double(rng) < 0.3) n = fifth;
                    else n = root;
                    notes = grow(notes, &cap, nnotes + 1, sizeof *notes);
                    notes[nnotes].note = n;
                    notes[nnotes].start = at + st * 0.25;
                    notes[nnotes].len = 0.2;
                    notes[nnotes].vel = st % 4 == 0 ? 0.78 : 0.62;
                    nnotes++;
                }
            } else if (!strcmp(p->bass, "octave")) {
                for (st = 0; st < 16; st += 2) {
                    int n = (st == 0 || st == 4 || st == 8 || st == 12) ? octv : root;
                    notes = grow(notes, &cap, nnotes + 1, sizeof *notes);
                    notes[nnotes].note = n;
                    notes[nnotes].start = at + st * 0.25;
                    notes[nnotes].len = 0.2;
                    notes[nnotes].vel = st % 4 == 0 ? 0.8 : 0.62;
                    nnotes++;
                }
            } else if (!strcmp(p->bass, "funk")) {
                static const int step[6] = {0, 3, 6, 10, 11, 14};
                static const double len[6] = {0.4, 0.2, 0.3, 0.45, 0.2, 0.2};
                static const int idx[6] = {0, 0, 1, 2, 0, 0};
                int q;
                for (q = 0; q < 6; q++) {
                    int n;
                    if (rng_double(rng) < 0.12) continue;
                    n = idx[q] == 0 ? root : idx[q] == 1 ? fifth : octv;
                    notes = grow(notes, &cap, nnotes + 1, sizeof *notes);
                    notes[nnotes].note = n;
                    notes[nnotes].start = at + step[q] * 0.25;
                    notes[nnotes].len = len[q];
                    notes[nnotes].vel = idx[q] == 0 ? 0.8 : 0.62;
                    nnotes++;
                }
            } else if (!strcmp(p->bass, "sub")) {
                notes = grow(notes, &cap, nnotes + 1, sizeof *notes);
                notes[nnotes].note = root;
                notes[nnotes].start = at;
                notes[nnotes].len = sec->energy < 3 ? 2.2 : 1.4;
                notes[nnotes].vel = 0.9;
                nnotes++;
                if (rng_double(rng) < 0.75) {
                    notes = grow(notes, &cap, nnotes + 1, sizeof *notes);
                    notes[nnotes].note = root;
                    notes[nnotes].start = at + 2.5;
                    notes[nnotes].len = 1.3;
                    notes[nnotes].vel = 0.7;
                    nnotes++;
                }
            } else if (!strcmp(p->bass, "long")) {
                notes = grow(notes, &cap, nnotes + 1, sizeof *notes);
                notes[nnotes].note = root;
                notes[nnotes].start = at;
                notes[nnotes].len = 3.4;
                notes[nnotes].vel = 0.8;
                nnotes++;
                if (rng_double(rng) < 0.45) {
                    notes = grow(notes, &cap, nnotes + 1, sizeof *notes);
                    notes[nnotes].note = fifth;
                    notes[nnotes].start = at + 2.75;
                    notes[nnotes].len = 1.0;
                    notes[nnotes].vel = 0.55;
                    nnotes++;
                }
            } else {
                notes = grow(notes, &cap, nnotes + 1, sizeof *notes);
                notes[nnotes].note = root;
                notes[nnotes].start = at;
                notes[nnotes].len = 1.5;
                notes[nnotes].vel = 0.8;
                nnotes++;
            }
        }
        if (nnotes)
            add_note_clip(c->song, base, track, sec->start * 4.0, sec->bars * 4.0,
                          notes, nnotes, root_note);
    }
    free(notes);
}

static const char *wave_name(int wave)
{
    switch (wave) {
    case W_SINE: return "sine";
    case W_SQUARE: return "square";
    case W_SAW: return "saw";
    case W_TRI: return "tri";
    default: return "noise";
    }
}

static void make_lead(Composer *c, const BarChord *bar_chord, int track)
{
    const Genre *p = c->genre;
    Rng *rng = &c->rng;
    NoteIn *notes = NULL;
    int nnotes = 0, cap = 0, i;
    static const int starts[] = {69, 72, 74, 76};
    static const double durs[] = {0.5, 0.5, 1.0, 1.0, 1.5};
    static const int move[] = {-2, -1, -1, 0, 0, 1, 1, 2};
    char name[64];
    int base, cur;
    snprintf(name, sizeof name, "Lead %s", wave_name(p->lead_wave));
    base = add_gen(c->song, name, p->lead_wave, 72, 2.0, 0.28, 4.0, 90.0);
    for (i = 0; i < c->nplan; i++) {
        const PlanSection *sec = &c->plan[i];
        int b;
        double limit = p->lead + 0.25;
        if (limit > 1.0) limit = 1.0;
        if (sec->energy < 2 || (strncmp(sec->name, "Drop", 4) != 0 &&
                                strncmp(sec->name, "Final", 5) != 0))
            continue;
        if (rng_double(rng) > limit) continue;
        nnotes = 0;
        cur = rng_pick_int(rng, starts, 4);
        for (b = 0; b < sec->bars; b++) {
            const BarChord *ch = &bar_chord[sec->start + b];
            int cps, spcs, s;
            double beat = 0.0;
            if (!ch->valid) continue;
            cps = pc_mask(ch->root, ch->iv, ch->niv);
            spcs = 0;
            for (s = 0; s < c->scale->nsteps; s++)
                spcs |= 1 << mod12(c->key_root + c->scale->steps[s]);
            while (beat < 4.0) {
                int strong = fabs(fmod(beat, 2.0)) < 1e-9;
                double dur;
                int pcs, target, n;
                if (rng_double(rng) > (strong ? 0.60 : 0.34)) {
                    beat += 0.5;
                    continue;
                }
                dur = rng_pick_double(rng, durs, 5);
                if (dur > 4.0 - beat) dur = 4.0 - beat;
                pcs = (strong || rng_double(rng) < 0.35) ? cps : spcs;
                target = cur + rng_pick_int(rng, move, 8);
                n = nearest_in(pcs, target, 64, 86);
                if (rng_double(rng) < 0.07) n = (int)clampd(n + 12, 64, 88);
                notes = grow(notes, &cap, nnotes + 1, sizeof *notes);
                notes[nnotes].note = n;
                notes[nnotes].start = b * 4.0 + beat;
                notes[nnotes].len = dur;
                notes[nnotes].vel = strong ? 0.9 : 0.7;
                nnotes++;
                cur = n;
                beat += dur;
            }
        }
        if (nnotes)
            add_note_clip(c->song, base, track, sec->start * 4.0, sec->bars * 4.0,
                          notes, nnotes, 72);
    }
    free(notes);
}

static void make_arp(Composer *c, const BarChord *bar_chord, int track)
{
    const Genre *p = c->genre;
    Rng *rng = &c->rng;
    NoteIn *notes = NULL;
    int nnotes = 0, cap = 0, i;
    char name[64];
    int base;
    snprintf(name, sizeof name, "Arp %s", wave_name(p->arp_wave));
    base = add_gen(c->song, name, p->arp_wave, 72, 0.5, 0.2, 3.0, 50.0);
    for (i = 0; i < c->nplan; i++) {
        const PlanSection *sec = &c->plan[i];
        int b;
        if (sec->energy < 2 || rng_double(rng) > p->arp) continue;
        nnotes = 0;
        for (b = 0; b < sec->bars; b++) {
            const BarChord *ch = &bar_chord[sec->start + b];
            int pool[32], npool = 0, n, idx;
            int dir;
            if (!ch->valid) continue;
            {
                int mask = pc_mask(ch->root, ch->iv, ch->niv);
                for (n = 60; n <= 84; n++)
                    if (mask & (1 << (n % 12))) pool[npool++] = n;
            }
            if (npool == 0) continue;
            dir = (int)rng_below(rng, 3);
            for (idx = 0; idx < 8; idx++) {
                int at;
                if (dir == 0) at = idx % npool;
                else if (dir == 1) at = npool - 1 - (idx % npool);
                else {
                    int seqlen = npool + (npool - 2 > 0 ? npool - 2 : 0);
                    int q = idx % seqlen;
                    at = q < npool ? q : npool - 1 - (q - npool + 1);
                }
                if (rng_double(rng) < 0.08) continue;
                notes = grow(notes, &cap, nnotes + 1, sizeof *notes);
                notes[nnotes].note = pool[at];
                notes[nnotes].start = b * 4.0 + idx * 0.5;
                notes[nnotes].len = 0.4;
                notes[nnotes].vel = 0.55 + 0.12 * (idx % 2 == 0);
                nnotes++;
            }
        }
        if (nnotes)
            add_note_clip(c->song, base, track, sec->start * 4.0, sec->bars * 4.0,
                          notes, nnotes, 72);
    }
    free(notes);
}

typedef struct {
    int notes[6], nnotes;
    double beats;
    int sample;
} ChordCache;

static int chord_cache_find(const ChordCache *cache, int n, const int *notes, int nnotes,
                            double beats)
{
    int i;
    for (i = 0; i < n; i++) {
        if (cache[i].nnotes != nnotes || cache[i].beats != beats) continue;
        if (!memcmp(cache[i].notes, notes, (size_t)nnotes * sizeof(int))) return cache[i].sample;
    }
    return -1;
}

static void add_chords(Composer *c, const BarChord *bar_chord, int track)
{
    const Genre *p = c->genre;
    Rng *rng = &c->rng;
    ChordCache *cache = NULL;
    int ncache = 0, cache_cap = 0;
    int bar0 = 0, i, s;
    for (i = 0; i < c->nplan; i++) {
        const PlanSection *sec = &c->plan[i];
        int chord_bars = (strncmp(sec->name, "Break", 5) == 0 ||
                          strncmp(sec->name, "Outro", 5) == 0 ||
                          !strcmp(p->chords, "sustain")) ? 2 : 1;
        int count = (sec->bars + chord_bars - 1) / chord_bars;
        for (s = 0; s < count; s++) {
            int bar = bar0 + s * chord_bars;
            int length = chord_bars;
            const BarChord *ch;
            int sample;
            if (bar0 + sec->bars - bar < length) length = bar0 + sec->bars - bar;
            if (length <= 0) break;
            ch = &bar_chord[bar];
            if (!ch->valid) continue;
            if (!strcmp(p->chords, "stabs")) {
                char label[64];
                int st;
                sample = chord_cache_find(cache, ncache, ch->notes, ch->nnotes, 0.5);
                if (sample < 0) {
                    snprintf(label, sizeof label, "Stab %s%s", KEY_NAMES[ch->root % 12],
                             CHORD_NAMES[ch->type]);
                    sample = add_chord(c->song, label, ch->notes, ch->nnotes, p->pad_wave,
                                       0.5, 0.30, 3.0, 60.0);
                    cache = grow(cache, &cache_cap, ncache + 1, sizeof *cache);
                    memcpy(cache[ncache].notes, ch->notes, (size_t)ch->nnotes * sizeof(int));
                    cache[ncache].nnotes = ch->nnotes;
                    cache[ncache].beats = 0.5;
                    cache[ncache].sample = sample;
                    ncache++;
                }
                for (st = 2; st < 16; st += 4) {
                    if (rng_double(rng) < 0.20) continue;
                    add_clip(c->song, sample, track, bar * 4.0 + st * 0.25, 1, 0.5,
                             p->stab_gain, 0.0, 0.0);
                }
            } else {
                double beats = length * 4.0;
                char label[64];
                sample = chord_cache_find(cache, ncache, ch->notes, ch->nnotes, beats);
                if (sample < 0) {
                    const char *prefix = beats >= 8.0 ? "Pad " : "Chords ";
                    snprintf(label, sizeof label, "%s%s%s", prefix, KEY_NAMES[ch->root % 12],
                             CHORD_NAMES[ch->type]);
                    sample = add_chord(c->song, label, ch->notes, ch->nnotes, p->pad_wave,
                                       beats, 0.30, beats >= 8.0 ? 200.0 : 70.0,
                                       beats >= 8.0 ? 400.0 : 220.0);
                    cache = grow(cache, &cache_cap, ncache + 1, sizeof *cache);
                    memcpy(cache[ncache].notes, ch->notes, (size_t)ch->nnotes * sizeof(int));
                    cache[ncache].nnotes = ch->nnotes;
                    cache[ncache].beats = beats;
                    cache[ncache].sample = sample;
                    ncache++;
                }
                add_clip(c->song, sample, track, bar * 4.0, 0, 0.0, 0.0,
                         beats * 0.05 < 0.2 ? beats * 0.05 : 0.2,
                         beats * 0.12 < 0.6 ? beats * 0.12 : 0.6);
            }
        }
        bar0 += sec->bars;
    }
    free(cache);
}

typedef struct {
    char rows[6][17];
    double swing;
    int swing8, sample;
} BeatCache;

static void compose(Composer *c, Song *song)
{
    const Genre *p = c->genre;
    BarChord *bar_chord;
    BeatCache *cache = NULL;
    int ncache = 0, cache_cap = 0;
    int i, t_drums, t_bass, t_chords, t_lead, t_arp;
    c->song = song;
    make_plan(c);
    song_init(song, c->title, c->bpm, p->name, c->key_root, c->scale->index);
    bar_chord = xmalloc((size_t)c->bars * sizeof *bar_chord);
    memset(bar_chord, 0, (size_t)c->bars * sizeof *bar_chord);
    make_chords(c, bar_chord);
    {
        int bar0 = 0;
        for (i = 0; i < c->nplan; i++) {
            c->plan[i].start = bar0;
            add_section(song, bar0, c->plan[i].bars, c->plan[i].name);
            bar0 += c->plan[i].bars;
        }
    }
    {
        double eq[3] = {0.0, 0.0, 0.0};
        t_drums = add_track(song, "Drums", 0.72, 0.0, 0, 1200.0, 0.2,
                            clampd(p->drive * 0.4, 0.0, 0.2), 0.0, 0.02, eq, 1.0);
        t_bass = add_track(song, "Bass", 0.5, 0.0, 1,
                           clampd(p->filter_cut * 0.55, 400.0, 6000.0), 0.12,
                           clampd(p->drive, 0.0, 0.3), 0.0, 0.0, eq, 1.0);
        t_chords = add_track(song, "Chords", 0.34, -0.12, 1,
                             clampd(p->filter_cut, 1200.0, 9000.0), 0.16, 0.0, 0.06,
                             clampd(p->reverb * 0.8, 0.0, 0.8), eq, 1.0);
        t_lead = add_track(song, "Lead", 0.27, 0.16, 0, 1200.0, 0.2, 0.0,
                           clampd(p->delay, 0.0, 0.6), clampd(p->reverb * 0.5, 0.0, 0.5),
                           eq, 1.0);
        t_arp = add_track(song, "Arp", 0.20, 0.28, 1,
                          clampd(p->filter_cut * 0.8, 1000.0, 9000.0), 0.1, 0.0,
                          clampd(p->delay * 1.2, 0.0, 0.7),
                          clampd(p->reverb * 0.5, 0.0, 0.5), eq, 1.0);
    }
    add_chords(c, bar_chord, t_chords);
    make_bass(c, bar_chord, t_bass);
    make_lead(c, bar_chord, t_lead);
    make_arp(c, bar_chord, t_arp);
    for (i = 0; i < c->nplan; i++) {
        const PlanSection *sec = &c->plan[i];
        Feel feel;
        char rows[6][17];
        double swing, swing_key;
        int swing8, b, base, fill = -1;
        int all_dots = 1;
        if (sec->energy < 1) continue;
        drum_rows(p->drums, sec->energy, &c->rng, rows, &swing, &swing8, &feel);
        for (b = 0; b < 6; b++) {
            int st;
            for (st = 0; st < 16; st++)
                if (rows[b][st] != '.') all_dots = 0;
            rows[b][16] = 0;
        }
        if (all_dots) continue;
        swing_key = round_even(swing * 1000.0) / 1000.0;
        base = -1;
        for (b = 0; b < ncache; b++) {
            int lane, same = 1;
            if (cache[b].swing8 != swing8 || cache[b].swing != swing_key) continue;
            for (lane = 0; lane < 6; lane++)
                if (strcmp(cache[b].rows[lane], rows[lane])) same = 0;
            if (same) {
                base = cache[b].sample;
                break;
            }
        }
        if (base < 0) {
            char name[64];
            snprintf(name, sizeof name, "Drums %s", sec->name);
            base = add_beat(song, name, rows, swing, swing8, &feel);
            cache = grow(cache, &cache_cap, ncache + 1, sizeof *cache);
            memcpy(cache[ncache].rows, rows, sizeof rows);
            cache[ncache].swing = swing_key;
            cache[ncache].swing8 = swing8;
            cache[ncache].sample = base;
            ncache++;
        }
        if (sec->energy >= 2 && sec->bars >= 4 && rng_double(&c->rng) < 0.7) {
            char fill_rows[6][17];
            char name[64];
            memcpy(fill_rows, rows, sizeof fill_rows);
            with_fill(fill_rows);
            snprintf(name, sizeof name, "Drums %s fill", sec->name);
            fill = add_beat(song, name, fill_rows, swing, swing8, &feel);
        }
        for (b = 0; b < sec->bars; b++) {
            int use_fill = fill >= 0 && b == sec->bars - 1;
            add_clip(song, use_fill ? fill : base, t_drums, (sec->start + b) * 4.0,
                     0, 0.0, 0.0, 0.0, 0.0);
        }
    }
    free(cache);
    free(bar_chord);
    c->song = NULL;
}

/* ------------------------------------------------------------- the writer */

static int cmp_harmony(const void *a, const void *b)
{
    const Harmony *x = a, *y = b;
    if (x->at < y->at) return -1;
    if (x->at > y->at) return 1;
    if (x->len < y->len) return -1;
    if (x->len > y->len) return 1;
    if (x->root != y->root) return x->root < y->root ? -1 : 1;
    if (x->type != y->type) return x->type < y->type ? -1 : 1;
    if (x->bass != y->bass) return x->bass < y->bass ? -1 : 1;
    return 0;
}

static int cmp_section(const void *a, const void *b)
{
    const Section *x = a, *y = b;
    if (x->bar != y->bar) return x->bar < y->bar ? -1 : 1;
    if (x->bars != y->bars) return x->bars < y->bars ? -1 : 1;
    return strcmp(x->name, y->name);
}

static int cmp_clip(const void *a, const void *b)
{
    const Clip *x = a, *y = b;
    if (x->start != y->start) return x->start < y->start ? -1 : 1;
    if (x->track != y->track) return x->track < y->track ? -1 : 1;
    return x->seq < y->seq ? -1 : x->seq > y->seq ? 1 : 0;
}

static int cmp_note(const void *a, const void *b)
{
    const Note *x = a, *y = b;
    if (x->pattern != y->pattern) return x->pattern < y->pattern ? -1 : 1;
    if (x->start != y->start) return x->start < y->start ? -1 : 1;
    return x->seq < y->seq ? -1 : x->seq > y->seq ? 1 : 0;
}

static void write_song(const Song *s, Buf *b)
{
    char n9[64], n17[64];
    int i, j;
    buf_add(b, "tinydaw-project 1\n");
    buf_addf(b, "saved-by tdaw-random %s\n", VERSION);
    buf_add(b, "title ");
    for (i = 0; s->title[i]; i++) buf_addc(b, s->title[i] == '\n' ? ' ' : s->title[i]);
    buf_addc(b, '\n');
    buf_addf(b, "rate %d\n", s->rate);
    fmt_num(n17, sizeof n17, s->bpm, 17);
    buf_addf(b, "bpm %s\n", n17);
    fmt_num(n17, sizeof n17, s->a4, 17);
    buf_addf(b, "a4 %s\n", n17);
    fmt_num(n9, sizeof n9, 0.8, 9);
    buf_addf(b, "master %s\n", n9);
    buf_add(b, "loop 0 0 0\n");
    buf_add(b, "playhead 0\n");
    buf_add(b, "instrument -1 60 0\n");
    buf_addf(b, "key %d %d\n", s->key_root, s->key_scale);
    fmt_num(n9, sizeof n9, 0.30, 9); buf_addf(b, "fx 4 %s ", n9);
    fmt_num(n9, sizeof n9, 0.45, 9); buf_addf(b, "%s ", n9);
    fmt_num(n9, sizeof n9, 0.70, 9); buf_addf(b, "%s 0 ", n9);
    fmt_num(n9, sizeof n9, 0.60, 9); buf_addf(b, "%s ", n9);
    fmt_num(n9, sizeof n9, 0.45, 9); buf_addf(b, "%s ", n9);
    fmt_num(n9, sizeof n9, 0.55, 9); buf_addf(b, "%s -1 ", n9);
    fmt_num(n9, sizeof n9, 180.0, 9); buf_addf(b, "%s ", n9);
    fmt_num(n9, sizeof n9, 2.0, 9); buf_addf(b, "%s\n", n9);
    buf_add(b, "dynamics 1 -16 2.5 15 180 3 1 -1\n");
    buf_addf(b, "tags generated, random, %s\n", s->genre);

    if (s->nharmony) {
        Harmony *h = xmalloc((size_t)s->nharmony * sizeof *h);
        memcpy(h, s->harmony, (size_t)s->nharmony * sizeof *h);
        qsort(h, (size_t)s->nharmony, sizeof *h, cmp_harmony);
        for (i = 0; i < s->nharmony; i++) {
            char a[64], l[64];
            fmt_num(a, sizeof a, h[i].at, 9);
            fmt_num(l, sizeof l, h[i].len, 9);
            buf_addf(b, "harmony %s %s %d %d %d\n", a, l, h[i].root, h[i].type, h[i].bass);
        }
        free(h);
    }
    if (s->nsections) {
        Section *sec = xmalloc((size_t)s->nsections * sizeof *sec);
        memcpy(sec, s->sections, (size_t)s->nsections * sizeof *sec);
        qsort(sec, (size_t)s->nsections, sizeof *sec, cmp_section);
        for (i = 0; i < s->nsections; i++)
            buf_addf(b, "section %d %d %s\n", sec[i].bar, sec[i].bars, sec[i].name);
        free(sec);
    }
    for (i = 0; i < s->ntracks; i++) {
        const Track *t = &s->tracks[i];
        char v[64], pan[64], cut[64], reso[64], eq0[64], eq1[64], eq2[64], drive[64], del[64];
        char rev[64], width[64];
        fmt_num(v, sizeof v, t->volume, 9);
        buf_addf(b, "track %s 0 0 %s\n", v, t->name);
        fmt_num(pan, sizeof pan, t->pan, 9);
        fmt_num(cut, sizeof cut, t->cutoff, 9);
        fmt_num(reso, sizeof reso, t->reso, 9);
        fmt_num(eq0, sizeof eq0, t->eq[0], 9);
        fmt_num(eq1, sizeof eq1, t->eq[1], 9);
        fmt_num(eq2, sizeof eq2, t->eq[2], 9);
        fmt_num(drive, sizeof drive, t->drive, 9);
        fmt_num(del, sizeof del, t->delay, 9);
        fmt_num(rev, sizeof rev, t->reverb, 9);
        fmt_num(width, sizeof width, t->width, 9);
        buf_addf(b, "trackfx %s %d %s %s %s %s %s %s %s %s 0\n",
                 pan, t->filt, cut, reso, eq0, eq1, eq2, drive, del, rev);
        buf_addf(b, "trackdyn %s 0 -18 3 10 120 0\n", width);
    }
    for (i = 0; i < s->nsamples; i++) {
        const Sample *smp = &s->samples[i];
        const char *kind = smp->kind == K_GEN ? "gen" : smp->kind == K_CHORD ? "chord" : "beat";
        buf_addf(b, "sample %s %ld %s\n", kind, smp->frames, smp->name);
        if (smp->kind == K_GEN) {
            char beats[64], vol[64], atk[64], rel[64], a4[64], bpm[64];
            fmt_num(beats, sizeof beats, smp->beats, 17);
            fmt_num(vol, sizeof vol, smp->volume, 9);
            fmt_num(atk, sizeof atk, smp->attack, 9);
            fmt_num(rel, sizeof rel, smp->release, 9);
            fmt_num(a4, sizeof a4, s->a4, 9);
            fmt_num(bpm, sizeof bpm, s->bpm, 9);
            buf_addf(b, "gen %d %d %s %s %s %s %s %s\n", smp->wave, smp->note, beats,
                     vol, atk, rel, a4, bpm);
        } else if (smp->kind == K_CHORD) {
            char beats[64], vol[64], atk[64], rel[64], a4[64], bpm[64];
            fmt_num(beats, sizeof beats, smp->beats, 17);
            fmt_num(vol, sizeof vol, smp->volume, 9);
            fmt_num(atk, sizeof atk, smp->attack, 9);
            fmt_num(rel, sizeof rel, smp->release, 9);
            fmt_num(a4, sizeof a4, s->a4, 9);
            fmt_num(bpm, sizeof bpm, s->bpm, 9);
            buf_addf(b, "gen %d %d %s %s %s %s %s %s\n", smp->wave, smp->notes[0], beats,
                     vol, atk, rel, a4, bpm);
            buf_addf(b, "chord %d", smp->nnotes);
            for (j = 0; j < smp->nnotes; j++) buf_addf(b, " %d", smp->notes[j]);
            buf_addc(b, '\n');
        } else {
            char bpm[64], swing[64], kick[64], kd[64], snare[64], hd[64], od[64], vol[64];
            fmt_num(bpm, sizeof bpm, s->bpm, 9);
            fmt_num(swing, sizeof swing, smp->swing, 9);
            fmt_num(kick, sizeof kick, smp->kick_hz, 9);
            fmt_num(kd, sizeof kd, smp->kick_decay, 9);
            fmt_num(snare, sizeof snare, smp->snare_hz, 9);
            fmt_num(hd, sizeof hd, smp->hat_decay, 9);
            fmt_num(od, sizeof od, smp->open_decay, 9);
            fmt_num(vol, sizeof vol, smp->beat_volume, 9);
            buf_addf(b, "gen 0 0 0 0 0 0 0 %s\n", bpm);
            buf_addf(b, "beat %d %s %d %s %s %s %s %s %s %d\n", smp->steps, swing,
                     smp->swing8, kick, kd, snare, hd, od, vol, smp->mask);
            for (j = 0; j < 6; j++) buf_addf(b, "lane %d %s\n", j, smp->rows[j]);
        }
        buf_add(b, "end\n");
    }
    if (s->nclips) {
        Clip *c = xmalloc((size_t)s->nclips * sizeof *c);
        memcpy(c, s->clips, (size_t)s->nclips * sizeof *c);
        qsort(c, (size_t)s->nclips, sizeof *c, cmp_clip);
        for (i = 0; i < s->nclips; i++) {
            char gain[64];
            fmt_num(gain, sizeof gain, c[i].gain_db, 9);
            if (c[i].pattern)
                buf_addf(b, "clip %d %d %ld %ld %ld %s %ld %ld %d %d\n", c[i].sample,
                         c[i].track, c[i].start, c[i].off, c[i].length, gain,
                         c[i].fade_in, c[i].fade_out, c[i].pattern, c[i].root);
            else
                buf_addf(b, "clip %d %d %ld %ld %ld %s %ld %ld\n", c[i].sample,
                         c[i].track, c[i].start, c[i].off, c[i].length, gain,
                         c[i].fade_in, c[i].fade_out);
        }
        free(c);
    }
    if (s->nnotes) {
        Note *n = xmalloc((size_t)s->nnotes * sizeof *n);
        memcpy(n, s->notes, (size_t)s->nnotes * sizeof *n);
        qsort(n, (size_t)s->nnotes, sizeof *n, cmp_note);
        for (i = 0; i < s->nnotes; i++) {
            char vel[64];
            fmt_num(vel, sizeof vel, n[i].vel, 9);
            buf_addf(b, "note %d %d %ld %ld %s\n", n[i].pattern, n[i].note,
                     n[i].start, n[i].length, vel);
        }
        free(n);
    }
}

static int write_file(const char *path, const char *data, size_t len)
{
    FILE *f = fopen(path, "wb");
    if (!f) {
        fprintf(stderr, "tdaw-random: can't write %s: %s\n", path, strerror(errno));
        return -1;
    }
    if (fwrite(data, 1, len, f) != len) {
        int e = errno;
        fclose(f);
        fprintf(stderr, "tdaw-random: can't write %s: %s\n", path, strerror(e));
        return -1;
    }
    if (fclose(f) != 0) {
        fprintf(stderr, "tdaw-random: can't write %s: %s\n", path, strerror(errno));
        return -1;
    }
    return 0;
}

static int save_song(const Song *s, const char *path)
{
    Buf b;
    int rc;
    memset(&b, 0, sizeof b);
    write_song(s, &b);
    rc = write_file(path, b.s, b.len);
    free(b.s);
    return rc;
}

/* --------------------------------------------------------------- playback */

static char *find_in_path(const char *name)
{
    const char *path = getenv("PATH");
    const char *p;
    if (strchr(name, '/')) return access(name, X_OK) == 0 ? xstrdup(name) : NULL;
    if (!path || !*path) path = "/usr/local/bin:/usr/bin:/bin";
    p = path;
    for (;;) {
        const char *end = strchr(p, ':');
        size_t len = end ? (size_t)(end - p) : strlen(p);
        if (len == 0) {
            if (access(name, X_OK) == 0) return xstrdup(name);
        } else if (len < (size_t)PATH_BUF) {
            size_t need = len + 1 + strlen(name) + 1;
            char *cand = xmalloc(need);
            snprintf(cand, need, "%.*s/%s", (int)len, p, name);
            if (access(cand, X_OK) == 0) return cand;
            free(cand);
        }
        if (!end) break;
        p = end + 1;
    }
    return NULL;
}

static char *find_tinydaw(const char *argv0)
{
    const char *env = getenv("TINYDAW");
    char *found = NULL;
    if (env && *env) found = find_in_path(env);
    if (!found) {
        char exe[PATH_MAX];
        ssize_t n = readlink("/proc/self/exe", exe, sizeof exe - 1);
        if (n > 0) {
            char *slash;
            exe[n] = 0;
            slash = strrchr(exe, '/');
            if (slash) {
                size_t need;
                *slash = 0;
                need = strlen(exe) + 1 + strlen("tinydaw") + 1;
                found = xmalloc(need);
                snprintf(found, need, "%s/tinydaw", exe);
                if (access(found, X_OK) != 0) {
                    free(found);
                    found = NULL;
                }
            }
        } else if (strchr(argv0, '/')) {
            char *copy = xstrdup(argv0);
            char *slash = strrchr(copy, '/');
            if (slash) {
                size_t need;
                *slash = 0;
                need = strlen(copy) + 1 + strlen("tinydaw") + 1;
                found = xmalloc(need);
                snprintf(found, need, "%s/tinydaw", copy);
                if (access(found, X_OK) != 0) {
                    free(found);
                    found = NULL;
                }
            }
            free(copy);
        }
    }
    if (!found) found = find_in_path("tinydaw");
    if (!found)
        fputs("tdaw-random: tinydaw not found (set TINYDAW, or put tinydaw on PATH)\n", stderr);
    return found;
}

typedef struct {
    const char *name;
    const char *args[4];
    int nargs;
} Player;

static const Player PLAYERS[] = {
    {"paplay", {NULL, NULL, NULL, NULL}, 0},
    {"pw-play", {NULL, NULL, NULL, NULL}, 0},
    {"aplay", {"-q", NULL, NULL, NULL}, 1},
    {"ffplay", {"-nodisp", "-autoexit", "-loglevel", "quiet"}, 0},
    {"mpv", {"--no-video", "--really-quiet", NULL, NULL}, 2},
};

static int run_program(const char *prog, char *const argv[], int quiet)
{
    pid_t pid = fork();
    int status;
    if (pid < 0) {
        fprintf(stderr, "tdaw-random: can't run %s: %s\n", prog, strerror(errno));
        return -1;
    }
    if (pid == 0) {
        if (quiet) {
            int fd = open("/dev/null", O_WRONLY);
            if (fd >= 0) {
                dup2(fd, STDOUT_FILENO);
                dup2(fd, STDERR_FILENO);
                close(fd);
            }
        }
        execv(prog, argv);
        fprintf(stderr, "tdaw-random: can't run %s: %s\n", prog, strerror(errno));
        _exit(127);
    }
    while (waitpid(pid, &status, 0) < 0) {
        if (errno == EINTR) continue;
        return -1;
    }
    if (WIFEXITED(status)) return WEXITSTATUS(status);
    return 128 + (WIFSIGNALED(status) ? WTERMSIG(status) : 0);
}

static char *find_player(int *which)
{
    int i;
    for (i = 0; i < (int)(sizeof PLAYERS / sizeof PLAYERS[0]); i++) {
        char *p = find_in_path(PLAYERS[i].name);
        if (p) {
            *which = i;
            return p;
        }
    }
    return NULL;
}

static int wav_seconds(const char *path, double *seconds)
{
    FILE *f = fopen(path, "rb");
    unsigned char head[12];
    unsigned long rate = 0, data = 0;
    int channels = 0, bits = 0;
    if (!f) return 0;
    if (fread(head, 1, 12, f) != 12 || memcmp(head, "RIFF", 4) || memcmp(head + 8, "WAVE", 4)) {
        fclose(f);
        return 0;
    }
    for (;;) {
        unsigned char h[8];
        unsigned long size;
        if (fread(h, 1, 8, f) != 8) break;
        size = (unsigned long)h[4] | ((unsigned long)h[5] << 8) |
               ((unsigned long)h[6] << 16) | ((unsigned long)h[7] << 24);
        if (!memcmp(h, "fmt ", 4)) {
            unsigned char fmt[16];
            if (size < 16 || fread(fmt, 1, 16, f) != 16) break;
            channels = fmt[2] | (fmt[3] << 8);
            rate = (unsigned long)fmt[4] | ((unsigned long)fmt[5] << 8) |
                   ((unsigned long)fmt[6] << 16) | ((unsigned long)fmt[7] << 24);
            bits = fmt[14] | (fmt[15] << 8);
            if (size > 16 && fseek(f, (long)(size - 16 + (size & 1)), SEEK_CUR) != 0) break;
        } else if (!memcmp(h, "data", 4)) {
            data = size;
            break;
        } else if (fseek(f, (long)(size + (size & 1)), SEEK_CUR) != 0) {
            break;
        }
    }
    fclose(f);
    if (!rate || !channels || !bits || !data) return 0;
    *seconds = (double)data / ((double)rate * channels * (bits / 8.0));
    return 1;
}

static int render_and_play(const char *tinydaw, const char *project, const char *wav,
                           int do_play, int show_wrote)
{
    char *argv[5];
    const char *base = strrchr(project, '/');
    int status;
    base = base ? base + 1 : project;
    fprintf(stderr, "rendering %s ...\n", base);
    argv[0] = (char *)tinydaw;
    argv[1] = (char *)project;
    argv[2] = (char *)"--export";
    argv[3] = (char *)wav;
    argv[4] = NULL;
    status = run_program(tinydaw, argv, 0);
    if (status != 0) {
        fprintf(stderr, "tdaw-random: tinydaw couldn't export %s (exit %d)\n", wav, status);
        return 1;
    }
    if (show_wrote) {
        double sec;
        if (wav_seconds(wav, &sec)) printf("wrote %s (%.1f s)\n", wav, sec);
        else printf("wrote %s\n", wav);
    }
    if (do_play) {
        int which = -1;
        char *player = find_player(&which);
        if (!player) {
            fprintf(stderr, "couldn't find an audio player; the render is at %s\n", wav);
            return 2;
        }
        {
            char *pargv[8];
            int n = 0, k;
            pargv[n++] = player;
            for (k = 0; k < PLAYERS[which].nargs; k++) pargv[n++] = (char *)PLAYERS[which].args[k];
            pargv[n++] = (char *)wav;
            pargv[n] = NULL;
            status = run_program(player, pargv, 1);
            if (status != 0) {
                fprintf(stderr, "tdaw-random: %s couldn't play %s\n", PLAYERS[which].name, wav);
                free(player);
                return 2;
            }
        }
        free(player);
    }
    return 0;
}

static char *temp_wav(void)
{
    const char *dir = getenv("TMPDIR");
    size_t need;
    char *path;
    int fd;
    if (!dir || !*dir) dir = "/tmp";
    need = strlen(dir) + strlen("/tdaw-XXXXXX.wav") + 1;
    path = xmalloc(need);
    if (snprintf(path, need, "%s/tdaw-XXXXXX.wav", dir) >= (int)need) {
        fputs("tdaw-random: temporary path is too long\n", stderr);
        free(path);
        return NULL;
    }
    fd = mkstemps(path, 4);
    if (fd < 0) {
        fprintf(stderr, "tdaw-random: can't make a temporary file: %s\n", strerror(errno));
        free(path);
        return NULL;
    }
    if (close(fd) != 0) {
        fprintf(stderr, "tdaw-random: can't close %s: %s\n", path, strerror(errno));
        unlink(path);
        free(path);
        return NULL;
    }
    return path;
}

static int play_project(const char *argv0, const char *project, const char *wav, int do_play)
{
    char *tinydaw, *tmp = NULL;
    int rc;
    if (access(project, R_OK) != 0) {
        fprintf(stderr, "tdaw-random: can't read %s: %s\n", project, strerror(errno));
        return 1;
    }
    tinydaw = find_tinydaw(argv0);
    if (!tinydaw) return 1;
    if (!wav) {
        tmp = temp_wav();
        if (!tmp) {
            free(tinydaw);
            return 1;
        }
        wav = tmp;
    }
    rc = render_and_play(tinydaw, project, wav, do_play, wav != tmp);
    if (tmp) {
        if (rc != 2) unlink(tmp);
        free(tmp);
    }
    free(tinydaw);
    return rc == 2 ? 0 : rc;
}

/* --------------------------------------------------------------- command line */

typedef struct {
    int have_seed;
    long long seed;
    const char *genre;
    long long bars;
    const char *out;
    long long bpm;
    int have_bpm;
    const char *key;
    const char *title;
    const char *wav;
    int play;
} GenOpts;

static const char *GEN_USAGE =
    "usage: tdaw-random [-h] [--seed SEED] [--genre STYLE] [--bars BARS]\n"
    "                   [--out FILE.tdaw] [--bpm BPM] [--key \"A minor\"]\n"
    "                   [--title TITLE] [--play] [--wav OUT.wav] [--version]\n";

static void gen_help(void)
{
    printf("%s"
           "\nMake a random tinydaw song.\n\n"
           "  -g, --genre STYLE   house, techno, trap, lofi, synthwave, chiptune,\n"
           "                      ambient, dnb, hiphop, disco or rock\n"
           "  -s, --seed N        repeat a song exactly\n"
           "  -b, --bars N        length in bars (8 to 256, a multiple of 4; default 32)\n"
           "  -o, --out FILE      where to write the project\n"
           "      --bpm N         tempo (default: the style's)\n"
           "      --key \"A minor\" key and scale\n"
           "      --title TEXT    song title\n"
           "      --play          render with tinydaw and play the WAV\n"
           "      --wav OUT.wav   render with tinydaw to OUT.wav (and play with --play)\n"
           "  -h, --help          this text\n"
           "      --version       print the version\n"
           "\nAlso: tdaw-random genres   list the styles\n"
           "      tdaw-random play FILE [--wav OUT.wav] [--no-play]\n",
           GEN_USAGE);
}

static int bad_usage(const char *msg)
{
    fputs(GEN_USAGE, stderr);
    fprintf(stderr, "tdaw-random: error: %s\n", msg);
    return 2;
}

static int parse_ll(const char *s, long long *v)
{
    char *end;
    long long x;
    errno = 0;
    x = strtoll(s, &end, 10);
    if (end == s || *end != 0 || errno == ERANGE) return -1;
    *v = x;
    return 0;
}

static int parse_gen(int argc, char **argv, GenOpts *o, int *help)
{
    int i;
    *help = 0;
    memset(o, 0, sizeof *o);
    o->bars = 32;
    for (i = 0; i < argc; i++) {
        const char *a = argv[i];
        const char *val = NULL, *eq;
        size_t nlen;
        if (!strcmp(a, "--")) {
            if (i + 1 < argc) return bad_usage("unrecognized arguments after --");
            break;
        }
        if (a[0] != '-' || !a[1]) return bad_usage("unrecognized arguments");
        if (!strcmp(a, "-h") || !strcmp(a, "--help")) {
            *help = 1;
            return 0;
        }
        if (!strcmp(a, "--version")) {
            printf("tdaw-random %s\n", VERSION);
            return 1;
        }
        if (a[1] == '-') {
            eq = strchr(a, '=');
            nlen = eq ? (size_t)(eq - a) : strlen(a);
            if (eq) val = eq + 1;
            if (nlen == 6 && !strncmp(a, "--seed", 6)) {
                if (!val) {
                    if (++i >= argc) return bad_usage("argument --seed: expected one argument");
                    val = argv[i];
                }
                if (parse_ll(val, &o->seed) < 0)
                    return bad_usage("argument --seed: invalid int value");
                o->have_seed = 1;
            } else if (nlen == 7 && !strncmp(a, "--genre", 7)) {
                if (!val) {
                    if (++i >= argc) return bad_usage("argument --genre: expected one argument");
                    val = argv[i];
                }
                o->genre = val;
            } else if (nlen == 6 && !strncmp(a, "--bars", 6)) {
                if (!val) {
                    if (++i >= argc) return bad_usage("argument --bars: expected one argument");
                    val = argv[i];
                }
                if (parse_ll(val, &o->bars) < 0)
                    return bad_usage("argument --bars: invalid int value");
            } else if (nlen == 5 && !strncmp(a, "--out", 5)) {
                if (!val) {
                    if (++i >= argc) return bad_usage("argument --out: expected one argument");
                    val = argv[i];
                }
                o->out = val;
            } else if (nlen == 5 && !strncmp(a, "--bpm", 5)) {
                if (!val) {
                    if (++i >= argc) return bad_usage("argument --bpm: expected one argument");
                    val = argv[i];
                }
                if (parse_ll(val, &o->bpm) < 0)
                    return bad_usage("argument --bpm: invalid int value");
                o->have_bpm = 1;
            } else if (nlen == 5 && !strncmp(a, "--key", 5)) {
                if (!val) {
                    if (++i >= argc) return bad_usage("argument --key: expected one argument");
                    val = argv[i];
                }
                o->key = val;
            } else if (nlen == 7 && !strncmp(a, "--title", 7)) {
                if (!val) {
                    if (++i >= argc) return bad_usage("argument --title: expected one argument");
                    val = argv[i];
                }
                o->title = val;
            } else if (nlen == 6 && !strncmp(a, "--play", 6) && !val) {
                o->play = 1;
            } else if (nlen == 5 && !strncmp(a, "--wav", 5)) {
                if (!val) {
                    if (++i >= argc) return bad_usage("argument --wav: expected one argument");
                    val = argv[i];
                }
                o->wav = val;
            } else {
                char msg[128];
                snprintf(msg, sizeof msg, "unrecognized arguments: %s", a);
                return bad_usage(msg);
            }
        } else {
            char opt = a[1];
            if (a[2]) val = a + 2;
            else {
                if (++i >= argc) {
                    char msg[64];
                    snprintf(msg, sizeof msg, "argument -%c: expected one argument", opt);
                    return bad_usage(msg);
                }
                val = argv[i];
            }
            if (opt == 's') {
                if (parse_ll(val, &o->seed) < 0)
                    return bad_usage("argument -s/--seed: invalid int value");
                o->have_seed = 1;
            } else if (opt == 'g') {
                o->genre = val;
            } else if (opt == 'b') {
                if (parse_ll(val, &o->bars) < 0)
                    return bad_usage("argument -b/--bars: invalid int value");
            } else if (opt == 'o') {
                o->out = val;
            } else {
                char msg[64];
                snprintf(msg, sizeof msg, "unrecognized arguments: %s", a);
                return bad_usage(msg);
            }
        }
    }
    return 0;
}

static char *slugify(const char *text)
{
    size_t n = strlen(text), i, j = 0;
    char *out = xmalloc(n + 1);
    int pending = 0;
    for (i = 0; i < n; i++) {
        int c = (unsigned char)text[i];
        if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
        if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')) {
            if (pending && j > 0) out[j++] = '-';
            pending = 0;
            out[j++] = (char)c;
        } else {
            pending = 1;
        }
    }
    out[j] = 0;
    if (j == 0) {
        free(out);
        return xstrdup("random-song");
    }
    return out;
}

static char *default_out(const char *title)
{
    char *slug = slugify(title);
    size_t need = strlen(slug) + 16;
    char *out = xmalloc(need);
    int k;
    if (snprintf(out, need, "%s.tdaw", slug) >= (int)need) internal_error("output name");
    for (k = 2; access(out, F_OK) == 0; k++) {
        need = strlen(slug) + 32;
        out = xrealloc(out, need);
        if (snprintf(out, need, "%s-%d.tdaw", slug, k) >= (int)need)
            internal_error("output name");
    }
    free(slug);
    return out;
}

static long long random_seed(void)
{
    struct timespec ts;
    uint64_t x;
    if (clock_gettime(CLOCK_REALTIME, &ts) != 0) {
        ts.tv_sec = time(NULL);
        ts.tv_nsec = 0;
    }
    x = (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
    x ^= (uint64_t)getpid() << 32;
    x ^= (uint64_t)(uintptr_t)&ts;
    return (long long)(splitmix64(x) & 0x3fffffffULL);
}

static void duration_text(double seconds, char *out, size_t n)
{
    long total = round_even(seconds);
    long m = total / 60, s = total % 60;
    int got = snprintf(out, n, "%ld:%02ld", m, s);
    if (got < 0 || (size_t)got >= n) internal_error("duration");
}

static int cmd_gen(const char *argv0, const GenOpts *o)
{
    long long seed = o->have_seed ? o->seed : random_seed();
    Composer c;
    Song song;
    char *out = NULL;
    int rc = 0;
    if (comp_init(&c, seed, o->genre, o->bars, o->bpm, o->have_bpm, o->key, o->title) < 0)
        return 1;
    compose(&c, &song);
    out = (o->out && *o->out) ? xstrdup(o->out) : default_out(song.title);
    if (save_song(&song, out) < 0) {
        rc = 1;
    } else {
        char dur[32], bpm[32];
        long end = 0;
        int i;
        char *abs;
        for (i = 0; i < song.nclips; i++) {
            long e = song.clips[i].start + song.clips[i].length;
            if (e > end) end = e;
        }
        duration_text((double)end / song.rate, dur, sizeof dur);
        if (snprintf(bpm, sizeof bpm, "%g", song.bpm) < 0) internal_error("tempo");
        printf("\"%s\"  %s  %s  %s bpm  %d bars  (%s)\n", song.title, c.genre->name,
               c.scale->name, bpm, c.bars, dur);
        abs = realpath(out, NULL);
        printf("wrote %s\n", abs ? abs : out);
        free(abs);
        printf("seed %lld   (again: --seed %lld)\n", seed, seed);
        if (!o->play && !(o->wav && *o->wav)) {
            printf("play it in tinydaw:  tinydaw %s\n", out);
            printf("or hear it here:     tdaw-random play %s\n", out);
        }
        if ((o->wav && *o->wav) || o->play) {
            char *tinydaw = find_tinydaw(argv0);
            if (!tinydaw) {
                rc = 1;
            } else if (o->wav && *o->wav) {
                rc = render_and_play(tinydaw, out, o->wav, o->play, 1);
            } else {
                char *tmp = temp_wav();
                if (!tmp) rc = 1;
                else {
                    rc = render_and_play(tinydaw, out, tmp, 1, 0);
                    if (rc != 2) unlink(tmp);
                    if (rc == 2) rc = 0;
                    free(tmp);
                }
            }
            free(tinydaw);
        }
    }
    song_free(&song);
    comp_free(&c);
    free(out);
    return rc;
}

static void print_genres(void)
{
    int i, j;
    printf("styles for tdaw-random:\n");
    for (i = 0; i < NGENRES; i++) {
        const Genre *g = &GENRES[i];
        char scales[256];
        size_t used = 0;
        scales[0] = 0;
        for (j = 0; j < g->nscales; j++) {
            int n = snprintf(scales + used, sizeof scales - used, "%s%s",
                             j ? ", " : "", g->scales[j]);
            if (n < 0 || (size_t)n >= sizeof scales - used) internal_error("genre scales");
            used += (size_t)n;
        }
        printf("  %-10s %3d-%3d bpm  %-22s %s\n", g->name, g->bpm_lo, g->bpm_hi, scales,
               !strcmp(g->chords, "stabs") ? "chord stabs" :
               !strcmp(g->chords, "pad") ? "pads" : "long pads");
    }
    printf("\nscales: ");
    {
        const char *names[32];
        int n = 0, a, b;
        for (a = 0; a < NSCALES; a++) names[n++] = SCALES[a].name;
        for (a = 0; a < n; a++)
            for (b = a + 1; b < n; b++)
                if (strcmp(names[b], names[a]) < 0) {
                    const char *t = names[a];
                    names[a] = names[b];
                    names[b] = t;
                }
        for (a = 0; a < n; a++) printf("%s%s", a ? ", " : "", names[a]);
    }
    printf("\n");
}

static int cmd_play(const char *argv0, int argc, char **argv)
{
    const char *project = NULL, *wav = NULL;
    int no_play = 0, i;
    for (i = 0; i < argc; i++) {
        const char *a = argv[i];
        if (!strcmp(a, "-h") || !strcmp(a, "--help")) {
            printf("usage: tdaw-random play FILE [--wav OUT.wav] [--no-play]\n\n"
                   "Render a .tdaw file with tinydaw and play the WAV.\n");
            return 0;
        }
        if (!strcmp(a, "--no-play")) {
            no_play = 1;
        } else if (!strncmp(a, "--wav=", 6)) {
            if (!a[6]) {
                fputs("usage: tdaw-random play FILE [--wav OUT.wav] [--no-play]\n", stderr);
                fputs("tdaw-random play: error: argument --wav: expected one argument\n", stderr);
                return 2;
            }
            wav = a + 6;
        } else if (!strcmp(a, "--wav")) {
            if (++i >= argc) {
                fputs("usage: tdaw-random play FILE [--wav OUT.wav] [--no-play]\n", stderr);
                fputs("tdaw-random play: error: argument --wav: expected one argument\n", stderr);
                return 2;
            }
            wav = argv[i];
        } else if (a[0] == '-' && a[1]) {
            fprintf(stderr, "usage: tdaw-random play FILE [--wav OUT.wav] [--no-play]\n");
            fprintf(stderr, "tdaw-random play: error: unrecognized arguments: %s\n", a);
            return 2;
        } else if (!project) {
            project = a;
        } else {
            fputs("usage: tdaw-random play FILE [--wav OUT.wav] [--no-play]\n", stderr);
            fputs("tdaw-random play: error: unrecognized arguments\n", stderr);
            return 2;
        }
    }
    if (!project) {
        fputs("usage: tdaw-random play FILE [--wav OUT.wav] [--no-play]\n", stderr);
        fputs("tdaw-random play: error: the following arguments are required: file\n", stderr);
        return 2;
    }
    if (wav && !*wav) wav = NULL;
    if (no_play && !wav) {
        fputs("usage: tdaw-random play FILE [--wav OUT.wav] [--no-play]\n", stderr);
        fputs("tdaw-random play: error: --no-play needs --wav OUT.wav "
              "(otherwise there is nothing to keep)\n", stderr);
        return 2;
    }
    return play_project(argv0, project, wav, !no_play);
}

int main(int argc, char **argv)
{
    if (argc > 1 && !strcmp(argv[1], "play"))
        return cmd_play(argv[0], argc - 2, argv + 2);
    if (argc > 1 && !strcmp(argv[1], "genres")) {
        print_genres();
        return 0;
    }
    if (argc > 1 && !strcmp(argv[1], "gui")) {
        fputs("tdaw-random: gui is not in this build (the Python tdaw-random has the deck)\n", stderr);
        return 1;
    }
    {
        GenOpts o;
        int help = 0, parsed;
        int start = (argc > 1 && !strcmp(argv[1], "gen")) ? 2 : 1;
        parsed = parse_gen(argc - start, argv + start, &o, &help);
        if (parsed == 1) return 0;
        if (parsed != 0) return parsed;
        if (help) {
            gen_help();
            return 0;
        }
        return cmd_gen(argv[0], &o);
    }
}
