/* SPDX-License-Identifier: MIT */
#include "tuning.h"
/* tinydaw: the Generator's synth and its genre presets.
 *
 * One voice: up to seven detuned copies of a main oscillator, a second oscillator a set interval
 * away, a sub-octave sine and noise, through a resonant filter with its own envelope and LFO, then
 * saturation, an ADSR and optional bit/rate crushing. Pitch can fall from above (808s, kicks,
 * zaps) or sweep over the sound (risers). The result is normalised, so presets don't need level
 * matching and the Volume control means what it says.
 *
 * The five friendly controls (brightness, softness, thickness, grit, wobble) bend a preset's
 * patch rather than replace it: at 0.5 each one leaves the preset exactly as designed. */
#include "daw.h"

static double synth_bpm = 120;   /* the song tempo for synced LFOs; set outside the callback */
void synth_set_bpm(double bpm) { if (bpm > 0) synth_bpm = bpm; }


#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define PI 3.14159265358979323846
const double SYNTH_LFO_DIVS[LFO_DIVS] = {0.25, 0.5, 1, 2, 4, 8, 16};   /* 1/16 note .. 4 bars */
const char *const SYNTH_LFO_DIV_NAMES[LFO_DIVS] = {"1/16", "1/8", "1/4", "1/2", "1 bar", "2 bars", "4 bars"};

#define SIN_BITS 12
#define SIN_N (1 << SIN_BITS)
static double sin_table[SIN_N + 1];
static int sin_ready;

/* The live path can use a table for its sines (the offline render keeps libm's, bit for bit). 4096
 * points with linear interpolation: about 3e-7 of a full scale. */
void synth_init(void)
{
    if (sin_ready) return;
    for (int i = 0; i <= SIN_N; i++) sin_table[i] = sin(2 * PI * i / SIN_N);
    sin_ready = 1;
}

static double fast_sin01(double cycles)     /* cycles already in [0, 1) */
{
    double x = cycles * SIN_N;
    int i = (int)x;
    double f = x - i;
    return sin_table[i] + (sin_table[i + 1] - sin_table[i]) * f;
}

static double fast_sin(double cycles)
{
    cycles -= floor(cycles);
    return fast_sin01(cycles);
}

/* tan(x) from the same table, for the live filter: x is below pi/2 here (cutoff is clamped). */
static double fast_tan(double x)
{
    double p = x / (2 * PI);
    return fast_sin01(p) / fast_sin01(p + 0.25);
}

/* A [7/6] Padé tanh for the live path: no libm call, and tanh(-x) = -tanh(x). */
static double fast_tanh(double x)
{
    if (x > 4) return 1;
    if (x < -4) return -1;
    double x2 = x * x;
    double n = x * (135135 + x2 * (17325 + x2 * (378 + x2)));
    double d = 135135 + x2 * (62370 + x2 * (3150 + x2 * 28));
    return n / d;
}

const char *const SYNTH_GENRES[] = {"House", "Techno", "Hip-hop", "Trap", "Lo-fi", "Drum & bass", "Dubstep",
                                    "Synthwave", "Pop", "R&B", "Ambient", "Chiptune"};
const int NSYNTH_GENRES = (int)(sizeof SYNTH_GENRES / sizeof SYNTH_GENRES[0]);
const char *const SYNTH_KINDS[] = {"Bass", "Lead", "Pad", "Keys", "Pluck", "Vocals", "Drums", "FX"};
const int NSYNTH_KINDS = (int)(sizeof SYNTH_KINDS / sizeof SYNTH_KINDS[0]);
const char *const MACRO_NAMES[MACROS][3] = {
    {"Brightness", "dark", "bright"}, {"Softness", "snappy", "smooth"}, {"Thickness", "thin", "fat"},
    {"Grit", "clean", "dirty"},       {"Wobble", "still", "wobbly"}};

#define PRESET(nm, ge, ki, ab, nt, sec, ...) {nm, ge, ki, ab, {__VA_ARGS__}, nt, sec}

