/* SPDX-License-Identifier: MIT
 * Native DSP kernels for tdaw-random.
 *
 * These replace the three hottest Python loops in the standalone renderer:
 *   - the two-stage moving-average low-pass,
 *   - the block compressor detector,
 *   - the early-reflection reverb tap network.
 *
 * Audio is interleaved float32, channels=1 or 2.  All functions return 0 on
 * success and non-zero if an allocation failed; the Python side falls back to
 * the NumPy implementation in that case.
 */

#include <math.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

static inline int imin(int a, int b) { return a < b ? a : b; }
static inline int imax(int a, int b) { return a > b ? a : b; }

/* Two passes of the centred rectangular filter used by the old
 * np.convolve(x, ones(k)/k, "same") code.  Prefix sums keep it O(n). */
int tdaw_box_mean2(const float *x, float *out, int n, int ch, int k)
{
    if (n <= 0 || ch <= 0) return 0;
    if (k <= 1) {
        memcpy(out, x, (size_t)n * (size_t)ch * sizeof(float));
        return 0;
    }
    float *a = (float *)malloc((size_t)n * (size_t)ch * sizeof(float));
    float *b = (float *)malloc((size_t)n * (size_t)ch * sizeof(float));
    double *pref = (double *)malloc(((size_t)n + 1) * sizeof(double));
    if (!a || !b || !pref) {
        free(a); free(b); free(pref);
        return 1;
    }
    const int off = (k - 1) / 2;
    for (int c = 0; c < ch; c++) {
        pref[0] = 0.0;
        for (int i = 0; i < n; i++)
            pref[i + 1] = pref[i] + (double)x[(size_t)i * ch + c];
        for (int i = 0; i < n; i++) {
            int lo = i + off - k + 1;
            int hi = i + off;
            if (lo < 0) lo = 0;
            if (hi >= n) hi = n - 1;
            a[(size_t)i * ch + c] = (float)((pref[hi + 1] - pref[lo]) / (double)k);
        }
    }
    for (int c = 0; c < ch; c++) {
        pref[0] = 0.0;
        for (int i = 0; i < n; i++)
            pref[i + 1] = pref[i] + (double)a[(size_t)i * ch + c];
        for (int i = 0; i < n; i++) {
            int lo = i + off - k + 1;
            int hi = i + off;
            if (lo < 0) lo = 0;
            if (hi >= n) hi = n - 1;
            b[(size_t)i * ch + c] = (float)((pref[hi + 1] - pref[lo]) / (double)k);
        }
    }
    memcpy(out, b, (size_t)n * (size_t)ch * sizeof(float));
    free(a); free(b); free(pref);
    return 0;
}

/* The same detector shape as the Python compressor: peak of both channels
 * per 64-sample block, one-pole attack/release in dB, then per-sample gain. */
int tdaw_compress(const float *x, float *out, int n, int ch, float sr,
                  float thresh, float ratio, float attack_ms,
                  float release_ms, float makeup_db, int hop)
{
    if (n <= 0 || ch <= 0 || hop <= 0) return 0;
    int nb = (n + hop - 1) / hop;
    float *peak = (float *)calloc((size_t)nb, sizeof(float));
    float *gain = (float *)malloc((size_t)nb * sizeof(float));
    if (!peak || !gain) {
        free(peak); free(gain);
        return 1;
    }
    for (int b = 0; b < nb; b++) {
        int a = b * hop;
        int e = imin(n, a + hop);
        float p = 0.0f;
        for (int i = a; i < e; i++) {
            for (int c = 0; c < ch; c++) {
                float v = fabsf(x[(size_t)i * ch + c]);
                if (v > p) p = v;
            }
        }
        peak[b] = p;
    }
    const double att = exp(-(double)hop / (fmax(0.1, (double)attack_ms) * 0.001 * (double)sr));
    const double rel = exp(-(double)hop / (fmax(1.0, (double)release_ms) * 0.001 * (double)sr));
    const double r = fmax(1.0, (double)ratio);
    const double makeup = pow(10.0, (double)makeup_db / 20.0);
    double env = 0.0;
    for (int b = 0; b < nb; b++) {
        double p = (double)peak[b];
        double db = p > 1e-9 ? 20.0 * log10(p) : -180.0;
        double over = db - (double)thresh;
        double want = over > 0.0 ? over * (1.0 - 1.0 / r) : 0.0;
        env = want + (env - want) * (want > env ? att : rel);
        gain[b] = (float)(pow(10.0, -env / 20.0) * makeup);
    }
    for (int i = 0; i < n; i++) {
        float g = gain[i / hop];
        for (int c = 0; c < ch; c++)
            out[(size_t)i * ch + c] = x[(size_t)i * ch + c] * g;
    }
    free(peak); free(gain);
    return 0;
}

/* Direct sparse-tap early reflections.  This is deliberately the original
 * topology: each channel's taps plus the two 0.10 cross-feed taps. */
int tdaw_reverb_add(const float *x, float *out, int n, int ch,
                    const int *delays0, const int *delays1,
                    const float *gains, int ntap,
                    int cross0, int cross1)
{
    if (n <= 0 || ch < 2 || ntap < 0) return 0;
    memset(out, 0, (size_t)n * (size_t)ch * sizeof(float));
    for (int i = 0; i < ntap; i++) {
        int d = delays0[i];
        if (d < 1) d = 1;
        if (d >= n) d = n - 1;
        float g = gains[i];
        for (int j = d; j < n; j++)
            out[(size_t)j * ch + 0] += x[(size_t)(j - d) * ch + 0] * g;
    }
    for (int i = 0; i < ntap; i++) {
        int d = delays1[i];
        if (d < 1) d = 1;
        if (d >= n) d = n - 1;
        float g = gains[i];
        for (int j = d; j < n; j++)
            out[(size_t)j * ch + 1] += x[(size_t)(j - d) * ch + 1] * g;
    }
    if (cross0 > 0 && cross0 < n) {
        for (int j = cross0; j < n; j++)
            out[(size_t)j * ch + 0] += 0.10f * out[(size_t)(j - cross0) * ch + 1];
    }
    if (cross1 > 0 && cross1 < n) {
        for (int j = cross1; j < n; j++)
            out[(size_t)j * ch + 1] += 0.10f * out[(size_t)(j - cross1) * ch + 0];
    }
    return 0;
}
