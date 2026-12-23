// Voice2Midi engine tests on synthetic musical phrases.
#include <cmath>
#include <cstdio>
#include <functional>
#include <numbers>
#include <random>
#include <vector>

#include "dsp/fft.hpp"
#include "engine/voice_to_midi.hpp"

static int gFailures = 0, gChecks = 0;
#define CHECK(cond)                                                                                  \
    do {                                                                                             \
        ++gChecks;                                                                                   \
        if (!(cond)) { ++gFailures; std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); }   \
    } while (0)

using namespace tone;
constexpr double kSr = 48000;

// ---------- synthesis ----------
struct Point { double t; float midi; float ampDb; };  // piecewise-linear control curve

static std::vector<float> synth(const std::vector<Point>& curve, double tail = 0.2) {
    const double dur = curve.back().t + tail;
    std::vector<float> out(static_cast<std::size_t>(dur * kSr), 0.0f);
    double phase = 0;
    std::size_t seg = 0;
    for (std::size_t i = 0; i < out.size(); ++i) {
        const double t = static_cast<double>(i) / kSr;
        while (seg + 1 < curve.size() && curve[seg + 1].t <= t) ++seg;
        float midi, db;
        if (seg + 1 >= curve.size()) { midi = curve.back().midi; db = -200; }
        else {
            const auto& a = curve[seg];
            const auto& b = curve[seg + 1];
            const double u = (t - a.t) / (b.t - a.t);
            midi = static_cast<float>(a.midi + (b.midi - a.midi) * u);
            db = static_cast<float>(a.ampDb + (b.ampDb - a.ampDb) * u);
        }
        const double f = 440.0 * std::exp2((midi - 69.0) / 12.0);
        phase += 2.0 * std::numbers::pi * f / kSr;
        double s = 0;
        for (int h = 1; h <= 6; ++h) s += std::sin(phase * h) / h;
        out[i] = static_cast<float>(std::pow(10.0, db / 20.0) * s * 0.6);
    }
    return out;
}

// A note with 10 ms attack/release, starting at t0.
static void addNote(std::vector<Point>& c, double t0, double dur, float midi, float db = -10) {
    c.push_back({t0, midi, -120});
    c.push_back({t0 + 0.01, midi, db});
    c.push_back({t0 + dur - 0.01, midi, db});
    c.push_back({t0 + dur, midi, -120});
}

// ---------- engine harness ----------
struct Sink : MidiSink {
    std::int64_t blockStart = 0;
    std::vector<MidiEvent> ev;
    void add(const std::uint8_t* b, int size, int off) override {
        MidiEvent e;
        e.time = blockStart + off;
        for (int i = 0; i < size; ++i) e.bytes[i] = b[i];
        e.size = static_cast<std::uint8_t>(size);
        ev.push_back(e);
    }
};

static std::vector<MidiEvent> run(const std::vector<float>& x, const Settings& s, int block = 512) {
    Voice2Midi v;
    v.prepare(kSr, s);
    const int L = v.latencySamples();
    std::vector<float> p(x);
    p.resize(x.size() + static_cast<std::size_t>(L + block), 0.0f);
    Sink sink;
    for (std::size_t pos = 0; pos < p.size(); pos += static_cast<std::size_t>(block)) {
        const int n = static_cast<int>(std::min<std::size_t>(static_cast<std::size_t>(block), p.size() - pos));
        sink.blockStart = static_cast<std::int64_t>(pos);
        v.process(p.data() + pos, n, sink);
    }
    for (auto& e : sink.ev) e.time -= L;
    return sink.ev;
}

struct Note { int note, vel, ch; double on, off; };
static std::vector<Note> notes(const std::vector<MidiEvent>& ev) {
    std::vector<Note> out;
    for (const auto& e : ev) {
        const int st = e.bytes[0] & 0xF0, ch = e.bytes[0] & 0x0F;
        if (st == 0x90 && e.bytes[2]) out.push_back({e.bytes[1], e.bytes[2], ch, e.time / kSr, -1});
        else if (st == 0x80)
            for (auto& n : out)
                if (n.note == e.bytes[1] && n.ch == ch && n.off < 0) { n.off = e.time / kSr; break; }
    }
    return out;
}

