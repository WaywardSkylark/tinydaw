/* SPDX-License-Identifier: MIT
 * Shared declarations for the C tdaw-random generator.
 */
#ifndef TDAW_RANDOM_H
#define TDAW_RANDOM_H

#include <stddef.h>

#define VERSION "1.0"
#define RATE 48000
#define A4 440.0
#define MAX_BARS 256
#define MAX_VOICES 4

enum { W_SINE = 0, W_SQUARE, W_SAW, W_TRI, W_NOISE, W_KICK, W_SNARE, W_HAT };
enum { K_GEN, K_CHORD, K_BEAT };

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

typedef struct {
    double kick_decay, snare_hz, hat_decay, open_decay, volume;
} Feel;

typedef struct {
    int note;
    double start, len, vel;
} NoteIn;

void copy_name(char *dst, size_t n, const char *src);
void out_of_memory(void);
void internal_error(const char *what);
void *xmalloc(size_t n);
void *xrealloc(void *p, size_t n);
char *xstrdup(const char *s);
void *grow(void *p, int *cap, int need, size_t size);
long round_even(double x);
double clampd(double v, double lo, double hi);
int mod12(int n);

void song_init(Song *s, const char *title, double bpm, const char *genre,
               int key_root, int key_scale);
int add_gen(Song *s, const char *name, int wave, int note, double beats,
            double volume, double attack, double release);
int add_chord(Song *s, const char *name, const int *notes, int nnotes, int wave,
              double beats, double volume, double attack, double release);
int add_beat(Song *s, const char *name, char rows[6][17], double swing, int swing8,
             const Feel *feel);
int add_track(Song *s, const char *name, double volume, double pan, int filt,
              double cutoff, double reso, double drive, double delay, double reverb,
              const double eq[3], double width);
void add_clip(Song *s, int sample, int track, double at, int has_beats, double beats,
              double gain_db, double fade_in, double fade_out);
int add_note_clip(Song *s, int sample, int track, double at, double beats,
                  const NoteIn *in, int nnotes, int root);
void add_section(Song *s, int bar, int bars, const char *name);
void add_harmony(Song *s, double at, double len, int root, int type, int bass);
void song_free(Song *s);
int save_song(const Song *s, const char *path);

typedef struct Composer Composer;

Composer *comp_new(long long seed, const char *genre, long long bars, long long bpm,
                   int have_bpm, const char *key, const char *title);
void comp_free(Composer *c);
void compose(Composer *c, Song *song);
const char *comp_genre_name(const Composer *c);
const char *comp_scale_name(const Composer *c);
int comp_bars(const Composer *c);
void print_genres(void);

#endif
