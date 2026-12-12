/* SPDX-License-Identifier: MIT */
/* tinydaw: the C face of the vendored WORLD resynthesizer.
 *
 * The Natural singer analyses one spoken word at a time and resynthesizes it from that analysis,
 * so the words keep their formants and their voiced/unvoiced pattern (consonants stay consonants).
 * The bridge lives in world_bridge.cpp; C code only needs this header. */
#ifndef TINYDAW_WORLD_BRIDGE_H
#define TINYDAW_WORLD_BRIDGE_H

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    int frames, bins, fft_size, rate;
    double *f0, *sp, *ap;            /* frames; sp/ap frames*bins */
} WorldFrames;

/* Analysis for the Natural path: harvest + stonemask + cheaptrick + d4c.  Free with world_frames_free. */
int world_analyze(const float *in, int n, int rate, WorldFrames *out);
void world_frames_free(WorldFrames *w);
/* Synthesis from caller-edited arrays; output is mono at `rate`, malloc'd. */
int world_synthesize(const double *f0, int frames, const double *sp, const double *ap,
                     int bins, int fft_size, int rate, float **out);

#define WORLD_FRAME_MS 5.0

#ifdef __cplusplus
}
#endif

#endif