const SynthPreset SYNTH_PRESETS[] = {
    /* ---- House */
    PRESET("Deep bass", "House", "Bass", "Warm, round low end that bounces under the kick", 36, 0.6, .trim = 1.30843,
           .wave = SW_SINE, .wave2 = SW_TRI, .semi2 = 12, .mix2 = 0.22, .sub = 0.15, .voices = 2,
           .detune = 5, .width = 0.2, .filter = SF_LOW, .cutoff = 450, .reso = 0.15, .fenv = 1.2,
           .fdecay = 0.22, .attack = 0.004, .decay = 0.32, .sustain = 0.55, .release = 0.08, .drive = 0.18,
           .lfo = {{.target = LFO_TARGET_CUTOFF, .shape = LFO_SHAPE_TRI, .sync = 1, .div = 2,
                    .retrigger = 1, .depth = 0.18, .fade = 0.04}, {0}},
           .modenv = {.target = LFO_TARGET_CUTOFF, .attack = 0.004, .decay = 0.12, .sustain = 0.1,
                      .release = 0.08, .amount = 0.8}),
    PRESET("Piano stab", "House", "Keys", "Bright, percussive piano for house chords", 60, 1.4, .trim = 1.32587,
           .wave = SW_SINE, .wave2 = SW_SINE, .semi2 = 12, .mix2 = 0.22, .fm = 1.7, .fm_ratio = 1,
           .fm_decay = 0.45, .noise = 0.05, .noise_decay = 0.004, .voices = 2, .detune = 3, .width = 0.35,
           .filter = SF_LOW, .cutoff = 5200, .reso = 0.1, .fenv = 0.6, .fdecay = 0.3, .attack = 0.002,
           .decay = 1.0, .sustain = 0.12, .release = 0.3, .drive = 0.015,
           .modenv = {.target = LFO_TARGET_CUTOFF, .attack = 0.002, .decay = 0.25, .sustain = 0.1,
                      .release = 0.2, .amount = 0.6}),
    PRESET("Chord stab", "House", "Pluck", "Short, wide synth hit that cuts through", 60, 0.5, .trim = 1.2582,
           .wave = SW_SAW, .wave2 = SW_SQUARE, .semi2 = 12, .mix2 = 0.18, .voices = 6, .detune = 20,
           .width = 0.9, .filter = SF_LOW, .cutoff = 1800, .reso = 0.3, .fenv = 2.2, .fdecay = 0.12,
           .attack = 0.001, .decay = 0.1, .sustain = 0, .release = 0.08, .drive = 0.24,
           .modenv = {.target = LFO_TARGET_CUTOFF, .attack = 0.001, .decay = 0.08, .sustain = 0,
                      .release = 0.1, .amount = 1.0}),
    PRESET("Floor kick", "House", "Drums", "Punchy dance kick with a short click on top", 33, 0.45, .trim = 1.14683,
           .wave = SW_SINE, .wave2 = SW_SINE, .semi2 = -12, .mix2 = 0.12, .fm = 0.8, .fm_ratio = 2.5,
           .fm_decay = 0.006, .pitch_drop = 36, .pitch_time = 0.032, .noise = 0.15, .noise_decay = 0.004,
           .filter = SF_LOW, .cutoff = 4200, .reso = 0.15, .fenv = 0.8, .fdecay = 0.03, .attack = 0,
           .decay = 0.3, .sustain = 0, .release = 0.04, .drive = 0.12),
    PRESET("Open hat", "House", "Drums", "Airy off-beat hi-hat", 60, 0.35, .trim = 1.04833,
           .noosc = 1, .noise = 1, .noise_decay = 0.3, .filter = SF_HIGH, .cutoff = 6500, .reso = 0.28,
           .fenv = 0.7, .fdecay = 0.05, .attack = 0, .decay = 0.28, .sustain = 0, .release = 0.05),

    /* ---- Techno */
    PRESET("Acid line", "Techno", "Bass", "Squelchy bass: turn up brightness to scream", 36,
           0.45, .trim = 1.00058, .wave = SW_SAW, .wave2 = SW_SQUARE, .semi2 = -12, .mix2 = 0.15, .sub = 0.1,
           .filter = SF_LOW, .cutoff = 360, .reso = 0.9, .fenv = 3.2, .fdecay = 0.2, .attack = 0.002,
           .decay = 0.25, .sustain = 0.45, .release = 0.05, .drive = 0.4,
           .lfo = {{.target = LFO_TARGET_CUTOFF, .shape = LFO_SHAPE_TRI, .sync = 1, .div = 0,
                    .retrigger = 1, .depth = 0.35, .fade = 0.03}, {0}},
           .modenv = {.target = LFO_TARGET_CUTOFF, .attack = 0.002, .decay = 0.1, .sustain = 0.1,
                      .release = 0.06, .amount = 1.2}),
    PRESET("Rumble", "Techno", "Bass", "Dark, distorted rumble to fill out the kick", 33, 0.8, .trim = 0.959401,
           .wave = SW_SINE, .wave2 = SW_SAW, .semi2 = -12, .mix2 = 0.3, .noise = 0.08, .noise_decay = 0.18,
           .filter = SF_LOW, .cutoff = 200, .reso = 0.35, .fenv = 0.8, .fdecay = 0.3, .attack = 0.004,
           .decay = 0.55, .sustain = 0.3, .release = 0.3, .drive = 0.55,
           .lfo = {{.target = LFO_TARGET_CUTOFF, .shape = LFO_SHAPE_SINE, .sync = 1, .div = 2,
                    .retrigger = 1, .depth = 0.22, .fade = 0.1}, {0}},
           .modenv = {.target = LFO_TARGET_CUTOFF, .attack = 0.01, .decay = 0.25, .sustain = 0.3,
                      .release = 0.2, .amount = 0.6}),
    PRESET("Hypnotic stab", "Techno", "Pluck", "Hollow, repeating stab for looping hooks", 48, 0.35, .trim = 1.04052,
           .wave = SW_SQUARE, .pw = 0.28, .wave2 = SW_SQUARE, .semi2 = 7, .mix2 = 0.22, .voices = 3,
           .detune = 9, .width = 0.65, .filter = SF_LOW, .cutoff = 900, .reso = 0.7, .fenv = 2.6,
           .fdecay = 0.1, .attack = 0.001, .decay = 0.2, .sustain = 0, .release = 0.1, .drive = 0.21,
           .lfo = {{.target = LFO_TARGET_CUTOFF, .shape = LFO_SHAPE_TRI, .sync = 1, .div = 1,
                    .retrigger = 1, .depth = 0.4, .fade = 0.02},
                   {.target = LFO_TARGET_PAN, .shape = LFO_SHAPE_SINE, .sync = 0, .rate = 0.6,
                    .depth = 0.35, .fade = 0.15}},
           .modenv = {.target = LFO_TARGET_CUTOFF, .attack = 0.001, .decay = 0.07, .sustain = 0,
                      .release = 0.08, .amount = 1.0}),
    PRESET("Industrial kick", "Techno", "Drums", "Hard, saturated kick", 33, 0.5, .trim = 1.05196,
           .wave = SW_SINE, .wave2 = SW_SQUARE, .semi2 = -12, .mix2 = 0.22, .fm = 1.4, .fm_ratio = 2.7,
           .fm_decay = 0.015, .pitch_drop = 42, .pitch_time = 0.045, .noise = 0.2, .noise_decay = 0.008,
           .filter = SF_LOW, .cutoff = 3200, .reso = 0.2, .fenv = 0.7, .fdecay = 0.04, .attack = 0,
           .decay = 0.38, .sustain = 0, .release = 0.05, .drive = 0.7, .crush = 0.12),
    PRESET("Laser sweep", "Techno", "FX", "Resonant sweep for builds and transitions", 48, 2.0, .trim = 0.62,
           .wave = SW_SAW, .wave2 = SW_SQUARE, .semi2 = 12, .mix2 = 0.15, .voices = 3, .detune = 12,
           .width = 0.65, .filter = SF_LOW, .cutoff = 160, .reso = 0.85, .fsweep = 6, .psweep = 4,
           .attack = 0.12, .decay = 0, .sustain = 1, .release = 0.35,
           .lfo = {{.target = LFO_TARGET_CUTOFF, .shape = LFO_SHAPE_SINE, .sync = 1, .div = 4,
                    .retrigger = 1, .depth = 0.5, .fade = 0.1},
                   {.target = LFO_TARGET_PAN, .shape = LFO_SHAPE_SINE, .sync = 0, .rate = 0.17,
                    .depth = 0.3, .fade = 0.2}},
           .modenv = {.target = LFO_TARGET_PITCH, .attack = 0.5, .decay = 0, .sustain = 1,
                      .release = 0.3, .amount = 7}),

    /* ---- Hip-hop */
    PRESET("Boom bap kick", "Hip-hop", "Drums", "Thick, dusty kick with a short beater click", 31, 0.4, .trim = 1.05803,
           .wave = SW_SINE, .wave2 = SW_TRI, .semi2 = 12, .mix2 = 0.18, .fm = 0.9, .fm_ratio = 2,
           .fm_decay = 0.012, .pitch_drop = 30, .pitch_time = 0.032, .noise = 0.2, .noise_decay = 0.007,
           .filter = SF_LOW, .cutoff = 2800, .reso = 0.15, .attack = 0, .decay = 0.28, .sustain = 0,
           .release = 0.05, .drive = 0.35),
    PRESET("Dusty snare", "Hip-hop", "Drums", "Crunchy snare with a short tonal body", 54, 0.3, .trim = 1.35988,
           .wave = SW_TRI, .wave2 = SW_SINE, .semi2 = -5, .mix2 = 0.2, .pitch_drop = 7, .pitch_time = 0.02,
           .noise = 1.0, .noise_decay = 0.12, .bursts = 2, .filter = SF_BAND, .cutoff = 2200, .reso = 0.18,
           .attack = 0, .decay = 0.15, .sustain = 0, .release = 0.05, .drive = 0.12, .crush = 0.3),
    PRESET("Soul keys", "Hip-hop", "Keys", "Mellow electric piano with a soft bark and vibrato", 60, 2.0, .trim = 0.990832,
           .wave = SW_SINE, .wave2 = SW_SINE, .semi2 = 12, .mix2 = 0.12, .fm = 1.0, .fm_ratio = 1,
           .fm_decay = 0.9, .voices = 2, .detune = 5, .width = 0.4, .filter = SF_LOW, .cutoff = 5000,
           .reso = 0.05, .modenv = {.target = LFO_TARGET_CUTOFF, .attack = 0.002, .decay = 0.5,
           .sustain = 0.15, .amount = 1.4}, .lfo = {{.target = LFO_TARGET_PITCH, .rate = 4.6,
           .depth = 0.06, .fade = 0.5}}, .attack = 0.004, .decay = 1.4, .sustain = 0.32,
           .release = 0.45, .drive = 0.12),
    PRESET("Upright bass", "Hip-hop", "Bass", "Soft, plucked jazz bass with a woody body", 40, 0.8, .trim = 1.05257,
           .wave = SW_TRI, .wave2 = SW_SINE, .semi2 = -12, .mix2 = 0.35, .sub = 0.15, .fm = 0.25,
           .fm_ratio = 1, .fm_decay = 0.15, .filter = SF_LOW, .cutoff = 750, .reso = 0.12, .fenv = 1.6,
           .fdecay = 0.1, .modenv = {.target = LFO_TARGET_CUTOFF, .attack = 0.001, .decay = 0.18,
           .sustain = 0, .amount = 0.8}, .attack = 0.003, .decay = 0.45, .sustain = 0.3,
           .release = 0.12, .drive = 0.13),

    /* ---- Trap */
    PRESET("808", "Trap", "Bass", "Long, booming 808 with a saturated edge", 36, 1.8, .trim = 1.00925,
           .wave = SW_SINE, .wave2 = SW_TRI, .semi2 = -12, .mix2 = 0.15, .pitch_drop = 12,
           .pitch_time = 0.045, .filter = SF_LOW, .cutoff = 220, .reso = 0.08, .attack = 0.002,
           .decay = 1.4, .sustain = 0.35, .release = 0.3, .drive = 0.45),
    PRESET("Trap hat", "Trap", "Drums", "Tight, crisp hi-hat with a dirty edge", 60, 0.12, .trim = 1.07771,
           .noosc = 1, .noise = 1, .filter = SF_HIGH, .cutoff = 9000, .reso = 0.2, .attack = 0,
           .decay = 0.045, .sustain = 0, .release = 0.02, .crush = 0.12),
    PRESET("Clap", "Trap", "Drums", "Layered hand clap with a short room tail", 60, 0.45, .trim = 1.61808,
           .noosc = 1, .noise = 1, .noise_decay = 0.13, .bursts = 4, .filter = SF_BAND, .cutoff = 1300,
           .reso = 0.35, .attack = 0, .decay = 0.26, .sustain = 0, .release = 0.1, .drive = 0.1),
    PRESET("Dark bell", "Trap", "Lead", "Eerie metallic bell that drifts across the stereo field", 72, 1.6, .trim = 1.39878,
           .wave = SW_SINE, .wave2 = SW_SINE, .semi2 = 12, .mix2 = 0.15, .fm = 2.4, .fm_ratio = 3.5,
           .fm_decay = 0.7, .voices = 2, .detune = 4, .width = 0.35, .filter = SF_LOW, .cutoff = 7000,
           .lfo = {{.target = LFO_TARGET_PAN, .rate = 0.7, .depth = 0.3, .fade = 0.3},
           {.target = LFO_TARGET_VOLUME, .rate = 4.5, .depth = 0.05, .fade = 0.5}}, .attack = 0.002,
           .decay = 1.2, .sustain = 0.08, .release = 0.45, .drive = 0.08),
    PRESET("Flute lead", "Trap", "Lead", "Breathy flute with vibrato and a soft breath attack", 72, 1.2, .trim = 1.16614,
           .wave = SW_TRI, .wave2 = SW_SINE, .semi2 = 12, .mix2 = 0.12, .noise = 0.08, .voices = 2,
           .detune = 4, .width = 0.3, .filter = SF_LOW, .cutoff = 3200, .reso = 0.1,
           .lfo = {{.target = LFO_TARGET_PITCH, .rate = 5.2, .depth = 0.12, .fade = 0.35},
           {.target = LFO_TARGET_VOLUME, .rate = 5.2, .depth = 0.04, .fade = 0.5}},
           .modenv = {.target = LFO_TARGET_CUTOFF, .attack = 0.01, .decay = 0.25, .sustain = 0.2,
           .amount = 0.7}, .attack = 0.06, .decay = 0.2, .sustain = 0.8, .release = 0.2, .drive = 0.07),

    /* ---- Lo-fi */
    PRESET("Lo-fi keys", "Lo-fi", "Keys", "Warbly, worn electric piano with tape wow and flutter", 60, 2.0, .trim = 1.09081,
           .wave = SW_SINE, .wave2 = SW_SINE, .semi2 = 12, .mix2 = 0.1, .fm = 0.8, .fm_ratio = 1,
           .fm_decay = 0.8, .voices = 2, .detune = 7, .width = 0.4, .filter = SF_LOW, .cutoff = 2400,
           .reso = 0.08, .noise = 0.02, .modenv = {.target = LFO_TARGET_CUTOFF, .attack = 0.002,
           .decay = 0.4, .sustain = 0.1, .amount = 0.8}, .lfo = {{.target = LFO_TARGET_PITCH,
           .rate = 0.55, .depth = 0.1}, {.target = LFO_TARGET_PITCH, .rate = 6.1, .depth = 0.025}},
           .fsweep = -0.7, .attack = 0.008, .decay = 1.1, .sustain = 0.35, .release = 0.5, .drive = 0.03,
           .crush = 0.3),
    PRESET("Tape pad", "Lo-fi", "Pad", "Soft, wobbling pad with a slow tape drift", 60, 4.0, .trim = 1.09459,
           .wave = SW_SAW, .wave2 = SW_SINE, .semi2 = -12, .mix2 = 0.25, .voices = 4, .detune = 12,
           .width = 0.75, .noise = 0.025, .filter = SF_LOW, .cutoff = 850, .reso = 0.15, .fenv = 0.8,
           .fdecay = 1.8, .modenv = {.target = LFO_TARGET_CUTOFF, .attack = 1.2, .decay = 1.5,
           .sustain = 0.5, .amount = 0.5}, .lfo = {{.target = LFO_TARGET_PITCH, .rate = 0.3,
           .depth = 0.07}, {.target = LFO_TARGET_CUTOFF, .rate = 0.12, .depth = 0.35}},
           .attack = 0.6, .decay = 1, .sustain = 0.8, .release = 1.2, .drive = 0.1, .crush = 0.22),
    PRESET("Lo-fi kick", "Lo-fi", "Drums", "Muffled, soft kick with a dusty click", 31, 0.35, .trim = 1.29122,
           .wave = SW_SINE, .wave2 = SW_TRI, .semi2 = 12, .mix2 = 0.05, .pitch_drop = 22,
           .pitch_time = 0.035, .noise = 0.05, .noise_decay = 0.008, .filter = SF_LOW, .cutoff = 1400,
           .reso = 0.1, .attack = 0, .decay = 0.24, .sustain = 0, .release = 0.05, .drive = 0.06,
           .crush = 0.38),
    PRESET("Vinyl crackle", "Lo-fi", "FX", "Hiss and pops that drift under a beat", 60, 4.0, .trim = 0.976113,
           .noosc = 1, .noise = 1, .filter = SF_BAND, .cutoff = 2800, .reso = 0.08, .attack = 0.15,
           .decay = 0, .sustain = 1, .release = 0.3, .crush = 0.7, .lfo = {{.target = LFO_TARGET_PAN,
           .rate = 0.18, .depth = 0.35}, {.target = LFO_TARGET_VOLUME, .rate = 0.09, .depth = 0.06}}),

    /* ---- Drum & bass */
    PRESET("Reese", "Drum & bass", "Bass", "Moody, phasing bass of detuned saws that breathe", 33, 2.0, .trim = 0.856545,
           .wave = SW_SAW, .voices = 5, .detune = 24, .width = 0.65, .wave2 = SW_SAW, .semi2 = -12, .mix2 = 0.4,
           .sub = 0.15, .filter = SF_LOW, .cutoff = 520, .reso = 0.36, .fenv = 1.1, .fdecay = 0.6,
           .lfo = {{.target = LFO_TARGET_CUTOFF, .shape = LFO_SHAPE_SINE, .sync = 1, .div = 3, .depth = 0.55,
                    .fade = 0.1},
                   {.target = LFO_TARGET_CUTOFF, .shape = LFO_SHAPE_TRI, .sync = 1, .div = 2, .depth = 0.3,
                    .fade = 0.4}},
           .modenv = {.target = LFO_TARGET_CUTOFF, .attack = 0.004, .decay = 0.45, .sustain = 0.25,
                      .release = 0.15, .amount = 0.9},
           .attack = 0.006, .decay = 0, .sustain = 1, .release = 0.14, .drive = 0.34),
    PRESET("Rolling sub", "Drum & bass", "Bass", "Clean sub bass you feel more than hear", 36, 1.0, .trim = 1.21829,
           .wave = SW_SINE, .wave2 = SW_TRI, .semi2 = 12, .mix2 = 0.08, .sub = 0.25, .fm = 0.5, .fm_ratio = 2,
           .fm_decay = 0.035, .filter = SF_LOW, .cutoff = 320, .reso = 0.1, .attack = 0.003, .decay = 0,
           .sustain = 1, .release = 0.1),
    PRESET("Neuro growl", "Drum & bass", "Bass", "Aggressive, talking mid bass", 36, 1.2, .trim = 0.833201,
           .wave = SW_SAW, .wave2 = SW_SQUARE, .mix2 = 0.4, .voices = 3, .detune = 6, .width = 0.4,
           .fm = 0.9, .fm_ratio = 2, .filter = SF_LOW, .cutoff = 440, .reso = 0.58, .fenv = 1.4, .fdecay = 0.12,
           .lfo = {{.target = LFO_TARGET_FM, .shape = LFO_SHAPE_SINE, .rate = 6.2, .depth = 0.45, .fade = 0.05},
                   {.target = LFO_TARGET_CUTOFF, .shape = LFO_SHAPE_SINE, .sync = 1, .div = 1, .depth = 1.1,
                    .fade = 0.1}},
           .modenv = {.target = LFO_TARGET_CUTOFF, .attack = 0.02, .decay = 0.3, .sustain = 0.3, .release = 0.1,
                      .amount = 1.2},
           .attack = 0.005, .decay = 0, .sustain = 1, .release = 0.11, .drive = 0.48),
    PRESET("Break snare", "Drum & bass", "Drums", "Snappy, bright snare for fast breaks", 58, 0.25, .trim = 1.07771,
           .wave = SW_TRI, .wave2 = SW_SQUARE, .semi2 = 7, .mix2 = 0.18, .pitch_drop = 5, .pitch_time = 0.02,
           .noise = 0.95, .noise_decay = 0.1, .filter = SF_HIGH, .cutoff = 700, .reso = 0.15, .attack = 0,
           .decay = 0.1, .sustain = 0, .release = 0.05, .drive = 0.35),

    /* ---- Dubstep */
    PRESET("Wobble bass", "Dubstep", "Bass", "The classic wub: a filter opening and closing", 31, 2.0, .trim = 0.826038,
           .wave = SW_SAW, .voices = 3, .detune = 8, .width = 0.5, .wave2 = SW_SQUARE, .mix2 = 0.28, .sub = 0.1,
           .filter = SF_LOW, .cutoff = 310, .reso = 0.62, .fenv = 1.0, .fdecay = 0.18,
           .lfo = {{.target = LFO_TARGET_CUTOFF, .shape = LFO_SHAPE_SINE, .sync = 1, .div = 1, .depth = 1.8,
                    .fade = 0.02, .retrigger = 1},
                   {.target = LFO_TARGET_PW, .shape = LFO_SHAPE_TRI, .sync = 1, .div = 3, .depth = 0.22,
                    .fade = 0.3}},
           .modenv = {.target = LFO_TARGET_CUTOFF, .attack = 0.004, .decay = 0.35, .sustain = 0.35,
                      .release = 0.1, .amount = 1.0},
           .attack = 0.005, .decay = 0, .sustain = 1, .release = 0.12, .drive = 0.42),
    PRESET("Screech", "Dubstep", "Lead", "Harsh, metallic lead for drops", 60, 1.0, .trim = 0.678422,
           .wave = SW_SQUARE, .pw = 0.18, .wave2 = SW_SAW, .semi2 = 12, .mix2 = 0.15, .voices = 3, .detune = 6,
           .width = 0.45, .fm = 1.5, .fm_ratio = 2, .filter = SF_LOW, .cutoff = 2400, .reso = 0.45,
           .fenv = 1.6, .fdecay = 0.15,
           .lfo = {{.target = LFO_TARGET_CUTOFF, .shape = LFO_SHAPE_TRI, .sync = 1, .div = 0, .depth = 1.1,
                    .fade = 0.05, .retrigger = 1},
                   {.target = LFO_TARGET_FM, .shape = LFO_SHAPE_SINE, .rate = 6.8, .depth = 0.4, .fade = 0.15}},
           .modenv = {.target = LFO_TARGET_CUTOFF, .attack = 0.001, .decay = 0.25, .sustain = 0.25,
                      .release = 0.08, .amount = 1.3},
           .attack = 0.005, .decay = 0, .sustain = 1, .release = 0.09, .drive = 0.58),
    PRESET("Sub drop", "Dubstep", "FX", "Deep falling boom to land a drop", 28, 2.5, .trim = 1.04232,
           .wave = SW_SINE, .wave2 = SW_TRI, .mix2 = 0.22, .sub = 0.25, .pitch_drop = 24, .pitch_time = 0.6,
           .noise = 0.12, .noise_decay = 0.06, .filter = SF_LOW, .cutoff = 500, .reso = 0.1, .fsweep = -2,
           .attack = 0.01, .decay = 2, .sustain = 0, .release = 0.4, .drive = 0.3),

    /* ---- Synthwave */
    PRESET("Retro lead", "Synthwave", "Lead", "Singing 80s lead with a gentle vibrato", 72, 1.4, .trim = 1.10091,
           .wave = SW_SAW, .voices = 2, .detune = 10, .width = 0.5, .wave2 = SW_SQUARE, .semi2 = 12, .mix2 = 0.22,
           .pw = 0.38, .filter = SF_LOW, .cutoff = 3200, .reso = 0.2, .fenv = 1.2, .fdecay = 0.35,
           .lfo = {{.target = LFO_TARGET_PITCH, .shape = LFO_SHAPE_SINE, .rate = 5.4, .depth = 0.18, .fade = 0.35},
                   {.target = LFO_TARGET_CUTOFF, .shape = LFO_SHAPE_SINE, .rate = 0.7, .depth = 0.35,
                    .fade = 0.5}},
           .modenv = {.target = LFO_TARGET_CUTOFF, .attack = 0.02, .decay = 0.4, .sustain = 0.3,
                      .release = 0.3, .amount = 1.0},
           .attack = 0.01, .decay = 0.4, .sustain = 0.5, .release = 0.4, .drive = 0.22),
    PRESET("Analog pad", "Synthwave", "Pad", "Lush, slowly opening pad", 60, 4.0, .trim = 1.37562,
           .wave = SW_SAW, .voices = 3, .detune = 0, .width = 1, .wave2 = SW_SAW, .semi2 = 12, .mix2 = 0.28,
           .filter = SF_LOW, .cutoff = 1000, .reso = 0.2, .fenv = 1.0, .fdecay = 2.0,
           .lfo = {{.target = LFO_TARGET_CUTOFF, .shape = LFO_SHAPE_SINE, .sync = 1, .div = 4, .depth = 0.55,
                    .fade = 1},
                   {.target = LFO_TARGET_PITCH, .shape = LFO_SHAPE_SINE, .rate = 0.18, .depth = 0.06, .fade = 1.5}},
           .modenv = {.target = LFO_TARGET_CUTOFF, .attack = 1.5, .decay = 2, .sustain = 0.6, .release = 2,
                      .amount = 1.2},
           .attack = 0.8, .decay = 1, .sustain = 0.85, .release = 2.5, .drive = 0.1),
    PRESET("Arp pluck", "Synthwave", "Pluck", "Bouncy pluck made for arpeggios", 60, 0.45, .trim = 1.14485,
           .wave = SW_SQUARE, .pw = 0.4, .voices = 3, .detune = 7, .width = 0.55, .wave2 = SW_SAW, .semi2 = 12,
           .mix2 = 0.28, .sub = 0.1, .noise = 0.4, .noise_decay = 0.003, .filter = SF_LOW, .cutoff = 950,
           .reso = 0.42, .fenv = 3, .fdecay = 0.16,
           .modenv = {.target = LFO_TARGET_CUTOFF, .attack = 0.001, .decay = 0.18, .sustain = 0.15,
                      .release = 0.08, .amount = 1.2},
           .attack = 0.001, .decay = 0.2, .sustain = 0, .release = 0.15, .drive = 0.13),
    PRESET("Drum machine tom", "Synthwave", "Drums", "Big electronic tom for fills", 50, 0.6, .trim = 1.14156,
           .wave = SW_SINE, .wave2 = SW_TRI, .semi2 = 12, .mix2 = 0.15, .pitch_drop = 7, .pitch_time = 0.1,
           .noise = 0.1, .noise_decay = 0.02, .filter = SF_LOW, .cutoff = 2600, .attack = 0,
           .decay = 0.3, .sustain = 0, .release = 0.1, .drive = 0.18),
    PRESET("Synth bass", "Synthwave", "Bass", "Driving, pulsing bass for 8th-note lines", 36, 0.35, .trim = 1.06782,
           .wave = SW_SAW, .sub = 0.4, .wave2 = SW_SQUARE, .mix2 = 0.22, .pw = 0.45, .filter = SF_LOW,
           .cutoff = 680, .reso = 0.35, .fenv = 1.5, .fdecay = 0.1,
           .lfo = {{.target = LFO_TARGET_PW, .shape = LFO_SHAPE_TRI, .sync = 1, .div = 0, .depth = 0.12,
                    .retrigger = 1}},
           .modenv = {.target = LFO_TARGET_CUTOFF, .attack = 0.002, .decay = 0.12, .sustain = 0.25,
                      .release = 0.05, .amount = 1.1},
           .attack = 0.002, .decay = 0.2, .sustain = 0.32, .release = 0.06, .drive = 0.2),

    /* ---- Pop */
    PRESET("Supersaw", "Pop", "Lead", "Huge, wide lead for big choruses", 60, 1.5, .trim = 1.24595,
           .wave = SW_SAW, .wave2 = SW_SAW, .semi2 = -12, .mix2 = 0.2, .voices = 7, .detune = 24, .width = 1,
           .filter = SF_LOW, .cutoff = 5200, .reso = 0.12, .fenv = 1.2, .fdecay = 0.3, .attack = 0.01,
           .decay = 0.25, .sustain = 0.8, .release = 0.45, .drive = 0.08,
           .lfo = {{.target = LFO_TARGET_PITCH, .shape = LFO_SHAPE_SINE, .rate = 5.4, .depth = 0.16, .fade = 0.5},
                   {.target = LFO_TARGET_PAN, .shape = LFO_SHAPE_SINE, .rate = 0.18, .depth = 0.12}},
           .modenv = {.target = LFO_TARGET_CUTOFF, .attack = 0.01, .decay = 0.4, .sustain = 0.15,
                      .release = 0.3, .amount = 0.9}),
    PRESET("Pop pluck", "Pop", "Pluck", "Clean, sparkly pluck for catchy hooks", 72, 0.6, .trim = 1.49108,
           .wave = SW_TRI, .wave2 = SW_SAW, .semi2 = 12, .mix2 = 0.35, .voices = 2, .detune = 5, .width = 0.5,
           .fm = 0.4, .fm_ratio = 2, .fm_decay = 0.05, .filter = SF_LOW, .cutoff = 2600, .reso = 0.2,
           .fenv = 2.2, .fdecay = 0.12, .attack = 0.001, .decay = 0.28, .sustain = 0, .release = 0.18,
           .drive = 0.1,
           .modenv = {.target = LFO_TARGET_FM, .attack = 0, .decay = 0.08, .sustain = 0, .release = 0.05,
                      .amount = 0.8}),
    PRESET("Bright piano", "Pop", "Keys", "Clear piano-like keys for ballads and chords", 60, 2.0, .trim = 1.11686,
           .wave = SW_SINE, .wave2 = SW_SINE, .semi2 = 12, .mix2 = 0.25, .fm = 2.4, .fm_ratio = 1,
           .fm_decay = 0.4, .noise = 0.02, .noise_decay = 0.008, .filter = SF_LOW, .cutoff = 6500,
           .reso = 0.1, .fenv = 0.7, .fdecay = 0.3, .attack = 0.001, .decay = 1.6, .sustain = 0,
           .release = 0.35, .drive = 0.08,
           .modenv = {.target = LFO_TARGET_FM, .attack = 0.001, .decay = 0.12, .sustain = 0,
                      .release = 0.1, .amount = 0.8}),
    PRESET("Snap", "Pop", "Drums", "Finger snap for verses", 60, 0.2, .trim = 2.6485,
           .noosc = 1, .noise = 1, .noise_decay = 0.03, .bursts = 2, .filter = SF_BAND, .cutoff = 2400,
           .reso = 0.45, .attack = 0, .decay = 0.07, .sustain = 0, .release = 0.03),

    /* ---- R&B */
    PRESET("Smooth keys", "R&B", "Keys", "Silky electric piano for slow jams", 60, 2.5, .trim = 0.990832,
           .wave = SW_SINE, .wave2 = SW_SINE, .semi2 = 12, .mix2 = 0.18, .fm = 0.7, .fm_ratio = 1,
           .fm_decay = 1.4, .voices = 2, .detune = 4, .width = 0.4, .filter = SF_LOW, .cutoff = 3800,
           .reso = 0.12, .fenv = 0.5, .fdecay = 0.8, .attack = 0.006, .decay = 2, .sustain = 0.4,
           .release = 0.6, .drive = 0.08,
           .lfo = {{.target = LFO_TARGET_PAN, .shape = LFO_SHAPE_SINE, .rate = 0.2, .depth = 0.12},
                   {.target = LFO_TARGET_CUTOFF, .shape = LFO_SHAPE_SINE, .rate = 0.25, .depth = 0.15}},
           .modenv = {.target = LFO_TARGET_FM, .attack = 0.002, .decay = 0.25, .sustain = 0,
                      .release = 0.2, .amount = 0.8}),
    PRESET("Round bass", "R&B", "Bass", "Smooth bass that stays out of the vocal's way", 36, 0.8, .trim = 1.08956,
           .wave = SW_SINE, .wave2 = SW_TRI, .mix2 = 0.35, .sub = 0.15, .filter = SF_LOW, .cutoff = 600,
           .reso = 0.1, .fenv = 0.8, .fdecay = 0.15, .attack = 0.01, .decay = 0.5, .sustain = 0.7,
           .release = 0.22, .drive = 0.05,
           .modenv = {.target = LFO_TARGET_CUTOFF, .attack = 0, .decay = 0.2, .sustain = 0,
                      .release = 0.15, .amount = 0.5}),
    PRESET("Silk pad", "R&B", "Pad", "Soft, warm pad to sit behind chords", 60, 4.0, .trim = 2.32943,
           .wave = SW_TRI, .wave2 = SW_TRI, .semi2 = 12, .mix2 = 0.2, .voices = 6, .detune = 0, .width = 1,
           .noise = 0.03, .filter = SF_LOW, .cutoff = 1800, .reso = 0.12, .fenv = 0.6, .fdecay = 1.5,
           .attack = 0.9, .decay = 1.2, .sustain = 0.85, .release = 3, .drive = 0.18,
           .lfo = {{.target = LFO_TARGET_PITCH, .shape = LFO_SHAPE_SINE, .rate = 0.08, .depth = 0.02, .fade = 1},
                   {.target = LFO_TARGET_PAN, .shape = LFO_SHAPE_SINE, .rate = 0.1, .depth = 0.08}},
           .modenv = {.target = LFO_TARGET_CUTOFF, .attack = 1.5, .decay = 2, .sustain = 0.5,
                      .release = 1.5, .amount = 0.3}),
    PRESET("Rimshot", "R&B", "Drums", "Woody click for laid-back grooves", 76, 0.15, .trim = 1.64627,
           .wave = SW_TRI, .wave2 = SW_TRI, .semi2 = 7, .mix2 = 0.3, .noise = 0.5, .noise_decay = 0.015,
           .filter = SF_BAND, .cutoff = 2000, .reso = 0.35, .attack = 0, .decay = 0.04, .sustain = 0,
           .release = 0.02, .drive = 0.08),

    /* Wave and filter enums are spelled numerically on purpose: tools/preset-audit.py strips
     * the SW_/SF_ prefix and looks it up against the already-prefixed tables, so symbolic
     * names render there as a saw with no filter.  The numbers are the same enum values. */
    /* ---- Ambient */
    PRESET("Shimmer pad", "Ambient", "Pad", "Glowing, airy pad that slowly opens and drifts", 60, 6.0, .trim = 1.65863,
           .wave = 0, .voices = 6, .detune = 0, .width = 1, .wave2 = 3, .semi2 = 19, .mix2 = 0.28,
           .filter = 1, .cutoff = 1500, .reso = 0.2, .fenv = 0.4, .fdecay = 2.5, .fsweep = 0.2,
           .lfo = {{.target = LFO_TARGET_CUTOFF, .shape = LFO_SHAPE_SINE, .rate = 0.07, .depth = 0.35,
                    .fade = 1.5},
                   {.target = LFO_TARGET_PAN, .shape = LFO_SHAPE_TRI, .rate = 0.05, .depth = 0.45,
                    .fade = 2.0}},
           .modenv = {.target = LFO_TARGET_CUTOFF, .attack = 2.5, .decay = 3, .sustain = 0.35, .amount = 0.7},
           .attack = 1.8, .decay = 1, .sustain = 0.9, .release = 2.8, .drive = 0.12),
    PRESET("Glass bell", "Ambient", "Keys", "Clear, ringing bell that darkens as it fades", 84, 4.0, .trim = 1.2611,
           .wave = 3, .voices = 2, .detune = 2.5, .width = 0.5, .wave2 = 3, .semi2 = 12, .mix2 = 0.35,
           .fm = 1.8, .fm_ratio = 3, .fm_decay = 1.2, .filter = 1, .cutoff = 9000, .reso = 0.1,
           .modenv = {.target = LFO_TARGET_FM, .bipolar = 1, .attack = 0.01, .decay = 2, .sustain = 0.1,
                      .amount = 1.2},
           .attack = 0.002, .decay = 2.2, .sustain = 0.05, .release = 1.2, .drive = 0.08),
    PRESET("Wind", "Ambient", "FX", "Gusting noise that swells and drifts like wind in trees", 60, 5.0, .trim = 1.00925,
           .noosc = 1, .noise = 1, .filter = 3, .cutoff = 700, .reso = 0.55, .fsweep = 0.8,
           .lfo = {{.target = LFO_TARGET_CUTOFF, .shape = LFO_SHAPE_SINE, .rate = 0.16, .depth = 1.1,
                    .fade = 1.2},
                   {.target = LFO_TARGET_PAN, .shape = LFO_SHAPE_SINE, .rate = 0.09, .depth = 0.6,
                    .fade = 1.5}},
           .modenv = {.target = LFO_TARGET_CUTOFF, .attack = 1.4, .decay = 2.5, .sustain = 0.35, .amount = 1},
           .attack = 1.2, .decay = 0, .sustain = 1, .release = 1.8, .drive = 0.15),
    PRESET("Drone", "Ambient", "Pad", "Low, slowly moving drone to build on", 36, 8.0, .trim = 1.29793,
           .wave = 0, .voices = 4, .detune = 0, .width = 0.6, .wave2 = 0, .semi2 = 12, .mix2 = 0.35,
           .filter = 1, .cutoff = 320, .reso = 0.3, .fenv = 0.6, .fdecay = 3, .fsweep = 0.4,
           .lfo = {{.target = LFO_TARGET_CUTOFF, .shape = LFO_SHAPE_SINE, .rate = 0.045, .depth = 0.4,
                    .fade = 2},
                   {.target = LFO_TARGET_PAN, .shape = LFO_SHAPE_TRI, .rate = 0.03, .depth = 0.35, .fade = 2}},
           .modenv = {.target = LFO_TARGET_CUTOFF, .attack = 3, .decay = 4, .sustain = 0.5, .amount = 0.7},
           .attack = 2, .decay = 0, .sustain = 1, .release = 2.8, .drive = 0.1),

    /* ---- Chiptune */
    PRESET("Square lead", "Chiptune", "Lead", "Game-console lead with a quick vibrato and bright bite", 72, 0.8, .trim = 1.09585,
           .wave = 1, .pw = 0.25, .voices = 2, .detune = 4, .width = 0.4, .wave2 = 1, .semi2 = 12,
           .mix2 = 0.32, .filter = 1, .cutoff = 6000, .reso = 0.15, .fenv = 1.2, .fdecay = 0.03,
           .lfo = {{.target = LFO_TARGET_PITCH, .shape = LFO_SHAPE_SINE, .rate = 6.2, .depth = 0.15, .fade = 0.2},
                   {.target = LFO_TARGET_PW, .shape = LFO_SHAPE_TRI, .rate = 0.9, .depth = 0.12}},
           .modenv = {.target = LFO_TARGET_PW, .attack = 0, .decay = 0.25, .sustain = 0.2, .amount = 0.12},
           .attack = 0, .decay = 0.1, .sustain = 0.6, .release = 0.08, .crush = 0.35, .drive = 0.15),
    PRESET("Pulse bass", "Chiptune", "Bass", "Thin, buzzy 8-bit bass with a breathing pulse", 36, 0.5, .trim = 1.07523,
           .wave = 1, .pw = 0.22, .sub = 0.25, .wave2 = 1, .semi2 = 12, .mix2 = 0.2,
           .filter = 1, .cutoff = 1400, .reso = 0.3, .fenv = 1.8, .fdecay = 0.09,
           .lfo = {{.target = LFO_TARGET_CUTOFF, .shape = LFO_SHAPE_SINE, .rate = 0.3, .depth = 0.15, .fade = 0.1},
                   {.target = LFO_TARGET_PW, .shape = LFO_SHAPE_TRI, .rate = 1.5, .depth = 0.06, .fade = 0.1}},
           .modenv = {.target = LFO_TARGET_CUTOFF, .attack = 0, .decay = 0.2, .sustain = 0.2, .amount = 0.5},
           .attack = 0, .decay = 0.1, .sustain = 0.3, .release = 0.05, .crush = 0.5, .drive = 0.25),
    PRESET("Noise drum", "Chiptune", "Drums", "Crunchy 8-bit snare", 60, 0.2, .trim = 1.45211,
           .noosc = 1, .noise = 1, .noise_decay = 0.07, .filter = 3, .cutoff = 1800, .reso = 0.25,
           .attack = 0, .decay = 0.1, .sustain = 0, .release = 0.04, .crush = 0.65, .drive = 0.25),
    PRESET("Coin", "Chiptune", "FX", "Bright pickup blip", 88, 0.4, .trim = 1.09144,
           .wave = 1, .pw = 0.3, .wave2 = 1, .semi2 = 12, .mix2 = 0.55, .pitch_drop = -7,
           .pitch_time = 0.035, .filter = 1, .cutoff = 5000, .reso = 0.1, .fenv = 1.5, .fdecay = 0.05,
           .attack = 0, .decay = 0.18, .sustain = 0, .release = 0.04, .crush = 0.4, .drive = 0.2),
    PRESET("Laser zap", "Chiptune", "FX", "Falling zap for hits and jumps", 60, 0.35, .trim = 1.07275,
           .wave = 1, .pw = 0.2, .wave2 = 1, .semi2 = 12, .mix2 = 0.45, .fm = 1.2, .fm_ratio = 2,
           .fm_decay = 0.08, .pitch_drop = 36, .pitch_time = 0.07, .psweep = -6, .filter = 1, .cutoff = 2200,
           .reso = 0.3, .fenv = 2, .fdecay = 0.12, .attack = 0, .decay = 0.15, .sustain = 0, .release = 0.04,
           .crush = 0.3, .drive = 0.15),

    /* ---- Vocals: a buzzy source through the formants of a vowel */
    PRESET("Choir aah", "Ambient", "Vocals", "A soft choir singing aah, breathing and drifting", 60, 3.0, .trim = 1.68655,
           .wave = 0, .voices = 6, .detune = 0, .width = 1, .noise = 0.03, .vowel = 1,
           .fshift = 0,
           .lfo = {{.target = LFO_TARGET_PITCH, .shape = LFO_SHAPE_SINE, .rate = 4.8, .depth = 0.12,
                    .fade = 0.9},
                   {.target = LFO_TARGET_PAN, .shape = LFO_SHAPE_TRI, .rate = 0.08, .depth = 0.3, .fade = 1.5}},
           .modenv = {.target = LFO_TARGET_VOLUME, .attack = 0.45, .decay = 0.5, .sustain = 0.15, .amount = 1.2},
           .attack = 0.5, .decay = 1.8, .sustain = 0.5, .release = 1.6, .drive = 0.1),
    PRESET("Deep choir", "Ambient", "Vocals", "Low voices singing ooh, like a cathedral", 48, 4.0, .trim = 2.63178,
           .wave = 0, .voices = 6, .detune = 0, .width = 1, .noise = 0.02, .vowel = 4,
           .fshift = 0,
           .lfo = {{.target = LFO_TARGET_PITCH, .shape = LFO_SHAPE_SINE, .rate = 3.6, .depth = 0.1,
                    .fade = 1.2},
                   {.target = LFO_TARGET_CUTOFF, .shape = LFO_SHAPE_SINE, .rate = 0.06, .depth = 0.25,
                    .fade = 2}},
           .modenv = {.target = LFO_TARGET_VOLUME, .attack = 0.7, .decay = 0.6, .sustain = 0.15, .amount = 1.5},
           .attack = 0.8, .decay = 2.2, .sustain = 0.45, .release = 2.4, .drive = 0.08),
    PRESET("Ooh pad", "R&B", "Vocals", "Warm ooh to sit behind chords", 60, 4.0, .trim = 1.31296,
           .wave = SW_SAW, .wave2 = SW_SAW, .semi2 = 12, .mix2 = 1, .noise = 1, .voices = 5, .detune = 0,
           .width = 0.8, .vowel = 5, .vowel2 = 5, .fshift = 7, .filter = SF_LOW, .cutoff = 4000,
           .attack = 0.5, .decay = 0, .sustain = 1, .release = 2.8, .drive = 0.42,
           .lfo = {{.target = LFO_TARGET_PAN, .shape = LFO_SHAPE_SINE, .rate = 0.15, .depth = 0.05},
                   {.target = LFO_TARGET_CUTOFF, .shape = LFO_SHAPE_SINE, .rate = 0.2, .depth = 0.05}},
           .modenv = {.target = LFO_TARGET_CUTOFF, .attack = 1.2, .decay = 2, .sustain = 0.4,
                      .release = 2, .amount = 0.15}),
    PRESET("Vocal chop", "House", "Vocals", "A short sung blip that slides from oh to ee", 72, 0.4, .trim = 1.33045,
           .wave = SW_SAW, .wave2 = SW_SQUARE, .semi2 = 12, .mix2 = 0.18, .voices = 3, .detune = 7,
           .width = 0.55, .vowel = 4, .vowel2 = 3, .fm = 3.0, .fm_ratio = 2, .fm_decay = 0.012,
           .noise = 0.3, .noise_decay = 0.004, .attack = 0.005, .decay = 0.12, .sustain = 0.02,
           .release = 0.07, .drive = 1.0,
           .lfo = {{.target = LFO_TARGET_PITCH, .shape = LFO_SHAPE_SINE, .sync = 0, .rate = 6.5,
                    .depth = 0.12, .fade = 0.08}, {0}},
           .modenv = {.target = LFO_TARGET_CUTOFF, .attack = 0.003, .decay = 0.12, .sustain = 0,
                      .release = 0.08, .amount = 0.8}),
    PRESET("Talkbox lead", "Synthwave", "Vocals", "A synth that talks: wah-wah vowels in time", 67, 1.5, .trim = 1.19399,
           .wave = SW_SAW, .voices = 2, .detune = 6, .width = 0.45, .sub = 0.2, .vowel = 4, .vowel2 = 1,
           .vmorph = 1.5, .filter = SF_LOW, .cutoff = 4200, .reso = 0.18, .fenv = 0.8, .fdecay = 0.4,
           .lfo = {{.target = LFO_TARGET_PITCH, .shape = LFO_SHAPE_SINE, .rate = 5.2, .depth = 0.12, .fade = 0.3},
                   {.target = LFO_TARGET_CUTOFF, .shape = LFO_SHAPE_SINE, .rate = 1.3, .depth = 0.3,
                    .fade = 0.4}},
           .modenv = {.target = LFO_TARGET_CUTOFF, .attack = 0.01, .decay = 0.5, .sustain = 0.4,
                      .release = 0.2, .amount = 1.0},
           .attack = 0.01, .decay = 0, .sustain = 1, .release = 0.2, .drive = 0.32),
    PRESET("Robot vowels", "Techno", "Vocals", "A machine cycling through aah and ee", 60, 1.5, .trim = 1.1722,
           .wave = SW_SQUARE, .wave2 = SW_SAW, .semi2 = 12, .mix2 = 0.18, .voices = 3, .detune = 6,
           .width = 0.5, .vowel = 1, .vowel2 = 3, .vmorph = 4, .attack = 0.005, .decay = 1.0,
           .sustain = 0.55, .release = 0.1, .drive = 0.75, .crush = 0.2,
           .lfo = {{.target = LFO_TARGET_PITCH, .shape = LFO_SHAPE_SINE, .sync = 0, .rate = 5.5,
                    .depth = 0.08, .fade = 0.1},
                   {.target = LFO_TARGET_CUTOFF, .shape = LFO_SHAPE_TRI, .sync = 1, .div = 1,
                    .retrigger = 1, .depth = 0.3, .fade = 0.05}},
           .modenv = {.target = LFO_TARGET_PW, .attack = 0.01, .decay = 0.4, .sustain = 0.5,
                      .release = 0.1, .amount = 0.12}),
    PRESET("Breathy ah", "Lo-fi", "Vocals", "Airy whispered aah that drifts toward eh", 64, 2.0, .trim = 1.57217,
           .wave = SW_TRI, .wave2 = SW_SAW, .semi2 = 12, .mix2 = 0.1, .noise = 0.38, .vowel = 1,
           .vowel2 = 2, .vmorph = 0.35, .filter = SF_LOW, .cutoff = 2800, .reso = 0.1, .attack = 0.06,
           .decay = 0.4, .sustain = 0.8, .release = 0.5, .drive = 0.7, .crush = 0.15),
    PRESET("Ee lead", "Pop", "Vocals", "Bright sung ee for top-line hooks", 72, 1.2, .trim = 1.2099,
           .wave = SW_SAW, .wave2 = SW_SQUARE, .semi2 = 12, .mix2 = 0.5, .voices = 2, .detune = 5,
           .width = 0.5, .noise = 1.05, .vowel = 3, .vowel2 = 3, .fshift = 6, .filter = SF_LOW, .cutoff = 5000,
           .attack = 0.03, .decay = 0.25, .sustain = 0.85, .release = 0.35, .drive = 0.8,
           .lfo = {{.target = LFO_TARGET_PITCH, .shape = LFO_SHAPE_SINE, .rate = 5.2, .depth = 0.12, .fade = 0.4},
                   {.target = LFO_TARGET_CUTOFF, .shape = LFO_SHAPE_SINE, .rate = 0.3, .depth = 0.12}},
           .modenv = {.target = LFO_TARGET_CUTOFF, .attack = 0.02, .decay = 0.3, .sustain = 0.2,
                      .release = 0.3, .amount = 0.5}),

    /* ---- for everything */
    PRESET("Riser", "Pop", "FX", "Rising whoosh that builds into a drop", 48, 4.0, .trim = 1.16681,
           .wave = SW_SAW, .wave2 = SW_SAW, .semi2 = -12, .mix2 = 0.1, .voices = 3, .detune = 18, .width = 1,
           .noise = 0.15, .psweep = 24, .filter = SF_LOW, .cutoff = 250, .fsweep = 3.5, .reso = 0.1,
           .attack = 2.5, .decay = 0, .sustain = 1, .release = 0.15),
    PRESET("Impact", "Techno", "FX", "Heavy boom for the first beat of a section", 28, 3.0, .trim = 1.03872,
           .wave = SW_SINE, .wave2 = SW_SAW, .semi2 = -12, .mix2 = 0.28, .fm = 1.2, .fm_ratio = 1,
           .fm_decay = 0.08, .pitch_drop = 30, .pitch_time = 0.18, .noise = 0.5, .noise_decay = 0.25,
           .filter = SF_LOW, .cutoff = 2200, .fsweep = -2.2, .attack = 0, .decay = 2.2, .sustain = 0,
           .release = 0.45, .drive = 0.55,
           .lfo = {{.target = LFO_TARGET_PAN, .shape = LFO_SHAPE_SINE, .sync = 0, .rate = 0.3,
                    .depth = 0.25, .fade = 0.2}, {0}},
           .modenv = {.target = LFO_TARGET_CUTOFF, .attack = 0.002, .decay = 0.25, .sustain = 0,
                      .release = 0.3, .amount = 1.5}),
};
const int NSYNTH_PRESETS = (int)(sizeof SYNTH_PRESETS / sizeof SYNTH_PRESETS[0]);

