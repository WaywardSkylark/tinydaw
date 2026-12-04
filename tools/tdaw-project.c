/* SPDX-License-Identifier: MIT
 * Project songs: sounds, clips and notes in memory, and the .tdaw writer.
 */

#define _XOPEN_SOURCE 700
#define _DEFAULT_SOURCE

#include "tdaw-random.h"

#include <errno.h>
#include <limits.h>
#include <math.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------------ memory */

void out_of_memory(void)
{
    fputs("tdaw-random: out of memory\n", stderr);
    exit(1);
}

void internal_error(const char *what)
{
    fprintf(stderr, "tdaw-random: internal error: %s\n", what);
    exit(1);
}

void copy_name(char *dst, size_t n, const char *src)
{
    int got = snprintf(dst, n, "%s", src);
    if (got < 0 || (size_t)got >= n) internal_error("name does not fit");
}

void *xmalloc(size_t n)
{
    void *p = malloc(n ? n : 1);
    if (!p) out_of_memory();
    return p;
}

void *xrealloc(void *p, size_t n)
{
    void *q = realloc(p, n ? n : 1);
    if (!q) out_of_memory();
    return q;
}

char *xstrdup(const char *s)
{
    size_t n = strlen(s) + 1;
    char *p = xmalloc(n);
    memcpy(p, s, n);
    return p;
}

void *grow(void *p, int *cap, int need, size_t size)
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

/* ---------------------------------------------------------------- numbers */

/* Python's int(round(x)): ties go to the even neighbour. */
long round_even(double x)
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
    if (prec == 9 && v == 0.0) v = 0.0;   /* -0.0 prints as "-0" otherwise */
    got = prec == 9 ? snprintf(out, n, "%.9g", v) : snprintf(out, n, "%.17g", v);
    if (got < 0 || (size_t)got >= n) internal_error("number does not fit");
}

double clampd(double v, double lo, double hi)
{
    return v < lo ? lo : v > hi ? hi : v;
}

int mod12(int n)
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

static void buf_add_num(Buf *b, double v, int prec)
{
    char num[64];
    fmt_num(num, sizeof num, v, prec);
    buf_add(b, num);
}

static void buf_add_num_sep(Buf *b, double v, int prec)
{
    buf_addc(b, ' ');
    buf_add_num(b, v, prec);
}

static long song_frames(const Song *s, double beats)
{
    long n = (long)(beats * 60.0 / s->bpm * s->rate);
    return n < 16 ? 16 : n;
}

static long song_bframe(const Song *s, double beats)
{
    return round_even(beats * 60.0 / s->bpm * s->rate);
}