static void dump(const char* name, const std::vector<Note>& ns) {
    std::printf("  %s:", name);
    for (const auto& n : ns) std::printf(" [%d v%d ch%d %.3f-%.3f]", n.note, n.vel, n.ch + 1, n.on, n.off);
    std::printf("\n");
}

// ---------- tests ----------
static void testFft() {
    Fft fft(64);
    std::vector<std::complex<float>> x(64);
    for (int i = 0; i < 64; ++i) x[static_cast<std::size_t>(i)] = {std::sin(2 * std::numbers::pi_v<float> * 5 * i / 64.0f), 0};
    auto ref = x;
    fft.forward(x.data());
    float err = 0;
    for (int k = 0; k < 64; ++k) {
        std::complex<float> s{};
        for (int n = 0; n < 64; ++n)
            s += ref[static_cast<std::size_t>(n)] * std::polar(1.0f, -2 * std::numbers::pi_v<float> * k * n / 64.0f);
        err = std::max(err, std::abs(s - x[static_cast<std::size_t>(k)]));
    }
    CHECK(err < 1e-3f);
}

static void testSeparateNotes() {
    std::vector<Point> c;
    addNote(c, 0.10, 0.40, 60);
    addNote(c, 0.65, 0.40, 64);
    addNote(c, 1.20, 0.40, 67);
    auto ns = notes(run(synth(c), Settings{}));
    dump("separate", ns);
    CHECK(ns.size() == 3);
    if (ns.size() == 3) {
        CHECK(ns[0].note == 60 && ns[1].note == 64 && ns[2].note == 67);
        CHECK(std::fabs(ns[0].on - 0.10) < 0.015 && std::fabs(ns[1].on - 0.65) < 0.015 && std::fabs(ns[2].on - 1.20) < 0.015);
        CHECK(std::fabs(ns[0].off - 0.50) < 0.03 && std::fabs(ns[2].off - 1.60) < 0.03);
    }
}

static void testLegato() {
    std::vector<Point> c = {{0.1, 60, -120}, {0.11, 60, -10}, {0.5, 60, -10}, {0.52, 62, -10}, {0.9, 62, -10},
                            {0.92, 64, -10}, {1.3, 64, -10}, {1.31, 64, -120}};
    auto ns = notes(run(synth(c), Settings{}));
    dump("legato", ns);
    CHECK(ns.size() == 3);
    if (ns.size() == 3) {
        CHECK(ns[0].note == 60 && ns[1].note == 62 && ns[2].note == 64);
        CHECK(std::fabs(ns[1].on - 0.51) < 0.03 && std::fabs(ns[2].on - 0.91) < 0.03);
        CHECK(ns[0].ch != ns[1].ch);  // MPE: legato notes on different channels
    }
}

static void testVibrato() {
    std::vector<Point> c;
    c.push_back({0.1, 69, -120});
    for (double t = 0.11; t < 1.3; t += 0.005)
        c.push_back({t, static_cast<float>(69 + 0.3 * std::sin(2 * std::numbers::pi * 5.5 * t)), -10});
    c.push_back({1.31, 69, -120});
    auto ev = run(synth(c), Settings{});
    auto ns = notes(ev);
    dump("vibrato", ns);
    CHECK(ns.size() == 1 && ns[0].note == 69);
    float lo = 99, hi = -99;
    for (const auto& e : ev)
        if ((e.bytes[0] & 0xF0) == 0xE0 && e.time / kSr > 0.3 && e.time / kSr < 1.2) {
            const float semis = static_cast<float>((e.bytes[1] | (e.bytes[2] << 7)) - 8192) / 8192.0f * 48.0f;
            lo = std::min(lo, semis);
            hi = std::max(hi, semis);
        }
    std::printf("  vibrato bend range %.2f .. %.2f semitones\n", lo, hi);
    CHECK(hi > 0.2f && hi < 0.4f && lo < -0.2f && lo > -0.4f);
}