void synth_from_preset(SynthSound *s, int preset)
{
    if (preset < 0 || preset >= NSYNTH_PRESETS) preset = 0;
    const SynthPreset *p = &SYNTH_PRESETS[preset];
    memset(s, 0, sizeof *s);
    s->patch = p->patch;
    for (int i = 0; i < MACROS; i++) s->macro[i] = 0.5;
    s->note = p->note;
    s->seconds = p->seconds;
    s->volume = 0.8;
}

static double clampd(double v, double lo, double hi) { return v < lo ? lo : v > hi ? hi : v; }

double synth_output_trim(const SynthPatch *p) { return p && p->trim > 0 ? p->trim : 1.0; }

/* The preset's patch bent by the friendly controls. */
void synth_sound_patch(const SynthSound *s, SynthPatch *q)
{
    *q = s->patch;
    double d;
    d = clampd(s->macro[MAC_BRIGHT], 0, 1) - 0.5;          /* brightness: the cutoff, +/- 2.5 octaves */
    if (q->filter != SF_NONE && q->cutoff > 0) {
        q->cutoff *= pow(2, d * 5);
    } else if (d < 0) {
        q->filter = SF_LOW;
        q->cutoff = 18000 * pow(2, d * 8);
    }
    if (d > 0 && !q->noosc && q->wave == SW_SINE) {   /* a sine has no high end to let through: add some */
        if (q->fm <= 0) {
            q->fm_ratio = 1;
            q->fm_decay = 0;
        }
        q->fm += d * 2.4;
    }
    d = clampd(s->macro[MAC_SOFT], 0, 1) - 0.5;            /* softness: slower start, longer tails */
    double k = pow(2, d * 2);
    q->attack = q->attack * pow(2, d * 4) + (d > 0 ? d * d * 1.6 : 0);
    q->release = q->release * pow(2, d * 3) + (d > 0 ? d * 0.4 : 0);
    q->decay *= k;
    q->noise_decay *= k;
    q->pitch_time *= k;
    q->fdecay *= k;
    d = clampd(s->macro[MAC_THICK], 0, 1) - 0.5;           /* thickness: more, wider copies and sub */
    if (d > 0) {
        if (q->voices <= 1 && d > 0.1) q->voices = 3;
        q->detune = q->detune * pow(2, d * 2) + d * 16;
        q->width = clampd(q->width + d * 1.2, 0, 1);
        q->sub = clampd(q->sub + d * 0.8, 0, 1);
    } else {
        if (d < -0.25 && q->voices > 1) q->voices = (q->voices + 1) / 2;
        q->detune *= 1 + 2 * d;
        q->width *= 1 + 2 * d;
        q->sub *= 1 + 2 * d;
    }
    d = clampd(s->macro[MAC_GRIT], 0, 1) - 0.5;            /* grit: saturation, then crushing */
    q->drive = clampd(q->drive + d * 1.4, 0, 1);
    if (d > 0.3) q->crush = clampd(q->crush + (d - 0.3) * 2.5, 0, 1);
    if (d < 0) q->crush *= 1 + 2 * d;
    d = clampd(s->macro[MAC_WOBBLE], 0, 1) - 0.5;          /* wobble: the filter LFO */
    if (d > 0) {
        if (q->filter == SF_NONE || q->cutoff <= 0) {
            q->filter = SF_LOW;
            q->cutoff = 900;
        }
        if (q->lfo_hz <= 0) q->lfo_hz = 2.5;
        q->wobble += d * 6;
    } else {
        q->wobble *= 1 + 2 * d;
        q->vibrato *= 1 + 2 * d;
    }
}

