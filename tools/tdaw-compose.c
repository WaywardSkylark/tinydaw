/* SPDX-License-Identifier: MIT
 * The styles, drum feels and composer for the C tdaw-random.
 */

#define _XOPEN_SOURCE 700
#define _DEFAULT_SOURCE

#include "tdaw-random.h"

#include <ctype.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_PLAN 64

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

#define MAX_PROGS 8

typedef struct {
    const char *name;
    int bpm_lo, bpm_hi;
    const char *scales[4];
    int nscales;
    const char *drums, *basses[3], *chords;
    double arp, lead, pad, seventh;
    double swing_lo, swing_hi;
    int swing8;
    int nprogs;
    int progs[MAX_PROGS][4];
    int prog_len[MAX_PROGS];
    /* each song picks its bass, lead, arp and pad wave from these (-1 ends a list) */
    int waves[4][3];
    int arp_rates[2];
    double stab_gain, reverb, delay, drive, filter_cut;
} Genre;

enum { R_BASS, R_LEAD, R_ARP, R_PAD };

/* The eleven styles, alphabetical so "random style" and "genres" agree.
 * Progressions are scale degrees from 0; a song takes one, and a Break another. */
static const Genre GENRES[] = {
    {"ambient", 60, 76, {"major", "dorian", "lydian", "minor"}, 4, "ambient", {"long", "drone", "walk"}, "sustain",
     0.4, 0.18, 0.95, 0.7, 0.0, 0.0, 0, 8,
     {{0, 3}, {0, 5}, {0, 4, 5, 3}, {0, 3, 5}, {0, 1}, {3, 0}, {0, 2, 3}, {5, 3, 0}},
     {2, 2, 4, 3, 2, 2, 3, 3},
     {{W_SINE, W_TRI, -1}, {W_SINE, W_TRI, -1}, {W_TRI, W_SINE, -1}, {W_SAW, W_TRI, W_SINE}},
     {4, 8}, -6.0, 0.70, 0.12, 0.00, 2200},
    {"chiptune", 140, 168, {"major", "minor"}, 2, "chiptune", {"octave", "gallop", "pulse"}, "stabs",
     0.9, 0.65, 0.3, 0.15, 0.0, 0.02, 0, 8,
     {{0, 4, 5, 3}, {0, 3, 4, 4}, {0, 4, 5, 5}, {0, 3, 0, 4}, {5, 3, 0, 4}, {0, 2, 3, 4},
      {0, 0, 3, 4}, {0, 5, 1, 4}},
     {4, 4, 4, 4, 4, 4, 4, 4},
     {{W_SQUARE, W_TRI, -1}, {W_SQUARE, W_TRI, -1}, {W_SQUARE, W_TRI, -1}, {W_TRI, W_SQUARE, -1}},
     {16, 8}, -5.0, 0.18, 0.18, 0.00, 9000},
    {"disco", 112, 124, {"major", "minor", "dorian"}, 3, "disco", {"octave", "walk", "offbeat"}, "stabs",
     0.8, 0.4, 0.45, 0.6, 0.0, 0.04, 0, 7,
     {{0, 4, 5, 3}, {0, 5, 3, 4}, {0, 4, 1, 5}, {1, 4, 0, 0}, {0, 3, 1, 4}, {5, 1, 4, 0},
      {0, 6, 3, 0}},
     {4, 4, 4, 4, 4, 4, 4},
     {{W_SAW, W_SQUARE, -1}, {W_SAW, W_SQUARE, -1}, {W_SAW, W_SQUARE, -1}, {W_SAW, W_SQUARE, -1}},
     {8, 16}, -3.0, 0.28, 0.15, 0.05, 5200},
    {"dnb", 170, 176, {"minor", "dorian"}, 2, "dnb", {"sub", "syncop", "rolling"}, "pad",
     0.5, 0.4, 0.65, 0.5, 0.0, 0.03, 0, 7,
     {{0, 5, 2, 6}, {0, 3, 5, 2}, {0, 5, 3, 6}, {0, 6, 5, 6}, {0, 2, 5, 4}, {5, 6, 0, 0},
      {0, 3, 6, 2}},
     {4, 4, 4, 4, 4, 4, 4},
     {{W_SINE, W_TRI, W_SAW}, {W_SQUARE, W_SAW, -1}, {W_SAW, W_TRI, -1}, {W_SAW, W_TRI, -1}},
     {8, 16}, -4.0, 0.40, 0.20, 0.10, 3600},
    {"hiphop", 84, 98, {"minor", "dorian"}, 2, "hiphop", {"funk", "sub", "walk"}, "pad",
     0.25, 0.35, 0.7, 0.7, 0.08, 0.16, 1, 8,
     {{0, 3, 5, 4}, {1, 4, 0, 5}, {0, 5, 3, 2}, {0, 6, 5, 4}, {3, 4, 0, 0}, {0, 2, 3, 1},
      {5, 4, 3, 4}, {0, 0, 5, 6}},
     {4, 4, 4, 4, 4, 4, 4, 4},
     {{W_SINE, W_TRI, -1}, {W_TRI, W_SINE, W_SQUARE}, {W_SINE, W_TRI, -1}, {W_TRI, W_SAW, -1}},
     {8, 4}, -4.0, 0.30, 0.08, 0.05, 3000},
    {"house", 118, 127, {"minor", "dorian"}, 2, "house", {"pulse", "offbeat", "octave"}, "stabs",
     0.85, 0.45, 0.4, 0.45, 0.0, 0.05, 0, 8,
     {{0, 5, 2, 6}, {0, 3, 5, 2}, {0, 5, 2, 4}, {0, 6, 5, 6}, {0, 3, 0, 3}, {1, 4, 0, 0},
      {0, 2, 5, 3}, {3, 4, 2, 5}},
     {4, 4, 4, 4, 4, 4, 4, 4},
     {{W_SAW, W_SQUARE, W_SINE}, {W_SQUARE, W_SAW, -1}, {W_SQUARE, W_SAW, -1}, {W_SAW, W_SQUARE, -1}},
     {8, 16}, -3.0, 0.30, 0.16, 0.00, 5200},
    {"lofi", 70, 86, {"major", "minor", "dorian"}, 3, "lofi", {"long", "walk", "funk"}, "pad",
     0.3, 0.35, 0.8, 0.8, 0.10, 0.18, 1, 8,
     {{0, 5, 3, 4}, {1, 4, 0, 5}, {3, 2, 1, 0}, {1, 4, 2, 5}, {0, 2, 3, 4}, {5, 1, 4, 0},
      {3, 4, 0, 5}, {0, 3, 2, 5}},
     {4, 4, 4, 4, 4, 4, 4, 4},
     {{W_TRI, W_SINE, -1}, {W_TRI, W_SINE, -1}, {W_SINE, W_TRI, -1}, {W_TRI, W_SAW, -1}},
     {8, 4}, -4.0, 0.42, 0.10, 0.04, 2600},
    {"rock", 100, 132, {"major", "minor", "mixolydian"}, 3, "rock", {"pulse", "gallop", "octave"}, "pad",
     0.2, 0.6, 0.55, 0.2, 0.0, 0.02, 0, 7,
     {{0, 4, 5, 3}, {0, 3, 4, 4}, {0, 6, 3, 0}, {0, 3, 0, 4}, {5, 3, 0, 4}, {0, 2, 3, 3},
      {0, 6, 5, 4}},
     {4, 4, 4, 4, 4, 4, 4},
     {{W_SAW, W_SQUARE, -1}, {W_SAW, W_SQUARE, -1}, {W_SQUARE, W_SAW, -1}, {W_SAW, W_SQUARE, -1}},
     {8, 4}, -3.0, 0.25, 0.10, 0.15, 6000},
    {"synthwave", 96, 114, {"minor", "major", "dorian"}, 3, "synthwave", {"octave", "gallop", "pulse"}, "pad",
     0.85, 0.55, 0.75, 0.45, 0.0, 0.03, 0, 8,
     {{0, 5, 2, 6}, {0, 3, 5, 4}, {5, 3, 0, 4}, {0, 6, 5, 6}, {3, 4, 5, 5}, {0, 2, 5, 6},
      {5, 4, 3, 4}, {0, 4, 3, 6}},
     {4, 4, 4, 4, 4, 4, 4, 4},
     {{W_SAW, W_SQUARE, -1}, {W_SAW, W_SQUARE, -1}, {W_SQUARE, W_SAW, -1}, {W_SAW, W_TRI, -1}},
     {16, 8}, -3.0, 0.50, 0.20, 0.06, 4800},
    {"techno", 126, 140, {"minor", "phrygian", "dorian"}, 3, "techno", {"pulse", "offbeat", "rolling"}, "stabs",
     0.9, 0.22, 0.55, 0.25, 0.0, 0.03, 0, 8,
     {{0, 5, 0, 6}, {0, 3, 0, 5}, {0, 5, 6, 4}, {0, 0, 6, 6}, {0, 1, 0, 6}, {0, 3, 6, 0},
      {0, 2, 0, 5}, {0, 0, 3, 3}},
     {4, 4, 4, 4, 4, 4, 4, 4},
     {{W_SAW, W_SQUARE, W_SINE}, {W_SQUARE, W_SAW, -1}, {W_SAW, W_SQUARE, -1}, {W_SAW, W_SQUARE, -1}},
     {16, 8}, -4.0, 0.35, 0.22, 0.08, 4200},
    {"trap", 132, 148, {"minor", "harmonic minor"}, 2, "trap", {"sub", "syncop", "long"}, "pad",
     0.35, 0.5, 0.7, 0.7, 0.0, 0.04, 0, 8,
     {{0, 5, 2, 3}, {0, 1, 0, 5}, {0, 3, 4, 5}, {5, 6, 0, 0}, {0, 6, 0, 4}, {0, 6, 3, 4},
      {0, 0, 5, 4}, {3, 2, 0, 4}},
     {4, 4, 4, 4, 4, 4, 4, 4},
     {{W_SINE, W_TRI, -1}, {W_SQUARE, W_TRI, W_SAW}, {W_TRI, W_SINE, -1}, {W_SAW, W_TRI, -1}},
     {8, 16}, -3.0, 0.28, 0.14, 0.05, 3800},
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
    int wave;
    double attack, release;
} Tone;

