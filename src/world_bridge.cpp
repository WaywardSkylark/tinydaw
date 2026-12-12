/* SPDX-License-Identifier: MIT */
/* tinydaw: the Natural singer's WORLD analysis/resynthesis.
 *
 * The Natural singer speaks one word at a time, then this bridge analyses that word once (pitch,
 * spectral envelope, aperiodicity) and resynthesizes the caller's edited frames.  The C caller
 * splits the word, repeats or skips its vowel to fill the note, and supplies the sung pitch.
 * Spectral envelopes are copied, so formants are preserved. */
#include "world_bridge.h"

#include <cmath>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <vector>

#include "world/cheaptrick.h"
#include "world/d4c.h"
#include "world/harvest.h"
#include "world/synthesis.h"

extern "C" int world_analyze(const float *in, int n, int rate, WorldFrames *out)
{
    if (out) std::memset(out, 0, sizeof *out);
    if (!in || !out || n < 64 || rate < 8000) return -1;
    try {
        std::vector<double> x(static_cast<size_t>(n));
        for (int i = 0; i < n; ++i) {
            if (!std::isfinite(in[i])) return -1;
            x[i] = in[i];
        }
        HarvestOption ho;
        InitializeHarvestOption(&ho);
        ho.frame_period = WORLD_FRAME_MS;
        const int frames = GetSamplesForHarvest(rate, n, ho.frame_period);
        std::vector<double> t(static_cast<size_t>(frames)), f0(static_cast<size_t>(frames));
        Harvest(x.data(), n, rate, &ho, t.data(), f0.data());
        CheapTrickOption co;
        InitializeCheapTrickOption(rate, &co);
        const int fft = GetFFTSizeForCheapTrick(rate, &co);
        co.fft_size = fft;
        const int bins = fft / 2 + 1;
        double *sp = static_cast<double *>(std::malloc(static_cast<size_t>(frames) * bins * sizeof(double)));
        double *ap = static_cast<double *>(std::malloc(static_cast<size_t>(frames) * bins * sizeof(double)));
        double *f0o = static_cast<double *>(std::malloc(static_cast<size_t>(frames) * sizeof(double)));
        std::vector<double *> spp(static_cast<size_t>(frames)), app(static_cast<size_t>(frames));
        if (!sp || !ap || !f0o) { std::free(sp); std::free(ap); std::free(f0o); return -1; }
        for (int i = 0; i < frames; ++i) { spp[i] = sp + static_cast<size_t>(i) * bins; app[i] = ap + static_cast<size_t>(i) * bins; }
        CheapTrick(x.data(), n, rate, t.data(), f0.data(), frames, &co, spp.data());
        D4COption d4;
        InitializeD4COption(&d4);
        D4C(x.data(), n, rate, t.data(), f0.data(), frames, fft, &d4, app.data());
        for (int i = 0; i < frames; ++i) f0o[i] = f0[i];
        out->frames = frames; out->bins = bins; out->fft_size = fft; out->rate = rate;
        out->f0 = f0o; out->sp = sp; out->ap = ap;
        return 0;
    } catch (...) { return -1; }
}

extern "C" void world_frames_free(WorldFrames *w)
{
    if (!w) return;
    std::free(w->f0); std::free(w->sp); std::free(w->ap);
    std::memset(w, 0, sizeof *w);
}

extern "C" int world_synthesize(const double *f0, int frames, const double *sp, const double *ap,
                                int bins, int fft_size, int rate, float **out)
{
    if (out) *out = NULL;
    if (!f0 || !sp || !ap || !out || frames < 2 || bins < 2 || rate < 8000) return -1;
    try {
        std::vector<double *> spp(static_cast<size_t>(frames)), app(static_cast<size_t>(frames));
        for (int i = 0; i < frames; ++i) { spp[i] = const_cast<double *>(sp) + static_cast<size_t>(i) * bins;
                                           app[i] = const_cast<double *>(ap) + static_cast<size_t>(i) * bins; }
        const long long y_ll = static_cast<long long>(frames) * rate * WORLD_FRAME_MS / 1000.0;
        if (y_ll <= 0 || y_ll > std::numeric_limits<int>::max()) return -1;
        const int y_length = static_cast<int>(y_ll);
        std::vector<double> y(static_cast<size_t>(y_length));
        Synthesis(const_cast<double *>(f0), frames, spp.data(), app.data(), fft_size, WORLD_FRAME_MS,
                  rate, y_length, y.data());
        float *res = static_cast<float *>(std::malloc(static_cast<size_t>(y_length) * sizeof(float)));
        if (!res) return -1;
        for (int i = 0; i < y_length; ++i) { if (!std::isfinite(y[i])) { std::free(res); return -1; } res[i] = static_cast<float>(y[i]); }
        *out = res;
        return y_length;
    } catch (...) { return -1; }
}