/* Vowel formants (alto): frequency Hz, level dB, bandwidth Hz, for a e i o u. */
static const double VOWELS[5][3][4] = {
    {{800, 1150, 2800, 3500}, {0, -4, -20, -36}, {80, 90, 120, 130}},
    {{400, 1600, 2700, 3300}, {0, -24, -30, -35}, {60, 80, 120, 150}},
    {{350, 1700, 2700, 3700}, {0, -20, -30, -36}, {50, 100, 120, 150}},
    {{450, 800, 2830, 3500}, {0, -9, -16, -28}, {70, 80, 100, 130}},
    {{325, 700, 2530, 3500}, {0, -12, -30, -40}, {50, 60, 170, 180}},
};

/* Sets the bank to between vowels v and w (1..5) by mix 0..1, scaled by `scale`. */
static void formants_set(SynthFormants *f, int v, int w, double mix, double scale)
{
    if (w < 1 || w > 5) w = v;
    for (int b = 0; b < 4; b++) {
        double fr = VOWELS[v - 1][0][b] * (1 - mix) + VOWELS[w - 1][0][b] * mix;
        double db = VOWELS[v - 1][1][b] * (1 - mix) + VOWELS[w - 1][1][b] * mix;
        double bw = VOWELS[v - 1][2][b] * (1 - mix) + VOWELS[w - 1][2][b] * mix;
        fr *= scale;
        if (fr > SR * 0.45) fr = SR * 0.45;
        double g = tan(PI * fr / SR);
        f->k[b] = bw * scale / fr;               /* 1/Q: unity gain at the peak */
        f->a1[b] = 1 / (1 + g * (g + f->k[b]));
        f->a2[b] = g * f->a1[b];
        f->a3[b] = g * f->a2[b];
        f->g[b] = pow(10, (db + 6 * (b > 1)) / 20);   /* a little more of the upper formants: clearer */
    }
}

