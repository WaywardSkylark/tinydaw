/* SPDX-License-Identifier: MIT */
#include "tuning.h"
/* tinydaw: SoundFont 2 and basic SFZ instruments. Loaded on the main thread, played by the mixer
 * from an immutable instrument object; the audio callback never allocates. */
#ifndef SF_H
#define SF_H

#include <stddef.h>
#include "daw.h"

typedef struct {
    float *data;                 /* interleaved, 1 or 2 channels */
    long frames;
    int channels, rate;
} SfSample;

typedef struct {
    int sample, sample_r;        /* -1 for mono */
    int lokey, hikey, lovel, hivel;
    int root;                    /* pitch key centre */
    double tune;                 /* cents */
    double scale;                /* scaleTuning: cents per semitone, normally 100 */
    double gain;                 /* linear */
    double pan;                  /* -1..1 */
    long start, end, loop_start, loop_end;
    int loop;                    /* 0 none, 1 continuous, 2 loop until release */
    int group;                   /* exclusive class / off_by */
    int one_shot;
    /* amplitude envelope, seconds and linear sustain */
    double attack, hold, decay, sustain, release;
} SfZone;

typedef struct SfInstrument {
    char name[128];
    int kind;                    /* 1 SF2, 2 SFZ */
    SfSample *samples;
    int nsamples;
    SfZone *zones;
    int nzones;
    int unsupported;             /* SFZ opcodes ignored */
} SfInstrument;

typedef struct { char name[64]; int bank, program; } SfPreset;

SfInstrument *sf2_load(const char *path, int bank, int program, char *err, size_t errn);
SfInstrument *sfz_load(const char *path, char *err, size_t errn);
int sf2_presets(const char *path, SfPreset *out, int max, char *err, size_t errn);
void sf_free(SfInstrument *s);
const char *sf_name(const SfInstrument *s);
SfInstrument *sf_get(const char *path, int kind, int bank, int program, char *err, size_t errn);
void sf_track_load(Track *t, char *err, size_t errn);
void sf_track_reload(Project *p);
int sf_track_set(Project *p, int track, const char *path, int kind, int bank, int program, char *err, size_t errn);

/* ---- playback ---- */
#define SF_VOICES 64
#define SF_EVENTS 512

typedef struct {
    int frame, note, vel, on;
} SfEvent;

typedef struct {
    const SfInstrument *inst;
    int zone, note, active, released, group;
    double pos, step, age, env;
    double attack, hold, decay, sustain, release;
    int loop;
    long end;
    double gl, gr;
    int age_order;
} SfVoice;

typedef struct {
    SfVoice v[SF_VOICES];
    SfEvent ev[SF_EVENTS];
    int nev;
    long next;
    unsigned age;
    SfVoice tail;                /* a stolen voice's short fade-out */
    int tail_on;
    const SfInstrument *inst;   /* the instrument the block's events play */
    const struct Project *p;    /* the song tuning */
} SfTrack;

void sf_track_init(SfTrack *t);
void sf_track_clear(SfTrack *t);             /* release everything, quietly */
void sf_track_event(SfTrack *t, int frame, int note, int vel, int on);
void sf_track_note(SfTrack *t, const SfInstrument *s, int note, int vel, int on);
void sf_track_render(SfTrack *t, float *out, int n, double gain);
int sf_track_active(const SfTrack *t);

#endif
