// QA edge-case tests: sample rates, block sizes, bad input, extreme settings.
// CHECK fails the run. PROBE only reports a defect that is not fixed yet; turn
// it into a CHECK once the owner of the code fixes it.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <limits>
#include <numbers>
#include <random>
#include <vector>

#include "engine/voice_to_midi.hpp"

static int gFailures = 0, gChecks = 0, gDefects = 0;
#define CHECK(cond)                                                                                  \
    do {                                                                                             \
        ++gChecks;                                                                                   \
        if (!(cond)) { ++gFailures; std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); }   \
    } while (0)
#define PROBE(cond, what)                                                                            \
    do {                                                                                             \
        if (!(cond)) { ++gDefects; std::printf("KNOWN DEFECT: %s\n", what); }                        \
    } while (0)

using namespace tone;

struct Sink : MidiSink {
    std::int64_t blockStart = 0;
    int blockSize = 0;
    int badOffsets = 0;
    std::vector<MidiEvent> ev;
    void add(const std::uint8_t* b, int size, int off) override {
        if (off < 0 || off >= std::max(1, blockSize)) ++badOffsets;
        MidiEvent e;
        e.time = blockStart + off;
        for (int i = 0; i < size; ++i) e.bytes[i] = b[i];
        e.size = static_cast<std::uint8_t>(size);
        ev.push_back(e);
    }
};

static void feed(Voice2Midi& v, const std::vector<float>& x, Sink& sink, int block) {
    for (std::size_t pos = 0; pos < x.size(); pos += static_cast<std::size_t>(block)) {
        const int n = static_cast<int>(std::min<std::size_t>(static_cast<std::size_t>(block), x.size() - pos));
        sink.blockSize = n;
        v.process(x.data() + pos, n, sink);
        sink.blockStart += n;
    }
}

// Harmonic tone with 10 ms fades; appends to x.
static void tone_(std::vector<float>& x, double sr, double seconds, double midi, double amp) {
    const auto n = static_cast<std::size_t>(seconds * sr);
    const double f = 440.0 * std::exp2((midi - 69.0) / 12.0), fade = 0.01 * sr;
    for (std::size_t i = 0; i < n; ++i) {
        const double env = std::min({1.0, static_cast<double>(i) / fade, static_cast<double>(n - i) / fade});
        double s = 0;
        for (int h = 1; h <= 4; ++h) s += std::sin(2 * std::numbers::pi * f * h * static_cast<double>(i) / sr) / h;
        x.push_back(static_cast<float>(amp * env * s * 0.6));
    }
}
static void rest(std::vector<float>& x, double sr, double seconds) {
    x.insert(x.end(), static_cast<std::size_t>(seconds * sr), 0.0f);
}

static std::vector<int> noteOns(const std::vector<MidiEvent>& ev) {
    std::vector<int> out;
    for (const auto& e : ev)
        if ((e.bytes[0] & 0xF0) == 0x90 && e.bytes[2]) out.push_back(e.bytes[1]);
    return out;
}

// Number of notes still on after the stream; -1 for a note-off without a note-on.
static int hanging(const std::vector<MidiEvent>& ev) {
    std::array<std::array<int, 128>, 16> on{};
    int open = 0;
    for (const auto& e : ev) {
        const int st = e.bytes[0] & 0xF0, ch = e.bytes[0] & 0x0F;
        if (st == 0x90 && e.bytes[2]) { ++on[ch][e.bytes[1]]; ++open; }
        else if (st == 0x80) {
            if (on[ch][e.bytes[1]] == 0) return -1;
            --on[ch][e.bytes[1]];
            --open;
        }
    }
    return open;
}

static bool wellFormed(const std::vector<MidiEvent>& ev) {
    std::int64_t last = 0;
    for (const auto& e : ev) {
        if (e.time < last || !(e.bytes[0] & 0x80) || e.size < 2 || e.size > 3) return false;
        for (int i = 1; i < e.size; ++i)
            if (e.bytes[i] & 0x80) return false;
        last = e.time;
    }
    return true;
}

static std::vector<float> phrase(double sr, double amp = 0.3) {
    std::vector<float> x;
    rest(x, sr, 0.1);
    for (int m : {48, 60, 72}) { tone_(x, sr, 0.4, m, amp); rest(x, sr, 0.2); }
    rest(x, sr, 0.3);
    return x;
}