static double formants_run(SynthFormants *f, int c, double x)
{
    double y = 0;
    for (int b = 0; b < 4; b++) {
        double v3 = x - f->s2[c][b], v1 = f->a1[b] * f->s1[c][b] + f->a2[b] * v3;
        double v2 = f->s2[c][b] + f->a2[b] * f->s1[c][b] + f->a3[b] * v3;
        f->s1[c][b] = 2 * v1 - f->s1[c][b];
        f->s2[c][b] = 2 * v2 - f->s2[c][b];
        y += f->g[b] * f->k[b] * v1;
    }
    return y;
}

static double blep(double t, double dt)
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

static inline double osc(int wave, double p, double dt, double pw, int fast)
{
    switch (wave) {
    case SW_SAW: return (2 * p - 1) - blep(p, dt);
    case SW_SQUARE: {
        double q = p + 1 - pw;
        q -= floor(q);
        return (p < pw ? 1.0 : -1.0) + blep(p, dt) - blep(q, dt) - (2 * pw - 1);   /* centred */
    }
    case SW_TRI: return 1 - 4 * fabs(p - 0.5);
    default: return fast ? fast_sin01(p) : sin(2 * PI * p);
    }
}

static double white(SynthVoice *v)
{
    v->rng ^= v->rng << 13;
    v->rng ^= v->rng >> 17;
    v->rng ^= v->rng << 5;
    return v->rng / 2147483647.5 - 1.0;
}

