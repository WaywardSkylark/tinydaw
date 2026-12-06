/* SPDX-License-Identifier: MIT */
/* How much of one core the live Synth's voices cost: 16 voices of every preset at 48 kHz.
 *
 * Method: each voice gets its own note (a chromatic run from C3), the preset's patch, and a
 * block-by-block "live" update of the knobs. Four seconds of audio are rendered per preset and
 * the processor time is divided by four seconds: that share is the percentage of one core.
 * Pure voice DSP (no track effects, no master), as the audio callback runs it.
 *
 * Run it with `make bench-synth`. The machine matters; the report should name it. */
#include "daw.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

_Atomic int g_rate = 48000;
int sample_add(Project *p, const char *name, float *data, long frames)
{
    (void)p;
    (void)name;
    (void)data;
    (void)frames;
    return -1;
}

#define BLK 256

static double run_preset(int preset, double seconds)
{
    SynthSound s;
    synth_from_preset(&s, preset);
    SynthPatch q;
    synth_sound_patch(&s, &q);
    SynthVoice v[SYNTH_VOICES];
    for (int i = 0; i < SYNTH_VOICES; i++) {
        int note = 48 + i % 12;
        synth_voice_init(&v[i], &q, 440.0 * pow(2.0, (note - 69) / 12.0), 2.0, note, 1.0f, 1);
        v[i].gain0 = v[i].gain1 = 0.03;
    }
    long total = (long)(seconds * SR);
    float buf[2 * BLK];
    clock_t t0 = clock();
    for (long pos = 0; pos < total; pos += BLK) {
        int n = (int)(total - pos < BLK ? total - pos : BLK);
        memset(buf, 0, sizeof(float) * 2 * n);
        for (int i = 0; i < SYNTH_VOICES; i++) {
            if (!v[i].active) {                 /* a release finished: start it again */
                int note = 48 + i % 12;
                synth_voice_init(&v[i], &q, 440.0 * pow(2.0, (note - 69) / 12.0), 2.0, note, 1.0f, 1);
                v[i].gain0 = v[i].gain1 = 0.03;
            }
            synth_voice_update(&v[i], &q, 0.03);
            synth_voice_render(&v[i], buf, n, 1);
        }
    }
    return ((double)(clock() - t0) / CLOCKS_PER_SEC) / seconds * 100.0;
}

int main(int argc, char **argv)
{
    synth_init();
    double secs = argc > 1 ? atof(argv[1]) : 4.0;
    double heaviest = -1;
    int which = 0;
    for (int i = 0; i < NSYNTH_PRESETS; i++) {
        double cpu = run_preset(i, secs);
        if (cpu > 1) printf("%6.2f%%  %s\n", cpu, SYNTH_PRESETS[i].name);
        if (cpu > heaviest) {
            heaviest = cpu;
            which = i;
        }
    }
    printf("heaviest: %s, %.2f%% of one core (%d voices, %g kHz, live path)\n", SYNTH_PRESETS[which].name,
           heaviest, SYNTH_VOICES, SR / 1000.0);
    return 0;
}