static void testSampleRatesAndBlocks() {
    for (double sr : {22050.0, 44100.0, 48000.0, 88200.0, 96000.0, 192000.0}) {
        for (int block : {1, 32, 441, 8192}) {
            Voice2Midi v;
            v.prepare(sr, Settings{});
            Sink s;
            feed(v, phrase(sr), s, block);
            const bool ok = noteOns(s.ev) == std::vector<int>{48, 60, 72} && hanging(s.ev) == 0 && wellFormed(s.ev) && !s.badOffsets;
            if (!ok) std::printf("  sr %.0f block %d: %zu notes, hanging %d\n", sr, block, noteOns(s.ev).size(), hanging(s.ev));
            CHECK(ok);
        }
        Voice2Midi v;
        v.prepare(sr, Settings{});
        const double ms = v.latencySamples() / sr * 1000.0;
        std::printf("  sr %.0f: latency %.1f ms\n", sr, ms);
        CHECK(ms > 80.0 && ms < 130.0);
    }
    // A zero-length block is legal for hosts and must not emit or crash.
    Voice2Midi v;
    v.prepare(48000, Settings{});
    Sink s;
    float dummy = 0;
    v.process(&dummy, 0, s);
    CHECK(s.badOffsets == 0);
}

static void testLevels() {
    // Silence, constant DC, and a hard-clipped note.
    for (float dc : {0.0f, 1.0f, -1.0f}) {
        Voice2Midi v;
        v.prepare(48000, Settings{});
        Sink s;
        feed(v, std::vector<float>(96000, dc), s, 512);
        CHECK(noteOns(s.ev).empty());
    }
    std::vector<float> x;
    rest(x, 48000, 0.1);
    tone_(x, 48000, 0.6, 57, 20.0);
    rest(x, 48000, 0.4);
    for (auto& a : x) a = std::clamp(a, -1.0f, 1.0f);
    Voice2Midi v;
    v.prepare(48000, Settings{});
    Sink s;
    feed(v, x, s, 512);
    CHECK(noteOns(s.ev) == std::vector<int>{57});
    CHECK(hanging(s.ev) == 0 && wellFormed(s.ev));
}

// One NaN or Inf sample from a misbehaving upstream plugin must not mute the
// engine for the rest of the session.
static void testBadSamples() {
    for (float bad : {std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity()}) {
        Voice2Midi v;
        v.prepare(48000, Settings{});
        Sink s;
        std::vector<float> first(4800, 0.0f);
        first[100] = bad;
        feed(v, first, s, 512);
        feed(v, phrase(48000), s, 512);
        std::printf("  after one %s sample: %zu of 3 notes\n", std::isnan(bad) ? "NaN" : "Inf", noteOns(s.ev).size());
        PROBE(noteOns(s.ev).size() == 3, "one NaN/Inf input sample mutes the engine until prepare() (DC blocker in feature_analyzer.cpp)");
    }
}

// 60 s held note with crescendo and diminuendo: one note, dynamics follow.
static void testLongNote() {
    std::vector<float> x;
    rest(x, 48000, 0.1);
    tone_(x, 48000, 60.0, 62, 0.5);
    const std::size_t a = 4800, n = x.size() - a;
    for (std::size_t i = a; i < x.size(); ++i) {
        const double u = static_cast<double>(i - a) / static_cast<double>(n);
        x[i] *= static_cast<float>(std::pow(10.0, (-30.0 + 30.0 * std::sin(std::numbers::pi * u)) / 20.0));
    }
    rest(x, 48000, 0.4);
    Voice2Midi v;
    v.prepare(48000, Settings{});
    Sink s;
    feed(v, x, s, 512);
    int lo = 127, hi = 0;
    for (const auto& e : s.ev)
        if ((e.bytes[0] & 0xF0) == 0xD0) { lo = std::min<int>(lo, e.bytes[1]); hi = std::max<int>(hi, e.bytes[1]); }
    std::printf("  60 s note: %zu note-ons, pressure %d..%d\n", noteOns(s.ev).size(), lo, hi);
    CHECK(noteOns(s.ev) == std::vector<int>{62});
    CHECK(hanging(s.ev) == 0 && wellFormed(s.ev));
    CHECK(hi - lo > 40);
}