/* Everything a voice needs that is the same whether it renders a whole sound or a played note. */
/* ---- new modulation: one target per LFO, one for the mod envelope ---- */

static int synth_mod_used(const SynthPatch *p)
{
    for (int i = 0; i < 2; i++)
        if (p->lfo[i].target && p->lfo[i].depth > 0) return 1;
    return p->modenv.target && p->modenv.amount != 0;
}

static double mod_rate_hz(const SynthLfo *l, double bpm)
{
    if (!l->sync) return l->rate > 0 ? l->rate : 0;
    double beats = SYNTH_LFO_DIVS[l->div < 0 ? 0 : l->div >= LFO_DIVS ? LFO_DIVS - 1 : l->div];
    return (bpm > 0 ? bpm : 120) / 60.0 / beats;
}

static double mod_shape(int shape, double ph, double sh)
{
    switch (shape) {
    case LFO_SHAPE_TRI: return 1 - 4 * fabs(ph - 0.5);
    case LFO_SHAPE_SAW: return 2 * ph - 1;
    case LFO_SHAPE_SQUARE: return ph < 0.5 ? 1 : -1;
    case LFO_SHAPE_SH: return sh;
    default: return sin(2 * PI * ph);
    }
}

static void mod_add(double *target, int which, double amount, double lfo)
{
    if (!which || amount == 0) return;
    switch (which) {
    case LFO_TARGET_PITCH: *target += amount * lfo; break;
    case LFO_TARGET_CUTOFF: *target += amount * lfo; break;
    case LFO_TARGET_PW: *target += amount * lfo; break;
    case LFO_TARGET_VOLUME: *target += amount * lfo; break;
    case LFO_TARGET_PAN: *target += amount * lfo; break;
    case LFO_TARGET_FM: *target += amount * lfo; break;
    }
}

static double mod_env_level(const SynthVoice *v, long pos)
{
    const SynthModEnv *m = &v->p.modenv;
    double a = clampd(m->attack, 0, 20), d = clampd(m->decay, 0, 20), r = clampd(m->release, 0, 20);
    double s = clampd(m->sustain, 0, 1), t = (double)pos / SR, e;
    if (a > 0 && t < a) e = t / a;
    else if (m->release > 0 && (v->mode == 0 ? pos >= v->gate : v->mod_releasing)) e = v->mod_rel_start * (1 - (double)(v->mode == 1 ? v->rel_pos : pos - v->gate) / (r * SR));
    else if (d > 0) e = s + (1 - s) * exp(-(t - a) / (d / 4));
    else e = s;
    return e < 0 ? 0 : e > 1 ? 1 : e;
}

static void voice_common(SynthVoice *v, const SynthPatch *p, double freq, double secs)
{
    if (!sin_ready) synth_init();
    memset(v, 0, sizeof *v);
    v->p = *p;
    v->base = freq;
    v->secs = secs;
    v->bend = 1;
    v->active = freq > 0;
    v->rng = 0x2545F491u;                    /* the same sound every time it's made */
    v->glide = 1 - exp(-1.0 / (0.02 * SR));  /* cutoff and level follow the knobs over ~20 ms */
    v->nv = p->voices < 1 ? 1 : p->voices > SYNTH_UNISON ? SYNTH_UNISON : p->voices;
    for (int k = 0; k < v->nv; k++) {
        double spread = v->nv > 1 ? (double)k / (v->nv - 1) * 2 - 1 : 0;
        v->ratio[k] = pow(2.0, p->detune * spread / 1200.0);
        double pan = clampd(spread * p->width, -1, 1);
        v->gl[k] = sqrt(0.5 * (1 - pan)) / sqrt(v->nv);
        v->gr[k] = sqrt(0.5 * (1 + pan)) / sqrt(v->nv);
        v->ph[k] = v->nv > 1 ? fmod(k * 0.618034, 1.0) : 0;
        v->ph2[k] = fmod(k * 0.381966 + 0.25, 1.0);
    }
    v->pw = p->pw > 0.02 && p->pw < 0.98 ? p->pw : 0.5;
    v->ratio2 = pow(2.0, p->semi2 / 12.0);
    v->filt = p->filter != SF_NONE && p->cutoff > 0;
    v->cur_kq = v->target_kq = 2 - 1.96 * clampd(p->reso, 0, 1);
    v->cur_cut = v->target_cut = v->filt ? p->cutoff : 0;
    v->cur_mix2 = v->target_mix2 = p->mix2;
    v->cur_sub = v->target_sub = p->sub;
    v->cur_noise = v->target_noise = p->noise;
    v->drive_k = 1 + p->drive * 8;
    v->drive_n = tanh(v->drive_k);
    v->hold = 1 + (int)(p->crush * p->crush * 14 * SR / 48000.0);
    v->levels = pow(2.0, 14 - 10 * p->crush);
    v->dc_k = exp(-2 * PI * 8.0 / SR);       /* a DC blocker at 8 Hz */
    v->bursts = p->bursts < 1 ? 1 : p->bursts > 8 ? 8 : p->bursts;
    v->vowel = p->vowel >= 1 && p->vowel <= 5 ? p->vowel : 0;
    v->fscale = pow(2.0, p->fshift / 12.0);
    if (v->vowel) formants_set(&v->form, v->vowel, p->vowel2, 0, v->fscale);
    v->sus = clampd(p->sustain, 0, 1);
    v->dtc = p->decay > 0 ? p->decay / 4 : 0;   /* decay: close to sustain by `decay` seconds */
    v->decay_coef = v->dtc > 0 ? exp(-1.0 / (v->dtc * SR)) : 0;
    v->pitch_mul = 1;
    v->fm_env = p->fm;
    v->gain0 = v->gain1 = 1;
    v->gain_step = 0;
    v->gain_left = 0;
    v->bpm = synth_bpm;
    for (int i = 0; i < 2; i++) {            /* retrigger: phase 0; otherwise each note gets its own phase */
        v->lfo_phase[i] = p->lfo[i].retrigger ? 0 : fmod(v->base * (0.618034 + 0.17 * i), 1.0);
        v->lfo_value[i] = 0;
        v->lfo_sh[i] = 0;
    }
    v->mod_env = 0;
    v->mod_rel_start = 0;
    v->mod_releasing = 0;
}

void synth_voice_init_render(SynthVoice *v, const SynthPatch *p, double freq, double secs, long total)
{
    voice_common(v, p, freq, secs);
    v->mode = 0;
    v->vel = 1;                              /* a whole sound plays at full velocity */
    v->total = total;
    long att = (long)(clampd(p->attack, 0, 20) * SR), rel = (long)(clampd(p->release, 0, 20) * SR);
    if (att > total * 0.9) att = (long)(total * 0.9);
    if (rel > total - att) rel = total - att;
    v->att = att;
    v->rel = rel;
    v->gate = total - rel;
    v->gate_lvl = 0;
}

void synth_voice_init(SynthVoice *v, const SynthPatch *p, double freq, double secs, int note, float vel, int live)
{
    voice_common(v, p, freq, secs);
    v->mode = 1;
    v->live = live;
    v->note = note;
    v->vel = vel;
    v->att = (long)(clampd(p->attack, 0, 20) * SR);
    v->rel = (long)(clampd(p->release, 0, 20) * SR);
    if (v->rel < 64) v->rel = 64;             /* a short fade, never a click */
    v->gate_lvl = 0;
}

void synth_voice_note_off(SynthVoice *v)
{
    if (v->mode != 1 || !v->active || v->releasing) return;
    v->releasing = 1;
    v->rel_pos = 0;
    v->rel_start = v->env;
    v->mod_releasing = 1;
    v->mod_rel_start = v->mod_env;
    if (v->rel < 1) v->active = 0;
}

/* The knobs on a sounding note: cutoff, resonance and the levels glide; the pitch of each oscillator
 * follows at the next block. Wave shapes, the unison count, filter type, envelope times, drive,
 * crush and the voice/formant settings take effect on the next note. */
void synth_voice_update(SynthVoice *v, const SynthPatch *p, double gain)
{
    if (v->mode != 1 || !v->active) return;
    v->bpm = synth_bpm;
    SynthPatch old = v->p;
    v->p = *p;
    v->p.wave = old.wave;
    v->p.wave2 = old.wave2;
    v->p.voices = old.voices;
    v->p.noosc = old.noosc;
    v->p.filter = old.filter;
    v->p.attack = old.attack;
    v->p.decay = old.decay;
    v->p.sustain = old.sustain;
    v->p.release = old.release;
    v->p.drive = old.drive;
    v->p.crush = old.crush;
    v->p.vowel = old.vowel;
    v->p.vowel2 = old.vowel2;
    v->p.vmorph = old.vmorph;
    v->p.fshift = old.fshift;
    v->p.bursts = old.bursts;
    if (p->detune != old.detune || p->width != old.width) {
        for (int k = 0; k < v->nv; k++) {
            double spread = v->nv > 1 ? (double)k / (v->nv - 1) * 2 - 1 : 0;
            v->ratio[k] = pow(2.0, p->detune * spread / 1200.0);
            double pan = clampd(spread * p->width, -1, 1);
            v->gl[k] = sqrt(0.5 * (1 - pan)) / sqrt(v->nv);
            v->gr[k] = sqrt(0.5 * (1 + pan)) / sqrt(v->nv);
        }
    }
    v->ratio2 = pow(2.0, p->semi2 / 12.0);
    v->pw = p->pw > 0.02 && p->pw < 0.98 ? p->pw : 0.5;
    v->target_cut = v->filt && p->filter == old.filter && p->cutoff > 0 ? p->cutoff : v->cur_cut;
    v->target_kq = 2 - 1.96 * clampd(p->reso, 0, 1);
    v->target_mix2 = p->mix2;
    v->target_sub = p->sub;
    v->target_noise = p->noise;
    if (gain != v->gain1) {                  /* ramp from where it is now, over a fixed 256 frames */
        v->gain1 = gain;
        v->gain_left = 256;
        v->gain_step = (v->gain1 - v->gain0) / 256.0;
    }
}

