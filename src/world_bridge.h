/* SPDX-License-Identifier: MIT */
/* tinydaw: the C face of the vendored WORLD resynthesizer.
 *
 * WORLD analyses one continuous phrase and resynthesizes it from that analysis, so the words keep
 * their formants and their voiced/unvoiced pattern (consonants stay consonants).  The bridge lives in
 * world_bridge.cpp; C code only needs this header. */
#ifndef TINYDAW_WORLD_BRIDGE_H
#define TINYDAW_WORLD_BRIDGE_H

#ifdef __cplusplus
extern "C" {
#endif

/* One WORLD frame is 5 ms.  target_f0 holds one frequency per output frame (Hz), 0 where the caller
 * has no pitch; the bridge only applies it where the input analysis found a voiced frame.  The
 * returned buffer is mono at `rate`, malloc'd (free it with free()), and its length in samples is
 * returned.  Returns -1 on bad arguments, out of memory, or if synthesis failed. */
int world_sing(const float *in, int n, int rate, const double *target_f0, int out_frames, float **out);

#define WORLD_FRAME_MS 5.0

#ifdef __cplusplus
}
#endif

#endif
