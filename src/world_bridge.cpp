/* SPDX-License-Identifier: MIT */
/* tinydaw: one continuous WORLD analysis/resynthesis of a spoken phrase.
 *
 * The Clear singer speaks the whole line, then this bridge finds the source pitch, spectral
 * envelope and aperiodicity once, makes an output frame for every 5 ms of the line, and asks WORLD
 * to synthesize.  The output-to-input frame map keeps unvoiced runs (consonants) at their natural
 * speed and spends the rest of the line on voiced runs (vowels); when a line is shorter than the
 * speech everything is compressed together.  The input F0 mask decides voiced vs unvoiced, so a
 * consonant never becomes a sung vowel.  Spectral envelopes are copied, so formants are preserved.
 * The C caller supplies the sung pitch per output frame. */
#include "world_bridge.h"

#include <cmath>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <new>
#include <vector>

#include "world/cheaptrick.h"
#include "world/d4c.h"
#include "world/dio.h"
#include "world/harvest.h"
#include "world/stonemask.h"
#include "world/synthesis.h"

namespace {

struct Run {
    int in_start;
    int in_len;
    int out_len;
    bool voiced;
};

int clamp_int(long v, int lo, int hi)
{
    if (v < lo) return lo;
    if (v > hi) return hi;
    return static_cast<int>(v);
}

/* Decide how many output frames each run of voiced or unvoiced input frames gets.  The common
 * case is a line longer than the phrase: consonants keep one frame each, and the extra time is
 * shared among the voiced runs in proportion to their input length. */
void allocate_runs(std::vector<Run> *runs, int out_frames, int in_frames, int voiced_frames)
{
    const int nr = static_cast<int>(runs->size());
    const int unvoiced_frames = in_frames - voiced_frames;
    const bool keep_consonants = out_frames >= in_frames && voiced_frames > 0 && unvoiced_frames > 0;
    const double voiced_scale = keep_consonants
        ? 1.0 + static_cast<double>(out_frames - in_frames) / voiced_frames
        : static_cast<double>(out_frames) / in_frames;

    int assigned = 0;
    for (int r = 0; r < nr; ++r) {
        Run &run = (*runs)[r];
        const double scale = (keep_consonants && !run.voiced)
            ? 1.0
            : (keep_consonants ? voiced_scale : static_cast<double>(out_frames) / in_frames);
        run.out_len = clamp_int(static_cast<long>(std::floor(run.in_len * scale + 0.5)), 1,
                                out_frames > 0 ? out_frames : 1);
        assigned += run.out_len;
    }

    /* Rounding and the one-frame minimum can miss the target by a few frames.  Give the correction
     * to the longest run, which can absorb it without a visible change of speed. */
    while (assigned != out_frames && nr > 0) {
        int best = 0;
        for (int r = 1; r < nr; ++r)
            if ((*runs)[r].out_len > (*runs)[best].out_len) best = r;
        if (assigned < out_frames) {
            (*runs)[best].out_len++;
            assigned++;
        } else {
            int pick = -1;
            for (int r = 0; r < nr; ++r)
                if ((*runs)[r].out_len > 1 &&
                    (pick < 0 || (*runs)[r].out_len > (*runs)[pick].out_len)) pick = r;
            if (pick < 0) break;
            (*runs)[pick].out_len--;
            assigned--;
        }
    }
}

void build_frame_map(const std::vector<double> &f0_in, int out_frames, std::vector<int> *map)
{
    const int in_frames = static_cast<int>(f0_in.size());
    map->assign(static_cast<size_t>(out_frames), 0);
    if (out_frames <= 0 || in_frames <= 0) return;

    std::vector<Run> runs;
    int voiced_frames = 0;
    for (int a = 0; a < in_frames;) {
        const bool voiced = f0_in[a] > 0.0;
        int b = a + 1;
        while (b < in_frames && (f0_in[b] > 0.0) == voiced) b++;
        Run run;
        run.in_start = a;
        run.in_len = b - a;
        run.out_len = 0;
        run.voiced = voiced;
        runs.push_back(run);
        if (voiced) voiced_frames += run.in_len;
        a = b;
    }

    if (out_frames < static_cast<int>(runs.size())) {   /* too little room for the run pattern */
        for (int j = 0; j < out_frames; ++j)
            (*map)[j] = clamp_int(static_cast<long>(j) * in_frames / out_frames, 0, in_frames - 1);
        return;
    }

    allocate_runs(&runs, out_frames, in_frames, voiced_frames);

    int out_at = 0;
    for (size_t r = 0; r < runs.size(); ++r) {
        const Run &run = runs[r];
        const int m = run.out_len;
        for (int k = 0; k < m; ++k) {
            int src;
            if (m <= 1) src = run.in_start + run.in_len / 2;
            else src = run.in_start +
                static_cast<int>(std::floor(static_cast<double>(k) * (run.in_len - 1) / (m - 1) + 0.5));
            (*map)[out_at++] = clamp_int(src, 0, in_frames - 1);
        }
    }
}

}  // namespace