// A singer holding a note 40 cents sharp with a wide vibrato swings across the
// semitone boundary. Loose strictness keeps one note (the swing goes to pitch
// bend); strict follows the boundary crossings.
static void testStrictness() {
    std::vector<Point> c;
    c.push_back({0.1, 69.4f, -120});
    for (double t = 0.11; t < 2.0; t += 0.005)
        c.push_back({t, static_cast<float>(69.4 + 0.6 * std::sin(2 * std::numbers::pi * 5.5 * t)), -10});
    c.push_back({2.01, 69.4f, -120});
    const auto x = synth(c);
    Settings loose, strict;
    loose.rt.strictness = 0.0f;
    strict.rt.strictness = 1.0f;
    auto nl = notes(run(x, loose));
    auto ns = notes(run(x, strict));
    dump("wide vibrato, loose", nl);
    dump("wide vibrato, strict", ns);
    CHECK(nl.size() == 1);
    CHECK(ns.size() > nl.size());
}

// Real singers glide 50-120 ms between legato notes; the passing semitones must
// not become notes, also with the short lookahead used live.
static void testLegatoGlidesNoPassingNotes() {
    for (float lookahead : {80.0f, 40.0f}) {
        for (double glide : {0.06, 0.12}) {
            std::vector<Point> c = {{0.1, 60, -120}, {0.11, 60, -10}};
            double t = 0.11;
            const float steps[] = {60, 62, 64, 65, 67};
            for (int k = 0; k < 4; ++k) {
                t += 0.5;
                c.push_back({t, steps[k], -10});
                c.push_back({t + glide, steps[k + 1], -10});
                t += glide;
            }
            c.push_back({t + 0.5, 67, -10});
            c.push_back({t + 0.51, 67, -120});
            Settings s;
            s.lookaheadMs = lookahead;
            auto ns = notes(run(synth(c), s));
            std::vector<int> got;
            for (const auto& n : ns) got.push_back(n.note);
            const bool ok = got == std::vector<int>{60, 62, 64, 65, 67};
            if (!ok) {
                std::printf("  lookahead %.0f ms, glide %.0f ms:", lookahead, glide * 1000);
                for (int g : got) std::printf(" %d", g);
                std::printf("\n");
            }
            CHECK(ok);
        }
    }
}

static void testOctaveGlitchIgnored() {
    // A held A3 whose detected pitch briefly jumps an octave (20 ms) mid-note.
    std::vector<Point> c = {{0.1, 57, -120}, {0.11, 57, -10}, {0.6, 57, -10}, {0.6001, 69, -10},
                            {0.62, 69, -10}, {0.6201, 57, -10}, {1.1, 57, -10}, {1.11, 57, -120}};
    Settings s;
    s.rt.legato = LegatoMode::Glide;
    auto ev = run(synth(c), s);
    auto ns = notes(ev);
    float maxBend = 0;
    for (const auto& e : ev)
        if ((e.bytes[0] & 0xF0) == 0xE0)
            maxBend = std::max(maxBend, std::fabs(static_cast<float>((e.bytes[1] | (e.bytes[2] << 7)) - 8192) / 8192.0f * 48.0f));
    dump("octave glitch", ns);
    std::printf("  octave glitch: max |bend| %.2f semitones\n", maxBend);
    CHECK(ns.size() == 1 && ns[0].note == 57);
    CHECK(maxBend < 1.0f);
}

static void testTonguedRepeat() {
    std::vector<Point> c = {{0.1, 67, -120}, {0.11, 67, -10}, {0.5, 67, -10}, {0.51, 67, -40},
                            {0.53, 67, -40}, {0.54, 67, -10}, {0.9, 67, -10}, {0.91, 67, -120}};
    auto ns = notes(run(synth(c), Settings{}));
    dump("tongued", ns);
    CHECK(ns.size() == 2);
    if (ns.size() == 2) CHECK(ns[0].note == 67 && ns[1].note == 67 && std::fabs(ns[1].on - 0.53) < 0.03);
}

static void testVelocity() {
    std::vector<Point> c;
    addNote(c, 0.1, 0.3, 62, -30);
    addNote(c, 0.6, 0.3, 62, -18);
    addNote(c, 1.1, 0.3, 62, -6);
    auto ns = notes(run(synth(c), Settings{}));
    dump("velocity", ns);
    CHECK(ns.size() == 3);
    if (ns.size() == 3) CHECK(ns[0].vel < ns[1].vel && ns[1].vel < ns[2].vel);
}