void synth_voice_render(SynthVoice *v, float *out, int n, int add)
{
    int i = 0;
    int newmod = synth_mod_used(&v->p);
    double mod_pitch = 0, mod_cut = 0, mod_pw = 0, mod_vol = 0, mod_pan = 0, mod_fm = 0;
    for (; i < n && v->active; i++) {
        long pos = v->pos;
        double t = (double)pos / SR;
        if (newmod && (pos & 7) == 0) {           /* control rate: LFOs and the mod envelope */
            mod_pitch = mod_cut = mod_pw = mod_vol = mod_pan = mod_fm = 0;
            for (int k = 0; k < 2; k++) {
                const SynthLfo *l = &v->p.lfo[k];
                if (!l->target || l->depth == 0) continue;
                double rate = mod_rate_hz(l, v->bpm);
                double ph = v->lfo_phase[k] + rate * 8.0 / SR;
                if (ph >= 1) {
                    ph -= floor(ph);
                    v->lfo_sh[k] = white(v);
                }
                v->lfo_phase[k] = ph;
                double fade = l->fade > 0 ? fmin(1, (t - (double)v->att / SR) / l->fade) : 1;
                if (fade < 0) fade = 0;
                v->lfo_value[k] = mod_shape(l->shape, ph, v->lfo_sh[k]) * fade;
                mod_add(&mod_pitch, l->target == LFO_TARGET_PITCH, l->depth, v->lfo_value[k]);
                mod_add(&mod_cut, l->target == LFO_TARGET_CUTOFF, l->depth, v->lfo_value[k]);
                mod_add(&mod_pw, l->target == LFO_TARGET_PW, l->depth, v->lfo_value[k]);
                mod_add(&mod_vol, l->target == LFO_TARGET_VOLUME, l->depth, v->lfo_value[k]);
                mod_add(&mod_pan, l->target == LFO_TARGET_PAN, l->depth, v->lfo_value[k]);
                mod_add(&mod_fm, l->target == LFO_TARGET_FM, l->depth, v->lfo_value[k]);
            }
            if (v->mode == 0 && pos < v->gate) v->mod_rel_start = mod_env_level(v, pos);
            v->mod_env = mod_env_level(v, pos);
            double me = v->mod_env;
            if (v->p.modenv.bipolar) me = me * 2 - 1;
            mod_add(&mod_pitch, v->p.modenv.target == LFO_TARGET_PITCH, v->p.modenv.amount, me);
            mod_add(&mod_cut, v->p.modenv.target == LFO_TARGET_CUTOFF, v->p.modenv.amount, me);
            mod_add(&mod_pw, v->p.modenv.target == LFO_TARGET_PW, v->p.modenv.amount, me);
            mod_add(&mod_vol, v->p.modenv.target == LFO_TARGET_VOLUME, v->p.modenv.amount, me);
            mod_add(&mod_pan, v->p.modenv.target == LFO_TARGET_PAN, v->p.modenv.amount, me);
            mod_add(&mod_fm, v->p.modenv.target == LFO_TARGET_FM, v->p.modenv.amount, me);
        }
        v->cur_cut += (v->target_cut - v->cur_cut) * v->glide;
        v->cur_kq += (v->target_kq - v->cur_kq) * v->glide;
        v->cur_mix2 += (v->target_mix2 - v->cur_mix2) * v->glide;
        v->cur_sub += (v->target_sub - v->cur_sub) * v->glide;
        v->cur_noise += (v->target_noise - v->cur_noise) * v->glide;
        /* The LFO is only needed every 8 samples for the filter; with no vibrato, computing it
         * that often is the same sound for much less work. (Vibrato needs it every sample.) */
        double lfo;
        if (v->p.vibrato > 0) lfo = v->mode == 1 ? fast_sin(v->p.lfo_hz * t) : sin(2 * PI * v->p.lfo_hz * t);
        else {
            if ((pos & 7) == 0) v->lfo = v->mode == 1 ? fast_sin(v->p.lfo_hz * t) : sin(2 * PI * v->p.lfo_hz * t);
            lfo = v->lfo;
        }
        double f = v->base * v->bend;
        if (v->mode == 0) {                  /* the offline render: exactly as 0.11 */
            double semis = 0;
            if (v->p.pitch_drop != 0 && v->p.pitch_time > 0) semis += v->p.pitch_drop * exp(-t / v->p.pitch_time);
            semis += v->p.psweep * t / v->secs;
            if (v->p.vibrato > 0) semis += v->p.vibrato / 100.0 * lfo * fmin(1, t / 0.25);
            if (v->p.pitch_drop != 0 || v->p.psweep != 0 || v->p.vibrato > 0) f *= pow(2.0, semis / 12.0);
        } else if (v->p.pitch_drop != 0 || v->p.psweep != 0 || v->p.vibrato > 0) {
            if ((pos & 7) == 0) {            /* live: the pitch factor at control rate */
                double semis = 0;
                if (v->p.pitch_drop != 0 && v->p.pitch_time > 0) semis += v->p.pitch_drop * exp(-t / v->p.pitch_time);
                semis += v->p.psweep * t / v->secs;
                if (v->p.vibrato > 0) semis += v->p.vibrato / 100.0 * lfo * fmin(1, t / 0.25);
                v->pitch_mul = exp2(semis / 12.0);
            }
            f *= v->pitch_mul;
        }
        if (newmod && mod_pitch != 0) f *= exp2(mod_pitch / 12.0);
        if (f > SR * 0.45) f = SR * 0.45;
        double dt = f / SR;

        double pm = 0;                           /* phase modulation, in cycles */
        if (v->p.fm > 0 || (newmod && mod_fm != 0)) {
            double idx;
            if (v->mode == 1) {                  /* live: the FM decay at control rate */
                if ((pos & 7) == 0) v->fm_env = v->p.fm * (v->p.fm_decay > 0 ? exp(-t / v->p.fm_decay) : 1);
                idx = v->fm_env;
            } else idx = v->p.fm * (v->p.fm_decay > 0 ? exp(-t / v->p.fm_decay) : 1);
            if (newmod && mod_fm != 0) idx += mod_fm;
            v->phm += dt * (v->p.fm_ratio > 0 ? v->p.fm_ratio : 1);
            if (v->phm >= 1) v->phm -= floor(v->phm);
            pm = idx * (v->mode == 1 ? fast_sin(v->phm) : sin(2 * PI * v->phm)) / (2 * PI);
        }
        double L = 0, R = 0;
        double pw = v->pw;
        if (newmod && mod_pw != 0) pw = clampd(v->pw + mod_pw, 0.02, 0.98);
        if (!v->p.noosc) {
            for (int k = 0; k < v->nv; k++) {
                double dv = dt * v->ratio[k], p = v->ph[k] + pm;
                if (pm == 0) { if (p >= 1) p -= 1; }
                else p -= floor(p);
                double x = osc(v->p.wave, p, dv, pw, v->mode == 1);
                if (v->cur_mix2 > 0) {
                    double p2 = v->ph2[k] + pm;
                    if (pm == 0) { if (p2 >= 1) p2 -= 1; }
                    else p2 -= floor(p2);
                    x += v->cur_mix2 * osc(v->p.wave2, p2, dv * v->ratio2, pw, v->mode == 1);
                    v->ph2[k] += dv * v->ratio2;
                    if (v->ph2[k] >= 1) v->ph2[k] -= 1;
                    if (v->ph2[k] >= 1) v->ph2[k] -= 1;
                    if (v->ph2[k] >= 1) v->ph2[k] -= 1;
                    if (v->ph2[k] >= 1) v->ph2[k] -= 1;
                    if (v->ph2[k] >= 1) v->ph2[k] -= floor(v->ph2[k]);
                }
                L += x * v->gl[k];
                R += x * v->gr[k];
                v->ph[k] += dv;
                if (v->ph[k] >= 1) v->ph[k] -= 1;
            }
        }
        double mono = 0;
        if (v->cur_sub > 0) {
            mono += v->cur_sub * (v->mode == 1 ? fast_sin(v->phs) : sin(2 * PI * v->phs));
            v->phs += dt / 2;
            if (v->phs >= 1) v->phs -= 1;
        }
        if (v->cur_noise > 0) {
            double tn = t;
            for (int b = v->bursts - 1; b > 0; b--)
                if (t >= b * 0.011) {
                    tn = t - b * 0.011;
                    break;
                }
            mono += v->cur_noise * white(v) * (v->p.noise_decay > 0 ? exp(-tn / v->p.noise_decay) : 1);
        }
        L += mono;
        R += mono;

        if (v->vowel) {                          /* the voice: the vowel's formants */
            if ((pos & 15) == 0 && v->p.vowel2 >= 1 && v->p.vowel2 <= 5) {
                double mix = v->p.vmorph > 0 ? 0.5 - 0.5 * cos(2 * PI * v->p.vmorph * t) : fmin(1, t / v->secs * 1.6);
                formants_set(&v->form, v->vowel, v->p.vowel2, mix, v->fscale);
            }
            L = formants_run(&v->form, 0, L);
            R = formants_run(&v->form, 1, R);
        }

        if (v->filt) {
            if ((pos & (v->mode == 1 ? 15 : 7)) == 0) {
                double oct = v->p.fsweep * t / v->secs + v->p.wobble * lfo;
                if (newmod && mod_cut != 0) oct += mod_cut;
                if (v->p.fenv != 0 && v->p.fdecay > 0) oct += v->p.fenv * exp(-t / (v->p.fdecay / 3));
                double fc = clampd(v->cur_cut * (v->mode == 1 ? exp2(oct) : pow(2.0, oct)), 20, SR * 0.45);
                double g = v->mode == 1 ? fast_tan(PI * fc / SR) : tan(PI * fc / SR);
                v->a1 = 1 / (1 + g * (g + v->cur_kq));
                v->a2 = g * v->a1;
                v->a3 = g * v->a2;
            }
            double io[2] = {L, R};
            for (int c = 0; c < 2; c++) {
                double v3 = io[c] - v->s2[c], v1 = v->a1 * v->s1[c] + v->a2 * v3, v2 = v->s2[c] + v->a2 * v->s1[c] + v->a3 * v3;
                v->s1[c] = 2 * v1 - v->s1[c];
                v->s2[c] = 2 * v2 - v->s2[c];
                io[c] = v->p.filter == SF_LOW ? v2 : v->p.filter == SF_HIGH ? io[c] - v->cur_kq * v1 - v2 : v1 * v->cur_kq;
            }
            L = io[0];
            R = io[1];
        }
        if (v->p.drive > 0) {
            if (v->mode == 1) {
                L = fast_tanh(L * v->drive_k) / v->drive_n;
                R = fast_tanh(R * v->drive_k) / v->drive_n;
            } else {
                L = tanh(L * v->drive_k) / v->drive_n;
                R = tanh(R * v->drive_k) / v->drive_n;
            }
        }

        double env;                              /* offline: attack, decay to sustain, release over its tail */
        if (v->mode == 0) {
            if (pos < v->att) env = (double)pos / v->att;
            else if (pos < v->gate) env = v->dtc > 0 ? v->sus + (1 - v->sus) * exp(-(t - (double)v->att / SR) / v->dtc) : v->sus;
            else {
                double r = v->rel > 0 ? 1 - (double)(pos - v->gate) / v->rel : 0;
                env = v->gate_lvl * r * r;
            }
            if (pos < v->gate) v->gate_lvl = env;    /* where the release starts from */
            long left = v->total - 1 - pos;          /* never end on a click */
            if (left < 64) env *= left / 64.0;
        } else if (v->releasing) {               /* a played note: release from where it was */
            double r = v->rel > 0 ? 1 - (double)v->rel_pos / v->rel : 0;
            env = v->rel_start * r * r;   /* from the level at note-off, not compounding */
            if (++v->rel_pos >= v->rel) v->active = 0;
        } else if (pos <= v->att) {
            env = v->att > 0 ? (double)pos / v->att : 1.0;
            v->env = env;
        } else {                                 /* the same decay, one multiplier a sample */
            v->env = v->sus + (v->env - v->sus) * v->decay_coef;
            env = v->env;
        }
        v->env = env;
        int let_go = v->mode == 1 && !v->releasing && v->sus < 1e-4 && pos >= v->att && env < 3.2e-5;
        if (newmod && mod_vol != 0) {
            double k = 1 + mod_vol;
            if (k < 0) k = 0;
            L *= k;
            R *= k;
        }
        L *= env;
        R *= env;
        if (newmod && mod_pan != 0) {
            double p = clampd(mod_pan, -1, 1);
            L *= sqrt(1 - p);           /* equal power around the centre: no level drop when it's at 0 */
            R *= sqrt(1 + p);
        }

        if (v->p.crush > 0) {
            if (pos % v->hold == 0) {
                v->held[0] = round(L * v->levels) / v->levels;
                v->held[1] = round(R * v->levels) / v->levels;
            }
            L = v->held[0];
            R = v->held[1];
        }
        v->dc_out[0] = L - v->dc_in[0] + v->dc_k * v->dc_out[0];
        v->dc_in[0] = L;
        v->dc_out[1] = R - v->dc_in[1] + v->dc_k * v->dc_out[1];
        v->dc_in[1] = R;
        L = v->dc_out[0];
        R = v->dc_out[1];
        if (v->declick > 0) {                    /* a stolen voice starts without a click */
            double k = 1 - (double)v->declick / 64;
            L *= k;
            R *= k;
            v->declick--;
        }
        double g = v->gain0 * v->vel;
        if (v->gain_left > 0) {
            v->gain0 += v->gain_step;
            if (--v->gain_left == 0) { v->gain0 = v->gain1; v->gain_step = 0; }
        }
        if (v->fade_out > 0) {                   /* the old voice of a steal fades over 64 frames */
            g *= (double)v->fade_out / 64;
            if (--v->fade_out == 0) v->active = 0;
        }
        if (fabs(L) > v->peak) v->peak = fabs(L);
        if (fabs(R) > v->peak) v->peak = fabs(R);
        if (add) {
            out[2 * i] += (float)(L * g);
            out[2 * i + 1] += (float)(R * g);
        } else {
            out[2 * i] = (float)(L * g);
            out[2 * i + 1] = (float)(R * g);
        }
        v->pos++;
        if (let_go) v->active = 0;            /* a held one-shot that has died away frees its voice */
    }
    if (!add)
        for (; i < n; i++) out[2 * i] = out[2 * i + 1] = 0;
    /* (the level ramp advances per sample, not per call: its shape doesn't depend on the block) */
}

