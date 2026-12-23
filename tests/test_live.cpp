// Live segmenter tests: attack-to-note-on delay in samples on synthetic notes,
// plus the behaviour that must survive without lookahead.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <numbers>
#include <random>
#include <vector>

#include "engine/voice_to_midi.hpp"

static int gFailures = 0, gChecks = 0;
#define CHECK(cond)                                                                                  \
    do {                                                                                             \
        ++gChecks;                                                                                   \
        if (!(cond)) { ++gFailures; std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); }   \
    } while (0)

using namespace tone;
constexpr double kSr = 48000;

struct Point { double t; float midi; float ampDb; };

static std::vector<float> synth(const std::vector<Point>& c, double tail = 0.2) {
    std::vector<float> out(static_cast<std::size_t>((c.back().t + tail) * kSr), 0.0f);
    double phase = 0;
    std::size_t seg = 0;
    for (std::size_t i = 0; i < out.size(); ++i) {
        const double t = static_cast<double>(i) / kSr;
        if (t < c.front().t) continue;
        while (seg + 1 < c.size() && c[seg + 1].t <= t) ++seg;
        float midi = c.back().midi, db = -200;
        if (seg + 1 < c.size()) {
            const double u = (t - c[seg].t) / (c[seg + 1].t - c[seg].t);
            midi = static_cast<float>(c[seg].midi + (c[seg + 1].midi - c[seg].midi) * u);
            db = static_cast<float>(c[seg].ampDb + (c[seg + 1].ampDb - c[seg].ampDb) * u);
        }
        phase += 2.0 * std::numbers::pi * 440.0 * std::exp2((midi - 69.0) / 12.0) / kSr;
        double s = 0;
        for (int h = 1; h <= 6; ++h) s += std::sin(phase * h) / h;
        out[i] = static_cast<float>(std::pow(10.0, db / 20.0) * s * 0.6);
    }
    return out;
}

// Events carry the output sample position exactly as a host would see it (no
// latency compensation), so on.time - attack is the whole engine delay.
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

static std::vector<MidiEvent> run(const std::vector<float>& x, int block = 64, Settings s = {}) {
    s.live = true;
    Voice2Midi v;
    v.prepare(kSr, s);
    CHECK(v.latencySamples() == 0);
    std::vector<float> p(x);
    p.resize(x.size() + 9600, 0.0f);
    Sink sink;
    for (std::size_t pos = 0; pos < p.size(); pos += static_cast<std::size_t>(block)) {
        const int n = static_cast<int>(std::min<std::size_t>(static_cast<std::size_t>(block), p.size() - pos));
        sink.blockStart = static_cast<std::int64_t>(pos);
        v.process(p.data() + pos, n, sink);
    }
    return sink.ev;
}

struct Note { int note, vel, ch; std::int64_t on, off; };
static std::vector<Note> notes(const std::vector<MidiEvent>& ev) {
    std::vector<Note> out;
    for (const auto& e : ev) {
        const int st = e.bytes[0] & 0xF0, ch = e.bytes[0] & 0x0F;
        if (st == 0x90 && e.bytes[2]) out.push_back({e.bytes[1], e.bytes[2], ch, e.time, -1});
        else if (st == 0x80)
            for (auto& n : out)
                if (n.note == e.bytes[1] && n.ch == ch && n.off < 0) { n.off = e.time; break; }
    }
    return out;
}

static void dump(const char* name, const std::vector<Note>& ns) {
    std::printf("  %s:", name);
    for (const auto& n : ns) std::printf(" [%d v%d %.3f-%.3f]", n.note, n.vel, n.on / kSr, n.off / kSr);
    std::printf("\n");
}

static float bendOf(const MidiEvent& e) {
    return static_cast<float>((e.bytes[1] | (e.bytes[2] << 7)) - 8192) / 8192.0f * 48.0f;
}

