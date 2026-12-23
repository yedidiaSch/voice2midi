// FFT-based YIN difference function against the direct loop, plus a benchmark.
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <new>
#include <numbers>
#include <vector>

#include "dsp/feature_analyzer.hpp"
#include "dsp/yin.hpp"

using namespace tone;

static std::size_t gAllocs = 0;
void* operator new(std::size_t n) {
    ++gAllocs;
    if (void* p = std::malloc(n ? n : 1)) return p;
    throw std::bad_alloc();
}
void operator delete(void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { std::free(p); }

static int gFailures = 0;
#define CHECK(c)                                                    \
    do {                                                            \
        if (!(c)) {                                                 \
            std::printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); \
            ++gFailures;                                            \
        }                                                           \
    } while (0)

enum class Kind { Tone, Glide, Noise, NoisyTone, Onset, Release, Quiet, Offset };

static std::vector<float> makeSignal(Kind kind, double sr, double f0, std::size_t n) {
    std::vector<float> x(n);
    double phase = 0;
    unsigned seed = 1234;
    for (std::size_t i = 0; i < n; ++i) {
        const double t = static_cast<double>(i) / static_cast<double>(n);
        const double f = kind == Kind::Glide ? f0 * (1.0 + 0.2 * t) : f0;
        phase += 2.0 * std::numbers::pi * f / sr;
        seed = seed * 1664525u + 1013904223u;
        const double noise = static_cast<double>(seed >> 8) / 8388608.0 - 1.0;
        double v = 0.4 * std::sin(phase) + 0.25 * std::sin(2 * phase) + 0.15 * std::sin(3 * phase);
        if (kind == Kind::Noise) v = 0.3 * noise;
        if (kind == Kind::NoisyTone) v += 0.15 * noise;
        if (kind == Kind::Onset && t < 0.55) v *= 0.001;
        if (kind == Kind::Release && t > 0.45) v *= 0.001;
        if (kind == Kind::Quiet) v *= 1e-4;
        if (kind == Kind::Offset) v += 0.5;
        x[i] = static_cast<float>(v);
    }
    return x;
}

static void testEquivalence() {
    double worstDiff = 0, worstCents = 0, worstConf = 0;
    int cases = 0, voiced = 0;
    for (double sr : {16000.0, 44100.0, 48000.0, 96000.0}) {
        YinConfig cfg;
        cfg.sampleRate = static_cast<float>(sr);
        cfg.minHz = 70;
        cfg.maxHz = 1500;
        cfg.window = static_cast<std::size_t>(std::ceil(sr / 70.0)) * 3 / 2;
        YinDetector fast(cfg);
        cfg.directDifference = true;
        YinDetector direct(cfg);
        std::vector<float> a(fast.lags()), b(fast.lags());
        for (Kind kind : {Kind::Tone, Kind::Glide, Kind::Noise, Kind::NoisyTone, Kind::Onset, Kind::Release,
                          Kind::Quiet, Kind::Offset}) {
            // 70 Hz exercises the longest lag (interpolation reads tauMax + 1).
            for (double f0 : {70.0, 82.4, 220.0, 523.25, 1400.0}) {
                // Exactly frameSize() long, so an over-read is out of bounds.
                const auto x = makeSignal(kind, sr, f0, fast.frameSize());
                fast.difference(x.data(), a.data());
                direct.differenceDirect(x.data(), b.data());
                double energy = 0;
                for (float s : x) energy += static_cast<double>(s) * s;
                for (std::size_t tau = 0; tau < a.size(); ++tau)
                    worstDiff = std::max(worstDiff, std::fabs(static_cast<double>(a[tau]) - b[tau]) / energy);

                const std::size_t before = gAllocs;
                const PitchEstimate p = fast.process(x.data());
                CHECK(gAllocs == before);
                const PitchEstimate q = direct.process(x.data());
                ++cases;
                CHECK(p.voiced == q.voiced);
                CHECK(p.rms == q.rms);
                worstConf = std::max(worstConf, static_cast<double>(std::fabs(p.confidence - q.confidence)));
                if (p.voiced && q.voiced) {
                    ++voiced;
                    worstCents = std::max(worstCents, std::fabs(1200.0 * std::log2(p.frequency / q.frequency)));
                }
            }
        }
    }
    std::printf("equivalence: %d frames (%d voiced), max |d err|/energy %.2e, max %.4f cents, max conf err %.2e\n",
                cases, voiced, worstDiff, worstCents, worstConf);
    CHECK(voiced > 50);
    CHECK(worstDiff < 1e-5);  // float FFT round-off, relative to the frame energy
    CHECK(worstCents < 0.1);
    CHECK(worstConf < 1e-4);

    YinDetector yin(YinConfig{});
    const std::vector<float> zeros(yin.frameSize(), 0.0f);
    CHECK(!yin.process(zeros.data()).voiced);
}

static double microsPerFrame(double sr, bool directLoop) {
    YinConfig cfg;  // the analyzer's sizes
    cfg.sampleRate = static_cast<float>(sr);
    cfg.minHz = 70;
    cfg.maxHz = 1500;
    cfg.window = static_cast<std::size_t>(std::ceil(sr / 70.0)) * 3 / 2;
    cfg.directDifference = directLoop;
    YinDetector yin(cfg);
    const auto x = makeSignal(Kind::NoisyTone, sr, 220.0, yin.frameSize() + 4096);
    double best = 1e30;
    float sink = 0;
    for (int rep = 0; rep < 5; ++rep) {
        const auto t0 = std::chrono::steady_clock::now();
        for (std::size_t i = 0; i < 400; ++i) sink += yin.process(x.data() + (i * 37) % 4096).confidence;
        best = std::min(best, std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t0).count() / 400);
    }
    CHECK(std::isfinite(sink));
    return best;
}

static double analyzerMicrosPerHop(double sr) {
    FeatureAnalyzer an;
    AnalyzerConfig cfg;
    cfg.sampleRate = sr;
    an.prepare(cfg);
    const auto hop = static_cast<std::size_t>(an.hop());
    const auto x = makeSignal(Kind::Tone, sr, 220.0, hop * 2000);
    FeatureFrame f;
    const std::size_t before = gAllocs;
    double best = 1e30;
    for (int rep = 0; rep < 5; ++rep) {
        const auto t0 = std::chrono::steady_clock::now();
        for (std::size_t h = 0; h < 400; ++h)
            an.push(x.data() + (static_cast<std::size_t>(rep) * 400 + h) * hop, an.hop(), f);
        best = std::min(best, std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t0).count() / 400);
    }
    CHECK(gAllocs == before);
    return best;
}

int main() {
    testEquivalence();
    for (double sr : {44100.0, 48000.0, 96000.0})
        std::printf("BENCH sr=%.0f: yin direct %.1f us, yin fft %.1f us, whole analyzer %.1f us/hop\n", sr,
                    microsPerFrame(sr, true), microsPerFrame(sr, false), analyzerMicrosPerHop(sr));
    if (gFailures) std::printf("%d failure(s)\n", gFailures);
    return gFailures ? 1 : 0;
}