/* A note of the lead's motif: where it falls from the motif's start, and how
 * many scale steps above or below the chord's root it sits. */
typedef struct {
    double beat, len;
    int step;
} MotifNote;

typedef struct Composer {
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
    /* what this song picked from its style (choose_song) */
    int shape;
    int prog[4], proglen, brk[4], brklen;
    Tone tone[4];
    double cut_mul, rev_mul, del_mul, drive_mul, lead_pan, arp_pan, chord_pan;
    const char *bass_pat;
    int arp_rate, arp_dir, has_lead;
    int ghost_kick;
    double kick_mul, snare_mul, hat_mul;
    MotifNote motif[16], tail[8];
    int nmotif, ntail, motif_bars;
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
    char note[8], lookup[8], name[64];
    size_t i, n;
    int r;
    while (is_space((unsigned char)*p)) p++;
    if (!(*p >= 'A' && *p <= 'G') && !(*p >= 'a' && *p <= 'g')) goto bad;
    note[0] = *p++;
    n = 1;
    if (*p == '#' || *p == 'b') note[n++] = *p++;
    note[n] = 0;
    for (i = 0; i <= n; i++) lookup[i] = (char)toupper((unsigned char)note[i]);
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
    r = key_note(lookup);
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

/* Three arrangements for each length; c->shape picks one. */
static void make_plan(Composer *c)
{
    int bars = c->bars, shape = c->shape;
    c->nplan = 0;
    if (bars < 16) {
        int edge = bars == 8 ? 2 : 4;
        if (shape == 0) {
            plan_add(c, "Intro", edge, 0);
            plan_add(c, "Drop", bars - 2 * edge, 3);
            plan_add(c, "Outro", edge, 0);
        } else if (shape == 1) {
            plan_add(c, "Intro", 4, 0);
            plan_add(c, "Drop", bars - 4, 3);
        } else {
            plan_add(c, "Drop", bars - 4, 3);
            plan_add(c, "Outro", 4, 0);
        }
    } else if (bars < 32) {
        int rest = bars - 8, half = rest / 2;
        if (half < 4) half = 4;
        plan_add(c, "Intro", 4, 0);
        if (shape == 0) {
            plan_add(c, "Groove", half, 1);
            plan_add(c, "Drop", rest - half, 3);
        } else if (shape == 1) {
            plan_add(c, "Drop", half, 3);
            plan_add(c, "Final", rest - half, 3);
        } else {
            plan_add(c, "Drop", rest, 3);
        }
        plan_add(c, "Outro", 4, 0);
    } else {
        int extra = bars - 32, k = 2;
        plan_add(c, "Intro", 4, 0);
        if (shape == 0) {
            plan_add(c, "Groove", 8, 1);
            plan_add(c, "Drop", 8, 3);
            plan_add(c, "Break", 4, 0);
        } else if (shape == 1) {
            plan_add(c, "Drop", 8, 3);
            plan_add(c, "Break", 4, 0);
            plan_add(c, "Groove", 8, 1);
        } else {
            plan_add(c, "Groove", 4, 1);
            plan_add(c, "Drop", 8, 3);
            plan_add(c, "Break", 8, 0);
        }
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

void comp_free(Composer *c)
{
    if (!c) return;
    free(c->title);
    free(c);
}

Composer *comp_new(long long seed, const char *genre, long long bars, long long bpm,
                   int have_bpm, const char *key, const char *title)
{
    Composer *c = xmalloc(sizeof *c);
    if (comp_init(c, seed, genre, bars, bpm, have_bpm, key, title) < 0) {
        free(c);
        return NULL;
    }
    return c;
}

const char *comp_genre_name(const Composer *c) { return c->genre->name; }
const char *comp_scale_name(const Composer *c) { return c->scale->name; }
int comp_bars(const Composer *c) { return c->bars; }

static void make_chords(Composer *c, BarChord *bar_chord)
{
    const Genre *p = c->genre;
    int i, s, k;
    int bar0 = 0;
    int prev[4], nprev = 0;
    for (i = 0; i < c->nplan; i++) {
        const PlanSection *sec = &c->plan[i];
        int is_break = strncmp(sec->name, "Break", 5) == 0;
        const int *prog = is_break ? c->brk : c->prog;
        int proglen = is_break ? c->brklen : c->proglen;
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

static void note_add(NoteIn **notes, int *n, int *cap, int note, double start,
                     double len, double vel)
{
    NoteIn *p;
    *notes = grow(*notes, cap, *n + 1, sizeof **notes);
    p = &(*notes)[*n];
    p->note = note;
    p->start = start;
    p->len = len;
    p->vel = vel;
    (*n)++;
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

static int pick_wave(Rng *rng, const int *waves)
{
    int n = 0;
    while (n < 3 && waves[n] >= 0) n++;
    return waves[rng_below(rng, (uint32_t)n)];
}

/* One bar of the lead's motif from AT, a walk in scale steps from FROM; with
 * HOME its last note goes back to the chord's root. */
static int motif_bar(Rng *rng, MotifNote *out, double at, int from, int home)
{
    static const double durs[] = {0.5, 0.5, 1.0, 1.0, 1.5};
    static const int move[] = {-2, -1, -1, 0, 0, 1, 1, 2};
    double beat = 0.0;
    int n = 0, step = from;
    while (beat < 4.0) {
        int strong = fabs(fmod(beat, 2.0)) < 1e-9;
        int first = at == 0.0 && beat == 0.0;
        double dur;
        if (!first && rng_double(rng) > (strong ? 0.60 : 0.34)) {
            beat += 0.5;
            continue;
        }
        dur = rng_pick_double(rng, durs, 5);
        if (dur > 4.0 - beat) dur = 4.0 - beat;
        if (!first) step += rng_pick_int(rng, move, 8);
        if (step < -4) step = -4;
        if (step > 5) step = 5;
        out[n].beat = at + beat;
        out[n].len = dur;
        out[n].step = step;
        n++;
        beat += dur;
    }
    if (home && n) out[n - 1].step = 0;
    return n;
}

/* Everything a song takes from its style's palette, drawn once so the same
 * seed still writes the same bytes. */
static void choose_song(Composer *c)
{
    static const double env[4][3][2] = {
        {{3.0, 40.0}, {1.0, 25.0}, {8.0, 90.0}},     /* bass */
        {{4.0, 90.0}, {2.0, 45.0}, {15.0, 220.0}},   /* lead */
        {{3.0, 50.0}, {1.0, 30.0}, {5.0, 110.0}},    /* arp */
        {{3.0, 60.0}, {1.0, 35.0}, {6.0, 120.0}},    /* chord stabs; pads scale by it */
    };
    static const double mul[] = {0.7, 1.0, 1.4};
    static const double pans[] = {0.16, -0.16, 0.3};
    static const int ghosts[] = {-1, 7, 10, 14};
    static const double kicks[] = {0.85, 1.0, 1.2}, snares[] = {0.92, 1.0, 1.08},
                        hats[] = {0.8, 1.0, 1.25};
    const Genre *p = c->genre;
    Rng *rng = &c->rng;
    int i, which, nb = 0;
    double limit = p->lead + 0.25;
    c->shape = (int)rng_below(rng, 3);
    which = (int)rng_below(rng, (uint32_t)p->nprogs);
    c->proglen = p->prog_len[which];
    for (i = 0; i < c->proglen; i++) c->prog[i] = p->progs[which][i];
    if (c->proglen > 1 && rng_double(rng) < 0.25) {
        int cut = (int)rng_below(rng, (uint32_t)(c->proglen - 1)) + 1;
        int tmp[4];
        for (i = 0; i < c->proglen; i++) tmp[i] = c->prog[(cut + i) % c->proglen];
        memcpy(c->prog, tmp, sizeof tmp);
    }
    if (p->nprogs > 1) which = (which + 1 + (int)rng_below(rng, (uint32_t)(p->nprogs - 1))) % p->nprogs;
    c->brklen = p->prog_len[which];
    for (i = 0; i < c->brklen; i++) c->brk[i] = p->progs[which][i];
    for (i = 0; i < 4; i++) {
        int e = (int)rng_below(rng, 3);
        c->tone[i].wave = pick_wave(rng, p->waves[i]);
        c->tone[i].attack = env[i][e][0];
        c->tone[i].release = env[i][e][1];
    }
    c->cut_mul = rng_pick_double(rng, mul, 3);
    c->rev_mul = rng_pick_double(rng, mul, 3);
    c->del_mul = rng_pick_double(rng, mul, 3);
    c->drive_mul = rng_pick_double(rng, mul, 3);
    c->lead_pan = rng_pick_double(rng, pans, 3);
    c->arp_pan = -0.28 * (c->lead_pan < 0 ? -1.0 : 1.0) * (rng_double(rng) < 0.5 ? 1.0 : -1.0);
    c->chord_pan = c->lead_pan > 0 ? -0.12 : 0.12;
    while (nb < 3 && p->basses[nb]) nb++;
    c->bass_pat = p->basses[rng_below(rng, (uint32_t)nb)];
    c->arp_rate = p->arp_rates[rng_below(rng, 2)];
    c->arp_dir = (int)rng_below(rng, 3);
    c->has_lead = rng_double(rng) < (limit > 1.0 ? 1.0 : limit);
    c->ghost_kick = rng_pick_int(rng, ghosts, 4);
    c->kick_mul = rng_pick_double(rng, kicks, 3);
    c->snare_mul = rng_pick_double(rng, snares, 3);
    c->hat_mul = rng_pick_double(rng, hats, 3);
    c->motif_bars = rng_double(rng) < 0.5 ? 1 : 2;
    c->nmotif = motif_bar(rng, c->motif, 0.0, 0, 0);
    if (c->motif_bars == 2)
        c->nmotif += motif_bar(rng, c->motif + c->nmotif, 4.0, c->motif[c->nmotif - 1].step, 0);
    c->ntail = motif_bar(rng, c->tail, 0.0, 0, 1);
}

static void make_bass(Composer *c, const BarChord *bar_chord, int track)
{
    const Tone *t = &c->tone[R_BASS];
    const char *pat = c->bass_pat;
    Rng *rng = &c->rng;
    NoteIn *notes = NULL;
    int nnotes = 0, cap = 0, i;
    char name[64];
    int base, root_note;
    snprintf(name, sizeof name, "Bass %s", wave_name(t->wave));
    base = add_gen(c->song, name, t->wave, fold_pc(c->key_root, 33, 45), 4.0, 0.5,
                   t->attack, t->release);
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
            if (!strcmp(pat, "pulse")) {
                for (st = 0; st < 16; st += 2) {
                    int n;
                    if (rng_double(rng) < (sec->energy < 3 ? 0.10 : 0.04)) continue;
                    if ((st == 6 || st == 14) && rng_double(rng) < 0.45) n = octv;
                    else if (st == 10 && rng_double(rng) < 0.3) n = fifth;
                    else n = root;
                    note_add(&notes, &nnotes, &cap, n, at + st * 0.25, 0.2, st % 4 == 0 ? 0.78 : 0.62);
                }
            } else if (!strcmp(pat, "octave")) {
                for (st = 0; st < 16; st += 2) {
                    int n = (st == 0 || st == 4 || st == 8 || st == 12) ? octv : root;
                    note_add(&notes, &nnotes, &cap, n, at + st * 0.25, 0.2, st % 4 == 0 ? 0.8 : 0.62);
                }
            } else if (!strcmp(pat, "offbeat")) {
                for (st = 2; st < 16; st += 4)
                    note_add(&notes, &nnotes, &cap, st == 14 && rng_double(rng) < 0.3 ? octv : root,
                             at + st * 0.25, 0.22, 0.76);
            } else if (!strcmp(pat, "gallop")) {
                for (st = 0; st < 16; st++) {
                    if (st % 4 == 1) continue;
                    note_add(&notes, &nnotes, &cap, st == 14 && rng_double(rng) < 0.4 ? octv : root,
                             at + st * 0.25, 0.15, st % 4 == 0 ? 0.8 : 0.6);
                }
            } else if (!strcmp(pat, "rolling")) {
                for (st = 0; st < 16; st++) {
                    if (st % 4 == 0) continue;
                    note_add(&notes, &nnotes, &cap, root, at + st * 0.25, 0.12, st % 2 ? 0.58 : 0.7);
                }
            } else if (!strcmp(pat, "walk")) {
                /* root, fifth, octave, then a half step under the next bar's root */
                const BarChord *next = b + 1 < sec->bars ? ch + 1 : NULL;
                int lead_in = next && next->valid ? fold_pc(next->root, 34, 46) - 1 : fifth;
                note_add(&notes, &nnotes, &cap, root, at, 0.9, 0.8);
                note_add(&notes, &nnotes, &cap, fifth, at + 1.0, 0.9, 0.62);
                note_add(&notes, &nnotes, &cap, octv, at + 2.0, 0.9, 0.66);
                note_add(&notes, &nnotes, &cap, lead_in, at + 3.0, 0.9, 0.6);
            } else if (!strcmp(pat, "funk")) {
                static const int step[6] = {0, 3, 6, 10, 11, 14};
                static const double len[6] = {0.4, 0.2, 0.3, 0.45, 0.2, 0.2};
                static const int idx[6] = {0, 0, 1, 2, 0, 0};
                int q;
                for (q = 0; q < 6; q++) {
                    int n;
                    if (rng_double(rng) < 0.12) continue;
                    n = idx[q] == 0 ? root : idx[q] == 1 ? fifth : octv;
                    note_add(&notes, &nnotes, &cap, n, at + step[q] * 0.25, len[q], idx[q] == 0 ? 0.8 : 0.62);
                }
            } else if (!strcmp(pat, "sub")) {
                note_add(&notes, &nnotes, &cap, root, at, sec->energy < 3 ? 2.2 : 1.4, 0.9);
                if (rng_double(rng) < 0.75) {
                    note_add(&notes, &nnotes, &cap, root, at + 2.5, 1.3, 0.7);
                }
            } else if (!strcmp(pat, "syncop")) {
                note_add(&notes, &nnotes, &cap, root, at, 1.0, 0.9);
                note_add(&notes, &nnotes, &cap, root, at + 1.5, 0.5, 0.7);
                note_add(&notes, &nnotes, &cap, rng_double(rng) < 0.5 ? fifth : octv, at + 2.75, 0.6, 0.72);
                note_add(&notes, &nnotes, &cap, root, at + 3.5, 0.4, 0.62);
            } else if (!strcmp(pat, "drone")) {
                note_add(&notes, &nnotes, &cap, root, at, 3.9, 0.7);
                note_add(&notes, &nnotes, &cap, octv, at, 3.9, 0.35);
            } else if (!strcmp(pat, "long")) {
                note_add(&notes, &nnotes, &cap, root, at, 3.4, 0.8);
                if (rng_double(rng) < 0.45) {
                    note_add(&notes, &nnotes, &cap, fifth, at + 2.75, 1.0, 0.55);
                }
            } else {
                internal_error("unknown bass pattern");
            }
        }
        if (nnotes)
            add_note_clip(c->song, base, track, sec->start * 4.0, sec->bars * 4.0,
                          notes, nnotes, root_note);
    }
    free(notes);
}

/* The note STEPS scale steps above (or below) FROM. */
static int scale_step(const Composer *c, int from, int steps)
{
    int mask = 0, s, n = from;
    for (s = 0; s < c->scale->nsteps; s++) mask |= 1 << mod12(c->key_root + c->scale->steps[s]);
    while (steps > 0) {
        n++;
        if (mask & (1 << mod12(n))) steps--;
    }
    while (steps < 0) {
        n--;
        if (mask & (1 << mod12(n))) steps++;
    }
    return n;
}

/* The lead: the song's motif, played from each chord's root in phrases of four
 * turns: the motif, its answer (upside down), the motif, and the motif with its
 * last bar changed.  Every Drop and Final plays it, so they share a tune. */
static void make_lead(Composer *c, const BarChord *bar_chord, int track)
{
    const Tone *t = &c->tone[R_LEAD];
    NoteIn *notes = NULL;
    int nnotes = 0, cap = 0, i, s, spcs = 0;
    int mb = c->motif_bars;
    char name[64];
    int base;
    snprintf(name, sizeof name, "Lead %s", wave_name(t->wave));
    base = add_gen(c->song, name, t->wave, 72, 2.0, 0.28, t->attack, t->release);
    for (s = 0; s < c->scale->nsteps; s++) spcs |= 1 << mod12(c->key_root + c->scale->steps[s]);
    for (i = 0; i < c->nplan && c->has_lead; i++) {
        const PlanSection *sec = &c->plan[i];
        int u;
        if (sec->energy < 2 || (strncmp(sec->name, "Drop", 4) != 0 &&
                                strncmp(sec->name, "Final", 5) != 0))
            continue;
        nnotes = 0;
        for (u = 0; u * mb < sec->bars; u++) {
            const BarChord *first = &bar_chord[sec->start + u * mb];
            int turn = u % 4, anchor, k, n;
            MotifNote play[24];
            if (!first->valid) continue;
            anchor = fold_pc(first->root, 67, 78);
            n = 0;
            for (k = 0; k < c->nmotif; k++) {
                if (turn == 3 && c->motif[k].beat >= (mb - 1) * 4.0) break;
                play[n] = c->motif[k];
                if (turn == 1) play[n].step = -play[n].step;
                n++;
            }
            if (turn == 3)
                for (k = 0; k < c->ntail; k++) {
                    play[n] = c->tail[k];
                    play[n].beat += (mb - 1) * 4.0;
                    n++;
                }
            for (k = 0; k < n; k++) {
                int bar = u * mb + (int)(play[k].beat / 4.0);
                double beat = fmod(play[k].beat, 4.0);
                int strong = fabs(fmod(beat, 2.0)) < 1e-9;
                const BarChord *ch = &bar_chord[sec->start + bar];
                int pitch;
                if (bar >= sec->bars || !ch->valid) continue;
                pitch = scale_step(c, anchor, play[k].step);
                /* strong beats land on the triad, without the seventh some bars add */
                pitch = nearest_in(strong ? pc_mask(ch->root, ch->iv, 2) : spcs, pitch, 64, 86);
                note_add(&notes, &nnotes, &cap, pitch, bar * 4.0 + beat, play[k].len,
                         strong ? 0.9 : 0.7);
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
    const Tone *t = &c->tone[R_ARP];
    Rng *rng = &c->rng;
    NoteIn *notes = NULL;
    int nnotes = 0, cap = 0, i;
    double step = 4.0 / c->arp_rate;
    char name[64];
    int base;
    snprintf(name, sizeof name, "Arp %s", wave_name(t->wave));
    base = add_gen(c->song, name, t->wave, 72, 0.5, 0.2, t->attack, t->release);
    for (i = 0; i < c->nplan; i++) {
        const PlanSection *sec = &c->plan[i];
        int b;
        if (sec->energy < 2 || rng_double(rng) > p->arp) continue;
        nnotes = 0;
        for (b = 0; b < sec->bars; b++) {
            const BarChord *ch = &bar_chord[sec->start + b];
            int pool[32], npool = 0, n, idx;
            if (!ch->valid) continue;
            {
                int mask = pc_mask(ch->root, ch->iv, ch->niv);
                for (n = 60; n <= 84; n++)
                    if (mask & (1 << (n % 12))) pool[npool++] = n;
            }
            if (npool == 0) continue;
            for (idx = 0; idx < c->arp_rate; idx++) {
                int at;
                if (c->arp_dir == 0) at = idx % npool;
                else if (c->arp_dir == 1) at = npool - 1 - (idx % npool);
                else {
                    int seqlen = npool + (npool - 2 > 0 ? npool - 2 : 0);
                    int q = idx % seqlen;
                    at = q < npool ? q : npool - 1 - (q - npool + 1);
                }
                if (rng_double(rng) < 0.08) continue;
                note_add(&notes, &nnotes, &cap, pool[at], b * 4.0 + idx * step, step * 0.8,
                         0.55 + 0.12 * (idx % 2 == 0));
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
    const Tone *pad = &c->tone[R_PAD];
    double scale = pad->release / 60.0;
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
                    sample = add_chord(c->song, label, ch->notes, ch->nnotes, pad->wave,
                                       0.5, 0.30, pad->attack, pad->release);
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
                    sample = add_chord(c->song, label, ch->notes, ch->nnotes, pad->wave,
                                       beats, 0.30, (beats >= 8.0 ? 200.0 : 70.0) * scale,
                                       (beats >= 8.0 ? 400.0 : 220.0) * scale);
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

void compose(Composer *c, Song *song)
{
    const Genre *p = c->genre;
    BarChord *bar_chord;
    BeatCache *cache = NULL;
    int ncache = 0, cache_cap = 0;
    int i, t_drums, t_bass, t_chords, t_lead, t_arp;
    c->song = song;
    choose_song(c);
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
        double cut = p->filter_cut * c->cut_mul, drive = p->drive * c->drive_mul;
        double reverb = p->reverb * c->rev_mul, delay = p->delay * c->del_mul;
        t_drums = add_track(song, "Drums", 0.72, 0.0, 0, 1200.0, 0.2,
                            clampd(drive * 0.4, 0.0, 0.2), 0.0, 0.02, eq, 1.0);
        t_bass = add_track(song, "Bass", 0.5, 0.0, 1,
                           clampd(cut * 0.55, 400.0, 6000.0), 0.12,
                           clampd(drive, 0.0, 0.3), 0.0, 0.0, eq, 1.0);
        t_chords = add_track(song, "Chords", 0.34, c->chord_pan, 1,
                             clampd(cut, 1200.0, 9000.0), 0.16, 0.0, 0.06,
                             clampd(reverb * 0.8, 0.0, 0.8), eq, 1.0);
        t_lead = add_track(song, "Lead", 0.27, c->lead_pan, 0, 1200.0, 0.2, 0.0,
                           clampd(delay, 0.0, 0.6), clampd(reverb * 0.5, 0.0, 0.5),
                           eq, 1.0);
        t_arp = add_track(song, "Arp", 0.20, c->arp_pan, 1,
                          clampd(cut * 0.8, 1000.0, 9000.0), 0.1, 0.0,
                          clampd(delay * 1.2, 0.0, 0.7),
                          clampd(reverb * 0.5, 0.0, 0.5), eq, 1.0);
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
        /* this song's kit and its ghost kick */
        feel.kick_decay *= c->kick_mul;
        feel.snare_hz *= c->snare_mul;
        feel.hat_decay *= c->hat_mul;
        if (c->ghost_kick >= 0 && sec->energy >= 2 && memchr(rows[0], 'x', 16) &&
            rows[0][c->ghost_kick] == '.')
            rows[0][c->ghost_kick] = 'o';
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


void print_genres(void)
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