// Note-on delay over pitches, attack times and attack phases within the hop.
static void testAttackDelay() {
    std::printf("  attack -> note-on delay, samples at 48 kHz (min / max over 8 hop phases)\n");
    for (double rampMs : {1.0, 10.0}) {
        for (int midi : {43, 48, 52, 55, 60, 64, 69, 76, 81}) {
            std::int64_t lo = 1 << 30, hi = -1;
            for (int k = 0; k < 8; ++k) {
                const std::int64_t attack = 4800 + 16 * k;
                const double t0 = attack / kSr, t1 = t0 + rampMs / 1000.0;
                const auto m = static_cast<float>(midi);
                const auto ns = notes(run(synth({{t0, m, -40}, {t1, m, -10}, {t0 + 0.3, m, -10}, {t0 + 0.31, m, -120}})));
                CHECK(ns.size() == 1);
                if (ns.empty()) continue;
                CHECK(ns[0].note == midi);
                lo = std::min(lo, ns[0].on - attack);
                hi = std::max(hi, ns[0].on - attack);
            }
            const double hz = 440.0 * std::exp2((midi - 69) / 12.0);
            std::printf("    ramp %2.0f ms  midi %d (%4.0f Hz): %lld / %lld  = %.1f / %.1f ms\n", rampMs, midi, hz,
                        static_cast<long long>(lo), static_cast<long long>(hi), lo / kSr * 1000, hi / kSr * 1000);
            CHECK(lo > 0);
            // Regression bounds at the measured values, not the 10-20 ms target:
            // 23 ms from 196 Hz up, 30 ms below (YIN needs about two periods).
            CHECK(hi <= (midi >= 55 ? 1104 : 1440));
        }
    }
}

static void testVelocityAndRelease() {
    std::vector<int> vel;
    for (float db : {-30.0f, -18.0f, -6.0f}) {
        const auto ns = notes(run(synth({{0.1, 62, -60}, {0.11, 62, db}, {0.4, 62, db}, {0.41, 62, -120}})));
        CHECK(ns.size() == 1);
        if (ns.size() != 1) continue;
        vel.push_back(ns[0].vel);
        const double lateMs = (ns[0].off / kSr - 0.41) * 1000;
        std::printf("  level %.0f dB: velocity %d, note-off %.1f ms after release end\n", db, ns[0].vel, lateMs);
        CHECK(lateMs > 0 && lateMs < 100);
    }
    CHECK(vel.size() == 3 && vel[0] < vel[1] && vel[1] < vel[2]);
}

// Soft (80 ms) attacks reach note-on before their peak; velocity must still
// follow how loud the note becomes.
static void testSoftAttackVelocity() {
    std::vector<int> vel;
    for (float db : {-30.0f, -18.0f, -6.0f}) {
        std::vector<Point> c = {{0.1, 62, -120}};
        for (int k = 1; k <= 16; ++k)  // linear amplitude ramp
            c.push_back({0.1 + 0.005 * k, 62, db + static_cast<float>(20 * std::log10(k / 16.0))});
        c.push_back({0.5, 62, db});
        c.push_back({0.51, 62, -120});
        const auto ns = notes(run(synth(c)));
        CHECK(ns.size() == 1);
        if (ns.size() == 1) vel.push_back(ns[0].vel);
    }
    CHECK(vel.size() == 3);
    if (vel.size() != 3) return;
    std::printf("  80 ms attack velocities: %d %d %d\n", vel[0], vel[1], vel[2]);
    CHECK(vel[0] < vel[1] && vel[1] < vel[2]);
    CHECK(vel[1] >= 22 && vel[2] >= 65);  // 28 and 72 measured; about 13 and 59 without extrapolation
}

