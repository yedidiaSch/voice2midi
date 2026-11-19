// Minimal self-contained unit tests (run via ctest).
#include <cmath>
#include <cstdio>
#include <numbers>
#include <random>
#include <thread>
#include <vector>

#include "core/note.hpp"
#include "core/ring_buffer.hpp"
#include "dsp/pitch_tracker.hpp"
#include "dsp/yin.hpp"

static int gFailures = 0, gChecks = 0;
#define CHECK(cond)                                                              \
    do {                                                                         \
        ++gChecks;                                                               \
        if (!(cond)) { ++gFailures; std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); } \
    } while (0)

using namespace tone;

static std::vector<float> tone_(float f, float sr, std::size_t n, int harmonics = 1, float noise = 0) {
    std::vector<float> v(n);
    std::mt19937 rng(7);
    std::normal_distribution<float> g(0, noise > 0 ? noise : 1e-9f);
    for (std::size_t i = 0; i < n; ++i) {
        float s = 0;
        for (int h = 1; h <= harmonics; ++h)
            s += std::sin(2 * std::numbers::pi_v<float> * f * h * i / sr) / h;
        v[i] = 0.5f * s + g(rng);
    }
    return v;
}

static void testNotes() {
    NoteNamer n;
    CHECK(n.fromFrequency(440).midi == 69);
    CHECK(std::fabs(n.fromFrequency(440).cents) < 0.01f);
    CHECK(n.name(69) == "A4");
    CHECK(n.name(n.fromFrequency(466.16f).midi) == "Bb4");
    CHECK(n.name(60) == "C4");
    CHECK(n.name(61) == "C#4");
    CHECK(n.name(n.fromFrequency(27.5f).midi) == "A0");
    CHECK(n.fromFrequency(445).cents > 0);
    CHECK(n.fromFrequency(435).cents < 0);
    n.spelling = Spelling::Sharps;
    CHECK(n.name(70) == "A#4");
    n.spelling = Spelling::Flats;
    CHECK(n.name(61) == "Db4");
    n.spelling = Spelling::Common;
    n.transpose = 2;  // Bb clarinet: concert Bb4 is written C5
    CHECK(n.name(70) == "C5");
    n.transpose = 0;
    n.a4Hz = 415;
    CHECK(n.name(n.fromFrequency(415).midi) == "A4");
}

static void testYin() {
    const float sr = 48000;
    YinConfig cfg;
    cfg.sampleRate = sr;
    YinDetector yin(cfg);
    NoteNamer namer;
    for (float f : {55.0f, 82.41f, 110.0f, 196.0f, 261.63f, 440.0f, 466.16f, 880.0f, 1760.0f}) {
        for (int harm : {1, 5}) {
            auto sig = tone_(f, sr, yin.frameSize(), harm, 0.01f);
            auto e = yin.process(sig.data());
            const float centsErr = 1200.0f * std::log2(e.frequency / f);
            if (!e.voiced || std::fabs(centsErr) > 3.0f)
                std::printf("  yin f=%.2f harm=%d -> %.3f Hz (%+.2f c) voiced=%d\n", f, harm, e.frequency, centsErr, e.voiced);
            CHECK(e.voiced);
            CHECK(std::fabs(centsErr) < 3.0f);
        }
    }
    // White noise must be unvoiced.
    std::mt19937 rng(1);
    std::normal_distribution<float> g(0, 0.3f);
    std::vector<float> noise(yin.frameSize());
    for (auto& s : noise) s = g(rng);
    CHECK(!yin.process(noise.data()).voiced);
    // Silence must be unvoiced.
    std::vector<float> zeros(yin.frameSize(), 0.0f);
    CHECK(!yin.process(zeros.data()).voiced);
}

static void testRing() {
    SpscRingBuffer<int> r(5);
    CHECK(r.capacity() == 8);
    int in[10] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9}, out[10] = {};
    CHECK(r.push(in, 10) == 8);
    CHECK(r.pop(out, 3) == 3 && out[2] == 2);
    CHECK(r.push(in, 3) == 3);  // wraps
    CHECK(r.pop(out, 10) == 8 && out[4] == 7 && out[5] == 0 && out[7] == 2);
    CHECK(r.available() == 0);

    // Two-thread stress: order must be preserved.
    SpscRingBuffer<int> big(1024);
    constexpr int N = 1'000'000;
    std::thread prod([&] {
        int i = 0;
        while (i < N) i += static_cast<int>(big.push(&i, 1));
    });
    bool ordered = true;
    for (int expect = 0; expect < N;) {
        int v;
        if (big.pop(&v, 1)) { ordered &= (v == expect); ++expect; }
    }
    prod.join();
    CHECK(ordered);
}

static void testTracker() {
    TrackerConfig cfg;
    PitchTracker t(cfg);
    auto est = [](float f) { PitchEstimate e; e.frequency = f; e.rms = 0.1f; e.voiced = true; e.confidence = 0.95f; return e; };
    TrackedPitch p;
    for (int i = 0; i < 10; ++i) p = t.update(est(440));
    CHECK(p.active && p.note == 69);
    p = t.update(est(880));  // single octave glitch -> rejected by median
    CHECK(p.note == 69);
    for (int i = 0; i < 10; ++i) p = t.update(est(466.16f));  // real change
    CHECK(p.note == 70);
    CHECK(std::fabs(p.cents) < 2.0f);
    PitchEstimate silent;
    for (int i = 0; i < 100; ++i) p = t.update(silent);  // hold expires
    CHECK(!p.active);
}

int main() {
    testNotes();
    testYin();
    testRing();
    testTracker();
    std::printf("%d/%d checks passed\n", gChecks - gFailures, gChecks);
    return gFailures == 0 ? 0 : 1;
}