static void testGlide() {
    std::vector<Point> c = {{0.1, 60, -120}, {0.11, 60, -10}, {0.4, 60, -10}, {0.7, 65, -10}, {1.1, 65, -10}, {1.11, 65, -120}};
    Settings s;
    s.rt.legato = LegatoMode::Glide;
    auto ev = run(synth(c), s);
    auto ns = notes(ev);
    dump("glide", ns);
    CHECK(ns.size() == 1 && ns[0].note == 60);
    float maxBend = -99;
    for (const auto& e : ev)
        if ((e.bytes[0] & 0xF0) == 0xE0)
            maxBend = std::max(maxBend, static_cast<float>((e.bytes[1] | (e.bytes[2] << 7)) - 8192) / 8192.0f * 48.0f);
    CHECK(std::fabs(maxBend - 5.0f) < 0.1f);
}

static void testBlockInvariance() {
    std::vector<Point> c;
    addNote(c, 0.10, 0.30, 60);
    addNote(c, 0.50, 0.30, 72);
    const auto x = synth(c);
    const auto ref = run(x, Settings{}, 512);
    bool same = true;
    for (int block : {1, 63, 4096}) {
        const auto ev = run(x, Settings{}, block);
        same &= ev.size() == ref.size();
        for (std::size_t i = 0; same && i < ev.size(); ++i)
            same &= ev[i].time == ref[i].time && ev[i].size == ref[i].size && ev[i].bytes[0] == ref[i].bytes[0] &&
                    ev[i].bytes[1] == ref[i].bytes[1] && ev[i].bytes[2] == ref[i].bytes[2];
    }
    CHECK(same);
}

static void testMpeAndMono() {
    std::vector<Point> c;
    addNote(c, 0.1, 0.3, 60);
    addNote(c, 0.5, 0.3, 62);
    const auto x = synth(c);

    auto ev = run(x, Settings{});
    // MCM: CC101=0, CC100=6, CC6=15 on channel 1 at the start.
    CHECK(ev.size() > 3 && ev[0].bytes[0] == 0xB0 && ev[1].bytes[1] == 100 && ev[1].bytes[2] == 6 && ev[2].bytes[2] == 15);
    auto ns = notes(ev);
    CHECK(ns.size() == 2 && ns[0].ch >= 1 && ns[1].ch >= 1 && ns[0].ch != ns[1].ch);
    bool pressure = false;
    for (const auto& e : ev) pressure |= (e.bytes[0] & 0xF0) == 0xD0 && (e.bytes[0] & 0x0F) == ns[0].ch;
    CHECK(pressure);
    // Bend precedes note-on on the same channel.
    for (std::size_t i = 0; i < ev.size(); ++i)
        if ((ev[i].bytes[0] & 0xF0) == 0x90) { CHECK(i > 0 && (ev[i - 3].bytes[0] & 0xF0) == 0xE0); break; }

    Settings mono;
    mono.rt.mode = OutputMode::Mono;
    ev = run(x, mono);
    ns = notes(ev);
    CHECK(ns.size() == 2 && ns[0].ch == 0 && ns[1].ch == 0);
    bool cc11 = false, chanPressure = false;
    for (const auto& e : ev) {
        cc11 |= (e.bytes[0] & 0xF0) == 0xB0 && e.bytes[1] == 11;
        chanPressure |= (e.bytes[0] & 0xF0) == 0xD0;
    }
    CHECK(cc11 && !chanPressure);
}

static void testSilenceAndNoise() {
    std::vector<float> x(static_cast<std::size_t>(kSr), 0.0f);
    CHECK(notes(run(x, Settings{})).empty());
    std::mt19937 rng(3);
    std::normal_distribution<float> g(0, 0.003f);  // ~ -50 dBFS hiss
    for (auto& s : x) s = g(rng);
    CHECK(notes(run(x, Settings{})).empty());
}

int main() {
    testFft();
    testSeparateNotes();
    testLegato();
    testLegatoGlidesNoPassingNotes();
    testOctaveGlitchIgnored();
    testVibrato();
    testStrictness();
    testTonguedRepeat();
    testVelocity();
    testGlide();
    testBlockInvariance();
    testMpeAndMono();
    testSilenceAndNoise();
    std::printf("%d/%d checks passed\n", gChecks - gFailures, gChecks);
    return gFailures == 0 ? 0 : 1;
}