static void testSequences() {
    auto ns = notes(run(synth({{0.1, 60, -120}, {0.11, 60, -10}, {0.5, 60, -10}, {0.52, 62, -10}, {0.9, 62, -10},
                               {0.92, 64, -10}, {1.3, 64, -10}, {1.31, 64, -120}})));
    dump("legato", ns);
    CHECK(ns.size() == 3);
    if (ns.size() == 3) CHECK(ns[0].note == 60 && ns[1].note == 62 && ns[2].note == 64);

    ns = notes(run(synth({{0.1, 67, -120}, {0.11, 67, -10}, {0.5, 67, -10}, {0.51, 67, -40},
                          {0.53, 67, -40}, {0.54, 67, -10}, {0.9, 67, -10}, {0.91, 67, -120}})));
    dump("tongued", ns);
    CHECK(ns.size() == 2);

    std::vector<Point> c = {{0.1, 60, -120}, {0.11, 60, -10}};
    double t = 0.11;
    const float steps[] = {60, 62, 64, 65, 67};
    for (int k = 0; k < 4; ++k) {
        t += 0.5;
        c.push_back({t, steps[k], -10});
        c.push_back({t + 0.12, steps[k + 1], -10});
        t += 0.12;
    }
    c.push_back({t + 0.5, 67, -10});
    c.push_back({t + 0.51, 67, -120});
    ns = notes(run(synth(c)));
    dump("120 ms glides", ns);
    std::vector<int> got;
    for (const auto& n : ns) got.push_back(n.note);
    CHECK((got == std::vector<int>{60, 62, 64, 65, 67}));
}

static void testVibratoIsBend() {
    std::vector<Point> c = {{0.1, 69, -120}};
    for (double t = 0.11; t < 1.3; t += 0.005)
        c.push_back({t, static_cast<float>(69 + 0.3 * std::sin(2 * std::numbers::pi * 5.5 * t)), -10});
    c.push_back({1.31, 69, -120});
    const auto ev = run(synth(c));
    const auto ns = notes(ev);
    dump("vibrato", ns);
    CHECK(ns.size() == 1 && ns[0].note == 69);
    float lo = 99, hi = -99;
    for (const auto& e : ev)
        if ((e.bytes[0] & 0xF0) == 0xE0 && e.time / kSr > 0.3 && e.time / kSr < 1.2) {
            lo = std::min(lo, bendOf(e));
            hi = std::max(hi, bendOf(e));
        }
    std::printf("  vibrato bend range %.2f .. %.2f semitones\n", lo, hi);
    CHECK(hi > 0.2f && hi < 0.4f && lo < -0.2f && lo > -0.4f);
}

// A scoop into a note stays one note; bend ends on the sung pitch.
static void testScoopCorrectedByBend() {
    const auto ev = run(synth({{0.1, 63, -120}, {0.11, 63, -10}, {0.19, 64, -10}, {0.8, 64, -10}, {0.81, 64, -120}}));
    const auto ns = notes(ev);
    dump("scoop", ns);
    CHECK(ns.size() == 1);
    float pitch = 0;
    for (const auto& e : ev)
        if (!ns.empty() && (e.bytes[0] & 0xF0) == 0xE0 && e.time / kSr < 0.7)
            pitch = static_cast<float>(ns[0].note) + bendOf(e);
    std::printf("  scoop: sounding pitch at 0.7 s = %.2f\n", pitch);
    CHECK(std::fabs(pitch - 64.0f) < 0.15f);
}

static void testSilenceNoiseAndBlocks() {
    std::vector<float> x(static_cast<std::size_t>(kSr), 0.0f);
    CHECK(notes(run(x)).empty());
    std::mt19937 rng(3);
    std::normal_distribution<float> g(0, 0.01f);  // ~ -40 dBFS hiss, above the gate
    for (auto& s : x) s = g(rng);
    CHECK(notes(run(x)).empty());

    const auto y = synth({{0.1, 60, -120}, {0.11, 60, -10}, {0.4, 60, -10}, {0.41, 60, -120}});
    const auto a = run(y, 1), b = run(y, 4096);
    bool same = a.size() == b.size();
    for (std::size_t i = 0; same && i < a.size(); ++i)
        same = a[i].time == b[i].time && a[i].bytes[0] == b[i].bytes[0] && a[i].bytes[1] == b[i].bytes[1] &&
               a[i].bytes[2] == b[i].bytes[2];
    CHECK(same);
}