void synth_plain(SynthSound *s)
{
    memset(s, 0, sizeof *s);
    for (int i = 0; i < MACROS; i++) s->macro[i] = 0.5;
    s->note = 60;
    s->seconds = 2;
    s->volume = 0.8;
    s->a4 = 440;
    s->patch.wave = SW_SAW;
    s->patch.voices = 2;
    s->patch.detune = 8;
    s->patch.width = 0.6;
    s->patch.filter = SF_LOW;
    s->patch.cutoff = 3000;
    s->patch.reso = 0.2;
    s->patch.attack = 0.005;
    s->patch.decay = 0.4;
    s->patch.sustain = 0.7;
    s->patch.release = 0.25;
}

void track_synth_on(Project *p, int t)
{
    if (!p || t < 0 || t >= p->ntracks) return;
    if (!p->tracks[t].synth_sound.seconds) synth_plain(&p->tracks[t].synth_sound);
    if (!p->tracks[t].synth) p->tracks[t].synth_prev_instrument = p->tracks[t].instrument;
    p->tracks[t].synth = 1;
    p->tracks[t].instrument = 0;             /* one instrument at a time: the Synth plays the notes */
    p->tracks[t].sf = NULL;
    p->tracks[t].sf_path[0] = 0;
    p->tracks[t].sf_kind = 0;
}

void track_synth_off(Project *p, int t)
{
    if (!p || t < 0 || t >= p->ntracks) return;
    p->tracks[t].synth = 0;
    if (p->tracks[t].synth_prev_instrument) {
        p->tracks[t].instrument = p->tracks[t].synth_prev_instrument;
        p->tracks[t].synth_prev_instrument = 0;
    }
}

float *render_synth(const SynthSound *s, long *frames)
{
    SynthPatch q;
    synth_sound_patch(s, &q);
    double secs = clampd(s->seconds, 0.05, 30);
    long n = (long)(secs * SR);
    float *d = calloc((size_t)n * 2, sizeof(float));
    if (!d) return NULL;

    double base = tuning_hz_current(s->a4, s->note);
    SynthVoice v;
    synth_voice_init_render(&v, &q, base, secs, n);
    synth_voice_render(&v, d, (int)n, 0);

    double peak = v.peak;
    if (peak > 1e-9) {                           /* the same loudness for every preset: the trim is for
                                                  * the live path, which has no peak to normalise to */
        float g = (float)(0.8 * clampd(s->volume, 0, 1) / peak);
        for (long i = 0; i < 2 * n; i++) d[i] *= g;
    }
    *frames = n;
    return d;
}

int sample_generate_synth(Project *p, const SynthSound *s, const char *name)
{
    long n;
    synth_set_bpm(p->bpm);
    float *d = render_synth(s, &n);
    if (!d) return -1;
    int idx = sample_add(p, name, d, n);
    if (idx >= 0) {
        p->samples[idx].synth = 1;
        p->samples[idx].syn = *s;
    }
    return idx;
}

/* ---- the patch as text, for project files: name=value pairs, zeros left out, so files stay
 * readable and later versions can add fields */

#define PATCH_INTS(X) X(wave) X(noosc) X(wave2) X(voices) X(bursts) X(filter) X(vowel) X(vowel2)
#define PATCH_DOUBLES(X)                                                                                 \
    X(semi2) X(mix2) X(detune) X(width) X(pw) X(sub) X(noise) X(noise_decay) X(fm) X(fm_ratio) X(fm_decay) \
    X(pitch_drop) X(pitch_time) X(psweep) X(vibrato) X(lfo_hz) X(cutoff) X(reso) X(fenv) X(fdecay)       \
    X(fsweep) X(wobble) X(attack) X(decay) X(sustain) X(release) X(drive) X(crush) X(vmorph) X(fshift) X(trim)

void synth_patch_text(const SynthPatch *p, char *buf, size_t n)
{
    size_t k = 0;
    buf[0] = 0;
#define PUT_I(f)                                                                     \
    if (p->f && k < n) k += (size_t)snprintf(buf + k, n - k, " " #f "=%d", p->f);
#define PUT_D(f)                                                                     \
    if (p->f != 0 && k < n) k += (size_t)snprintf(buf + k, n - k, " " #f "=%.9g", p->f);
    PATCH_INTS(PUT_I)
    PATCH_DOUBLES(PUT_D)
#undef PUT_I
#undef PUT_D
    for (int i = 0; i < 2; i++) {
        int used = p->lfo[i].target || p->lfo[i].shape || p->lfo[i].sync || p->lfo[i].retrigger || p->lfo[i].div ||
                   p->lfo[i].rate || p->lfo[i].depth || p->lfo[i].fade;
        if (!used) continue;
        if (k < n) k += (size_t)snprintf(buf + k, n - k,
            " lfo%d_target=%d lfo%d_shape=%d lfo%d_sync=%d lfo%d_div=%d lfo%d_retrig=%d"
            " lfo%d_rate=%.9g lfo%d_depth=%.9g lfo%d_fade=%.9g",
            i + 1, p->lfo[i].target, i + 1, p->lfo[i].shape, i + 1, p->lfo[i].sync,
            i + 1, p->lfo[i].div, i + 1, p->lfo[i].retrigger, i + 1, p->lfo[i].rate,
            i + 1, p->lfo[i].depth, i + 1, p->lfo[i].fade);
    }
    if (p->modenv.target || p->modenv.bipolar || p->modenv.attack || p->modenv.decay ||
        p->modenv.sustain || p->modenv.release || p->modenv.amount) {
        if (k < n) k += (size_t)snprintf(buf + k, n - k,
            " mod_target=%d mod_bipolar=%d mod_attack=%.9g mod_decay=%.9g mod_sustain=%.9g mod_release=%.9g mod_amount=%.9g",
            p->modenv.target, p->modenv.bipolar, p->modenv.attack, p->modenv.decay,
            p->modenv.sustain, p->modenv.release, p->modenv.amount);
    }
}

void synth_patch_parse(const char *s, SynthPatch *p)
{
    memset(p, 0, sizeof *p);
    while (*s) {
        while (*s == ' ') s++;
        const char *eq = strchr(s, '=');
        if (!eq) break;
        size_t len = (size_t)(eq - s);
        char *end;
        double v = strtod(eq + 1, &end);
        if (end == eq + 1) break;
#define GET_I(f) if (len == sizeof #f - 1 && !strncmp(s, #f, len)) p->f = (int)v;
#define GET_D(f) if (len == sizeof #f - 1 && !strncmp(s, #f, len)) p->f = v;
        PATCH_INTS(GET_I)
        PATCH_DOUBLES(GET_D)
#undef GET_I
#undef GET_D
        for (int i = 0; i < 2; i++) {
            char key[32];
#define LK(suffix) (snprintf(key, sizeof key, "lfo%d_" suffix, i + 1), (int)strlen(key))
#define GET_LI(suffix, field) if (len == (size_t)LK(suffix) && !strncmp(s, key, len)) p->lfo[i].field = (int)v;
#define GET_LD(suffix, field) if (len == (size_t)LK(suffix) && !strncmp(s, key, len)) p->lfo[i].field = v;
            GET_LI("target", target) GET_LI("shape", shape) GET_LI("sync", sync)
            GET_LI("div", div) GET_LI("retrig", retrigger)
            GET_LD("rate", rate) GET_LD("depth", depth) GET_LD("fade", fade)
#undef LK
#undef GET_LI
#undef GET_LD
        }
        if (len == 10 && !strncmp(s, "mod_target", len)) p->modenv.target = (int)v;
        else if (len == 11 && !strncmp(s, "mod_bipolar", len)) p->modenv.bipolar = (int)v;
        else if (len == 10 && !strncmp(s, "mod_attack", len)) p->modenv.attack = v;
        else if (len == 9 && !strncmp(s, "mod_decay", len)) p->modenv.decay = v;
        else if (len == 11 && !strncmp(s, "mod_sustain", len)) p->modenv.sustain = v;
        else if (len == 11 && !strncmp(s, "mod_release", len)) p->modenv.release = v;
        else if (len == 10 && !strncmp(s, "mod_amount", len)) p->modenv.amount = v;
        s = end;
    }
    if (p->wave < 0 || p->wave >= SW_COUNT) p->wave = SW_SAW;
    if (p->wave2 < 0 || p->wave2 >= SW_COUNT) p->wave2 = SW_SAW;
    if (p->filter < SF_NONE || p->filter > SF_BAND) p->filter = SF_NONE;
    if (p->vowel < 0 || p->vowel > 5) p->vowel = 0;
    if (p->vowel2 < 0 || p->vowel2 > 5) p->vowel2 = 0;
    for (int i = 0; i < 2; i++) {
        if (p->lfo[i].target < 0 || p->lfo[i].target >= LFO_TARGETS) p->lfo[i].target = LFO_TARGET_OFF;
        if (p->lfo[i].shape < 0 || p->lfo[i].shape >= LFO_SHAPES) p->lfo[i].shape = LFO_SHAPE_SINE;
        if (p->lfo[i].div < 0 || p->lfo[i].div >= LFO_DIVS) p->lfo[i].div = 0;
        p->lfo[i].sync = p->lfo[i].sync != 0;
        p->lfo[i].retrigger = p->lfo[i].retrigger != 0;
    }
    if (p->modenv.target < 0 || p->modenv.target >= LFO_TARGETS) p->modenv.target = LFO_TARGET_OFF;
    p->modenv.bipolar = p->modenv.bipolar != 0;
}