extern "C" int world_sing(const float *in, int n, int rate, const double *target_f0, int out_frames,
                          float **out)
{
    if (out) *out = NULL;
    if (!in || !target_f0 || !out || n < 64 || rate < 8000 || out_frames <= 0) return -1;
    if (n > 100000000 || out_frames > 100000000) return -1;

    try {
        std::vector<double> x(static_cast<size_t>(n));
        double input_peak = 0.0;
        for (int i = 0; i < n; ++i) {
            x[i] = in[i];
            if (!std::isfinite(x[i])) return -1;
            if (std::fabs(x[i]) > input_peak) input_peak = std::fabs(x[i]);
        }
        if (input_peak < 1.0e-7) return -1;

        DioOption dio;
        InitializeDioOption(&dio);
        dio.frame_period = WORLD_FRAME_MS;
        const int in_frames = GetSamplesForDIO(rate, n, dio.frame_period);

        std::vector<double> temporal(static_cast<size_t>(in_frames));
        std::vector<double> f0_raw(static_cast<size_t>(in_frames));
        std::vector<double> f0_in(static_cast<size_t>(in_frames));
        Dio(x.data(), n, rate, &dio, temporal.data(), f0_raw.data());
        StoneMask(x.data(), n, rate, temporal.data(), f0_raw.data(), in_frames, f0_in.data());

        CheapTrickOption ct;
        InitializeCheapTrickOption(rate, &ct);
        const int fft_size = GetFFTSizeForCheapTrick(rate, &ct);
        ct.fft_size = fft_size;
        const int bins = fft_size / 2 + 1;

        std::vector<double> sp_in(static_cast<size_t>(in_frames) * bins);
        std::vector<double> ap_in(static_cast<size_t>(in_frames) * bins);
        std::vector<double *> sp_in_ptr(static_cast<size_t>(in_frames));
        std::vector<double *> ap_in_ptr(static_cast<size_t>(in_frames));
        for (int i = 0; i < in_frames; ++i) {
            sp_in_ptr[i] = &sp_in[static_cast<size_t>(i) * bins];
            ap_in_ptr[i] = &ap_in[static_cast<size_t>(i) * bins];
        }

        CheapTrick(x.data(), n, rate, temporal.data(), f0_in.data(), in_frames, &ct, sp_in_ptr.data());
        D4COption d4c;
        InitializeD4COption(&d4c);
        D4C(x.data(), n, rate, temporal.data(), f0_in.data(), in_frames, fft_size, &d4c,
            ap_in_ptr.data());

        std::vector<int> frame_map;
        build_frame_map(f0_in, out_frames, &frame_map);

        std::vector<double> f0_out(static_cast<size_t>(out_frames));
        std::vector<double> sp_out(static_cast<size_t>(out_frames) * bins);
        std::vector<double> ap_out(static_cast<size_t>(out_frames) * bins);
        std::vector<double *> sp_out_ptr(static_cast<size_t>(out_frames));
        std::vector<double *> ap_out_ptr(static_cast<size_t>(out_frames));
        const double f0_min = 20.0, f0_max = rate * 0.5 - 1.0;

        for (int j = 0; j < out_frames; ++j) {
            const int src = frame_map[j];
            sp_out_ptr[j] = &sp_out[static_cast<size_t>(j) * bins];
            ap_out_ptr[j] = &ap_out[static_cast<size_t>(j) * bins];
            std::memcpy(sp_out_ptr[j], sp_in_ptr[src], static_cast<size_t>(bins) * sizeof(double));
            std::memcpy(ap_out_ptr[j], ap_in_ptr[src], static_cast<size_t>(bins) * sizeof(double));

            double f = 0.0;
            if (f0_in[src] > 0.0) {                    /* keep the input's voiced/unvoiced mask */
                const double want = target_f0[j];
                f = (std::isfinite(want) && want > 0.0) ? want : f0_in[src];
                if (f < f0_min) f = f0_min;
                if (f > f0_max) f = f0_max;
            }
            f0_out[j] = f;
        }

        long long y_ll = static_cast<long long>(out_frames) * rate * WORLD_FRAME_MS / 1000.0;
        if (y_ll <= 0 || y_ll > std::numeric_limits<int>::max()) return -1;
        const int y_length = static_cast<int>(y_ll);
        std::vector<double> y(static_cast<size_t>(y_length));
        Synthesis(f0_out.data(), out_frames, sp_out_ptr.data(), ap_out_ptr.data(), fft_size,
                  WORLD_FRAME_MS, rate, y_length, y.data());

        float *result = static_cast<float *>(std::malloc(static_cast<size_t>(y_length) * sizeof(float)));
        if (!result) return -1;
        double peak = 0.0;
        for (int i = 0; i < y_length; ++i) {
            if (!std::isfinite(y[i])) {
                std::free(result);
                return -1;
            }
            result[i] = static_cast<float>(y[i]);
            if (std::fabs(y[i]) > peak) peak = std::fabs(y[i]);
        }
        if (peak < 1.0e-9) {
            std::free(result);
            return -1;
        }
        *out = result;
        return y_length;
    } catch (...) {
        return -1;
    }
}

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
        StoneMask(x.data(), n, rate, t.data(), f0.data(), frames, f0.data());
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