// Bad input must not mute the engine, and prepare() mid-note must release it.
static void testEngineRecovery() {
    const auto y = synth({{0.1, 60, -120}, {0.11, 60, -10}, {0.6, 60, -10}, {0.61, 60, -120}});
    for (bool live : {false, true}) {
        Settings s;
        s.live = live;
        Voice2Midi v;
        v.prepare(kSr, s);
        Sink sink;
        auto feed = [&](const float* p, std::size_t len) {
            for (std::size_t pos = 0; pos < len; pos += 512) {
                v.process(p + pos, static_cast<int>(std::min<std::size_t>(512, len - pos)), sink);
                sink.blockStart += 512;
            }
        };
        std::vector<float> bad(4800, 0.0f);
        bad[10] = std::nanf("");
        bad[20] = HUGE_VALF;
        bad[30] = 3e38f;
        feed(bad.data(), bad.size());
        feed(y.data(), 19200);  // stop while the note sounds
        auto ns = notes(sink.ev);
        CHECK(ns.size() == 1 && ns[0].note == 60 && ns[0].off < 0);
        v.prepare(kSr, s);
        const std::vector<float> quiet(512, 0.0f);
        feed(quiet.data(), quiet.size());
        ns = notes(sink.ev);
        CHECK(ns.size() == 1 && ns[0].off >= 0);
    }
}

// Any mix of prepare()/reset()/process() must still deliver every note-off.
static void testRepeatedResetKeepsNoteOff() {
    const auto y = synth({{0.1, 60, -120}, {0.11, 60, -10}, {0.6, 60, -10}, {0.61, 60, -120}});
    const std::vector<float> quiet(512, 0.0f);
    for (bool live : {false, true}) {
        for (const char* calls : {"rr", "pp", "rprp", "r0r", "p0p"}) {  // '0' = empty block
            Settings s;
            s.live = live;
            Voice2Midi v;
            v.prepare(kSr, s);
            Sink sink;
            for (std::size_t pos = 0; pos < 19200; pos += 512) {
                v.process(y.data() + pos, static_cast<int>(std::min<std::size_t>(512, 19200 - pos)), sink);
                sink.blockStart += 512;
            }
            auto ns = notes(sink.ev);
            CHECK(ns.size() == 1 && ns[0].off < 0);
            for (const char* c = calls; *c; ++c) {
                if (*c == 'r') v.reset();
                else if (*c == 'p') v.prepare(kSr, s);
                else v.process(quiet.data(), 0, sink);
            }
            v.process(quiet.data(), 512, sink);
            ns = notes(sink.ev);
            CHECK(ns.size() == 1 && ns[0].off >= 0);
        }
    }
}

// A quiet leftover right after a note is not a new note; the same level as a
// clean attack from silence still is.
static void testQuietTailAndSoftAttack() {
    auto ns = notes(run(synth({{0.1, 60, -120}, {0.11, 60, -10}, {0.5, 60, -10}, {0.51, 60, -120},
                               {0.52, 55, -52}, {0.6, 55, -52}, {0.621, 55, -47}, {0.622, 62, -47},
                               {0.645, 62, -40}, {0.65, 62, -40}, {0.656, 62, -52}})));
    dump("quiet tail", ns);
    CHECK(ns.size() == 1);
    ns = notes(run(synth({{0.1, 60, -120}, {0.11, 60, -10}, {0.5, 60, -10}, {0.51, 60, -120},
                          {0.7, 62, -120}, {0.701, 62, -30}, {1.0, 62, -30}, {1.01, 62, -120}})));
    dump("soft attack", ns);
    CHECK(ns.size() == 2);
    if (ns.size() == 2) CHECK(ns[1].on / kSr - 0.7 < 0.030);
}

int main() {
    testRepeatedResetKeepsNoteOff();
    testQuietTailAndSoftAttack();
    testEngineRecovery();
    testAttackDelay();
    testVelocityAndRelease();
    testSoftAttackVelocity();
    testSequences();
    testVibratoIsBend();
    testScoopCorrectedByBend();
    testSilenceNoiseAndBlocks();
    std::printf("%d/%d checks passed\n", gChecks - gFailures, gChecks);
    return gFailures == 0 ? 0 : 1;
}