// Every runtime setting at both ends: output stays legal and balanced.
static void testExtremeSettings() {
    for (int end : {0, 1}) {
        for (auto mode : {OutputMode::Mpe, OutputMode::Mono}) {
            for (auto legato : {LegatoMode::Retrigger, LegatoMode::Glide}) {
                Settings s;
                s.lookaheadMs = end ? 200.0f : 40.0f;
                auto& r = s.rt;
                r.mode = mode;
                r.legato = legato;
                r.a4Hz = end ? 466.0f : 415.0f;
                r.transpose = end ? 36 : -36;
                r.gateDb = end ? -20.0f : -80.0f;
                r.onsetSensitivity = r.strictness = static_cast<float>(end);
                r.minNoteMs = end ? 200.0f : 20.0f;
                r.gapMs = end ? 200.0f : 10.0f;
                r.velMinDb = end ? -10.0f : -70.0f;
                r.velMaxDb = end ? -40.0f : 0.0f;  // end=1: floor above ceiling
                r.velCurve = end ? 3.0f : 0.3f;
                r.mpeBendRange = end ? 96 : 1;
                r.monoBendRange = end ? 24 : 1;
                r.monoChannel = end ? 16 : 1;
                Voice2Midi v;
                v.prepare(48000, s);
                Sink sink;
                feed(v, phrase(48000, 0.5), sink, 256);
                CHECK(hanging(sink.ev) == 0 && wellFormed(sink.ev) && !sink.badOffsets);
                CHECK(!noteOns(sink.ev).empty());
            }
        }
    }
}

// Random settings changes while random notes sound: never a hanging note.
static void testRuntimeChurn() {
    std::mt19937 rng(11);
    auto pick = [&](int lo, int hi) { return std::uniform_int_distribution<int>(lo, hi)(rng); };
    std::vector<float> x;
    rest(x, 48000, 0.1);
    for (int i = 0; i < 40; ++i) {
        tone_(x, 48000, pick(3, 40) / 100.0, pick(45, 76), pick(5, 50) / 100.0);
        if (pick(0, 1)) rest(x, 48000, pick(1, 20) / 100.0);
    }
    rest(x, 48000, 0.5);
    Voice2Midi v;
    v.prepare(48000, Settings{});
    Sink s;
    for (std::size_t pos = 0; pos < x.size();) {
        const int n = static_cast<int>(std::min<std::size_t>(static_cast<std::size_t>(pick(1, 3000)), x.size() - pos));
        if (pick(0, 9) == 0) {
            RuntimeSettings r;
            r.mode = pick(0, 1) ? OutputMode::Mpe : OutputMode::Mono;
            r.legato = pick(0, 1) ? LegatoMode::Retrigger : LegatoMode::Glide;
            r.transpose = pick(-12, 12);
            r.monoChannel = pick(1, 16);
            r.strictness = static_cast<float>(pick(0, 10)) / 10.0f;
            v.setRuntime(r);
        }
        s.blockSize = n;
        v.process(x.data() + pos, n, s);
        s.blockStart += n;
        pos += static_cast<std::size_t>(n);
    }
    std::printf("  churn: %zu note-ons, hanging %d\n", noteOns(s.ev).size(), hanging(s.ev));
    CHECK(noteOns(s.ev).size() > 10);
    CHECK(hanging(s.ev) == 0 && wellFormed(s.ev) && !s.badOffsets);
}

// The plugin calls prepare() again when Instrument or Lookahead changes.
static void testPrepareMidNote() {
    std::vector<float> x;
    rest(x, 48000, 0.1);
    tone_(x, 48000, 0.6, 60, 0.3);
    x.resize(24000);  // stop while the note is sounding
    Voice2Midi v;
    v.prepare(48000, Settings{});
    Sink s;
    feed(v, x, s, 512);
    CHECK(hanging(s.ev) == 1);
    v.prepare(48000, Settings{});
    feed(v, std::vector<float>(48000, 0.0f), s, 512);
    PROBE(hanging(s.ev) == 0, "prepare() during a note never sends its note-off (stuck note on Instrument/Lookahead change)");
}

// One huge block, as an offline caller might pass.
static void testHugeBlock() {
    std::vector<float> x;
    for (int i = 0; i < 30; ++i) { tone_(x, 48000, 0.7, 60 + i % 5, 0.3); rest(x, 48000, 0.3); }
    rest(x, 48000, 0.5);
    Voice2Midi v;
    v.prepare(48000, Settings{});
    Sink s;
    feed(v, x, s, static_cast<int>(x.size()));
    std::printf("  one %zu-sample block: %zu of 30 notes, hanging %d\n", x.size(), noteOns(s.ev).size(), hanging(s.ev));
    // Steady tones only: dense expression in a huge block could still fill the queue.
    CHECK(noteOns(s.ev).size() == 30 && hanging(s.ev) == 0);
}

int main() {
    CHECK(RuntimeSettings{}.strictness == 0.5f);  // owner's product rule
    testSampleRatesAndBlocks();
    testLevels();
    testBadSamples();
    testLongNote();
    testExtremeSettings();
    testRuntimeChurn();
    testPrepareMidNote();
    testHugeBlock();
    std::printf("%d/%d checks passed, %d known defects\n", gChecks - gFailures, gChecks, gDefects);
    return gFailures == 0 ? 0 : 1;
}