void song_init(Song *s, const char *title, double bpm, const char *genre,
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

int add_gen(Song *s, const char *name, int wave, int note, double beats,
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

int add_chord(Song *s, const char *name, const int *notes, int nnotes, int wave,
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

int add_beat(Song *s, const char *name, char rows[6][17], double swing, int swing8,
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

int add_track(Song *s, const char *name, double volume, double pan, int filt,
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

void add_clip(Song *s, int sample, int track, double at, int has_beats, double beats,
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

int add_note_clip(Song *s, int sample, int track, double at, double beats,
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

void add_section(Song *s, int bar, int bars, const char *name)
{
    Section sec;
    sec.bar = bar;
    sec.bars = bars;
    sec.name = xstrdup(name);
    s->sections = grow(s->sections, &s->sections_cap, s->nsections + 1, sizeof *s->sections);
    s->sections[s->nsections++] = sec;
}

void add_harmony(Song *s, double at, double len, int root, int type, int bass)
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

void song_free(Song *s)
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
    int i, j;
    buf_add(b, "tinydaw-project 1\n");
    buf_addf(b, "saved-by tdaw-random %s\n", VERSION);
    buf_add(b, "title ");
    for (i = 0; s->title[i]; i++) buf_addc(b, s->title[i] == '\n' ? ' ' : s->title[i]);
    buf_addc(b, '\n');
    buf_addf(b, "rate %d\n", s->rate);
    buf_add(b, "bpm "); buf_add_num(b, s->bpm, 17); buf_addc(b, '\n');
    buf_add(b, "a4 "); buf_add_num(b, s->a4, 17); buf_addc(b, '\n');
    buf_add(b, "master "); buf_add_num(b, 0.8, 9); buf_addc(b, '\n');
    buf_add(b, "loop 0 0 0\n");
    buf_add(b, "playhead 0\n");
    buf_add(b, "instrument -1 60 0\n");
    buf_addf(b, "key %d %d\n", s->key_root, s->key_scale);
    buf_add(b, "fx 4");
    buf_add_num_sep(b, 0.30, 9);
    buf_add_num_sep(b, 0.45, 9);
    buf_add_num_sep(b, 0.70, 9);
    buf_add(b, " 0");
    buf_add_num_sep(b, 0.60, 9);
    buf_add_num_sep(b, 0.45, 9);
    buf_add_num_sep(b, 0.55, 9);
    buf_add(b, " -1");
    buf_add_num_sep(b, 180.0, 9);
    buf_add_num_sep(b, 2.0, 9);
    buf_addc(b, '\n');
    buf_add(b, "dynamics 1 -16 2.5 15 180 3 1 -1\n");
    buf_addf(b, "tags generated, random, %s\n", s->genre);

    if (s->nharmony) {
        Harmony *h = xmalloc((size_t)s->nharmony * sizeof *h);
        memcpy(h, s->harmony, (size_t)s->nharmony * sizeof *h);
        qsort(h, (size_t)s->nharmony, sizeof *h, cmp_harmony);
        for (i = 0; i < s->nharmony; i++) {
            buf_add(b, "harmony");
            buf_add_num_sep(b, h[i].at, 9);
            buf_add_num_sep(b, h[i].len, 9);
            buf_addf(b, " %d %d %d\n", h[i].root, h[i].type, h[i].bass);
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
        buf_add(b, "track");
        buf_add_num_sep(b, t->volume, 9);
        buf_addf(b, " 0 0 %s\n", t->name);
        buf_add(b, "trackfx");
        buf_add_num_sep(b, t->pan, 9);
        buf_addf(b, " %d", t->filt);
        buf_add_num_sep(b, t->cutoff, 9);
        buf_add_num_sep(b, t->reso, 9);
        buf_add_num_sep(b, t->eq[0], 9);
        buf_add_num_sep(b, t->eq[1], 9);
        buf_add_num_sep(b, t->eq[2], 9);
        buf_add_num_sep(b, t->drive, 9);
        buf_add_num_sep(b, t->delay, 9);
        buf_add_num_sep(b, t->reverb, 9);
        buf_add(b, " 0\n");
        buf_add(b, "trackdyn");
        buf_add_num_sep(b, t->width, 9);
        buf_add(b, " 0 -18 3 10 120 0\n");
    }
    for (i = 0; i < s->nsamples; i++) {
        const Sample *smp = &s->samples[i];
        const char *kind = smp->kind == K_GEN ? "gen" : smp->kind == K_CHORD ? "chord" : "beat";
        buf_addf(b, "sample %s %ld %s\n", kind, smp->frames, smp->name);
        if (smp->kind == K_GEN || smp->kind == K_CHORD) {
            buf_addf(b, "gen %d %d", smp->wave,
                     smp->kind == K_CHORD ? smp->notes[0] : smp->note);
            buf_add_num_sep(b, smp->beats, 17);
            buf_add_num_sep(b, smp->volume, 9);
            buf_add_num_sep(b, smp->attack, 9);
            buf_add_num_sep(b, smp->release, 9);
            buf_add_num_sep(b, s->a4, 9);
            buf_add_num_sep(b, s->bpm, 9);
            buf_addc(b, '\n');
            if (smp->kind == K_CHORD) {
                buf_addf(b, "chord %d", smp->nnotes);
                for (j = 0; j < smp->nnotes; j++) buf_addf(b, " %d", smp->notes[j]);
                buf_addc(b, '\n');
            }
        } else {
            buf_add(b, "gen 0 0 0 0 0 0 0");
            buf_add_num_sep(b, s->bpm, 9);
            buf_addc(b, '\n');
            buf_addf(b, "beat %d", smp->steps);
            buf_add_num_sep(b, smp->swing, 9);
            buf_addf(b, " %d", smp->swing8);
            buf_add_num_sep(b, smp->kick_hz, 9);
            buf_add_num_sep(b, smp->kick_decay, 9);
            buf_add_num_sep(b, smp->snare_hz, 9);
            buf_add_num_sep(b, smp->hat_decay, 9);
            buf_add_num_sep(b, smp->open_decay, 9);
            buf_add_num_sep(b, smp->beat_volume, 9);
            buf_addf(b, " %d\n", smp->mask);
            for (j = 0; j < 6; j++) buf_addf(b, "lane %d %s\n", j, smp->rows[j]);
        }
        buf_add(b, "end\n");
    }
    if (s->nclips) {
        Clip *c = xmalloc((size_t)s->nclips * sizeof *c);
        memcpy(c, s->clips, (size_t)s->nclips * sizeof *c);
        qsort(c, (size_t)s->nclips, sizeof *c, cmp_clip);
        for (i = 0; i < s->nclips; i++) {
            buf_addf(b, "clip %d %d %ld %ld %ld", c[i].sample, c[i].track, c[i].start,
                     c[i].off, c[i].length);
            buf_add_num_sep(b, c[i].gain_db, 9);
            buf_addf(b, " %ld %ld", c[i].fade_in, c[i].fade_out);
            if (c[i].pattern) buf_addf(b, " %d %d", c[i].pattern, c[i].root);
            buf_addc(b, '\n');
        }
        free(c);
    }
    if (s->nnotes) {
        Note *n = xmalloc((size_t)s->nnotes * sizeof *n);
        memcpy(n, s->notes, (size_t)s->nnotes * sizeof *n);
        qsort(n, (size_t)s->nnotes, sizeof *n, cmp_note);
        for (i = 0; i < s->nnotes; i++) {
            buf_addf(b, "note %d %d %ld %ld ", n[i].pattern, n[i].note,
                     n[i].start, n[i].length);
            buf_add_num(b, n[i].vel, 9);
            buf_addc(b, '\n');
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

int save_song(const Song *s, const char *path)
{
    Buf b;
    int rc;
    memset(&b, 0, sizeof b);
    write_song(s, &b);
    rc = write_file(path, b.s, b.len);
    free(b.s);
    return rc;
}
