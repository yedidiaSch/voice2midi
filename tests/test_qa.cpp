// QA edge-case tests: sample rates, block sizes, bad input, extreme settings.
// CHECK fails the run. PROBE only reports a defect that is not fixed yet; turn
// it into a CHECK once the owner of the code fixes it.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <limits>
#include <map>
#include <numbers>
#include <random>
#include <string>
#include <vector>

#include "dsp/yin.hpp"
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
        CHECK(noteOns(s.ev).size() == 3);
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
    CHECK(hanging(s.ev) == 0);
}

// Voice with arbitrary pitch (MIDI) and amplitude over time.
template <class P, class A>
static void voice(std::vector<float>& x, double sr, double seconds, P pitch, A amp) {
    const auto n = static_cast<std::size_t>(seconds * sr);
    double phase = 0;
    for (std::size_t i = 0; i < n; ++i) {
        const double t = static_cast<double>(i) / sr;
        phase += 2 * std::numbers::pi * 440.0 * std::exp2((pitch(t) - 69.0) / 12.0) / sr;
        const double env = std::min({1.0, t / 0.01, (seconds - t) / 0.01});
        double s = 0;
        for (int h = 1; h <= 4; ++h) s += std::sin(h * phase) / h;
        x.push_back(static_cast<float>(amp(t) * env * s * 0.6));
    }
}

static std::vector<MidiEvent> run(const std::vector<float>& x, double sr, const Settings& s, int block) {
    Voice2Midi v;
    v.prepare(sr, s);
    Sink sink;
    feed(v, x, sink, block);
    CHECK(!sink.badOffsets);
    return sink.ev;
}

static std::vector<int> velocities(const std::vector<MidiEvent>& ev) {
    std::vector<int> out;
    for (const auto& e : ev)
        if ((e.bytes[0] & 0xF0) == 0x90 && e.bytes[2]) out.push_back(e.bytes[2]);
    return out;
}

static Settings mode(bool live) {
    Settings s;
    s.live = live;
    return s;
}

// Hosts call prepareToPlay() or reset() several times in a row; the note-off
// queued by the first call must survive the second.
static void testDoublePrepare() {
    std::vector<float> x;
    rest(x, 48000, 0.1);
    tone_(x, 48000, 0.6, 60, 0.3);
    x.resize(24000);
    for (bool live : {false, true}) {
        for (bool useReset : {false, true}) {
            Voice2Midi v;
            v.prepare(48000, mode(live));
            Sink s;
            feed(v, x, s, 512);
            CHECK(hanging(s.ev) == 1);
            for (int i = 0; i < 2; ++i) {
                if (useReset) v.reset();
                else v.prepare(48000, mode(live));
            }
            feed(v, std::vector<float>(48000, 0.0f), s, 512);
            const std::string what = std::string(live ? "Live" : "Studio") + ": " + (useReset ? "reset()" : "prepare()") +
                                     " twice during a note loses the note-off (queue_.clear() in Voice2Midi::reset)";
            if (hanging(s.ev) != 0) std::printf("  %s\n", what.c_str());
            CHECK(hanging(s.ev) == 0);
        }
    }
}

// Switching segmenter, output mode and channel through prepare() during a note.
static void testReconfigureMidNote() {
    std::vector<float> x;
    rest(x, 48000, 0.1);
    tone_(x, 48000, 0.6, 60, 0.3);
    x.resize(24000);
    for (bool live : {false, true}) {
        Voice2Midi v;
        v.prepare(48000, mode(live));
        Sink s;
        feed(v, x, s, 512);
        Settings next = mode(!live);
        next.rt.mode = OutputMode::Mono;
        next.rt.monoChannel = 5;
        next.rt.transpose = 7;
        v.prepare(48000, next);
        feed(v, std::vector<float>(48000, 0.0f), s, 512);
        CHECK(hanging(s.ev) == 0 && wellFormed(s.ev));
    }
}

static void testLiveRatesAndPresets() {
    for (double sr : {22050.0, 44100.0, 48000.0, 96000.0, 192000.0}) {
        for (const auto& preset : kPresets) {
            Settings st = mode(true);
            st.minHz = preset.minHz;
            st.maxHz = preset.maxHz;
            std::vector<float> x;
            rest(x, sr, 0.1);
            for (int m : {60, 64, 67}) { tone_(x, sr, 0.4, m, 0.3); rest(x, sr, 0.2); }
            const auto ev = run(x, sr, st, 441);
            const bool ok = noteOns(ev) == std::vector<int>{60, 64, 67} && hanging(ev) == 0 && wellFormed(ev);
            if (!ok) {
                std::printf("  live sr %.0f %s: hanging %d, notes", sr, preset.name, hanging(ev));
                for (int m : noteOns(ev)) std::printf(" %d", m);
                std::printf("\n");
            }
            CHECK(ok);
        }
    }
    Voice2Midi v;
    v.prepare(48000, mode(true));
    CHECK(v.latencySamples() == 0);
}

// The same audio must give the same MIDI whatever the host's block size.
static void testBlockInvariance() {
    std::vector<float> x;
    rest(x, 48000, 0.1);
    voice(x, 48000, 2.0, [](double t) { return 55 + 5 * std::min(1.0, std::max(0.0, t - 0.8) / 0.2); },
          [](double t) { return 0.05 + 0.3 * std::sin(std::numbers::pi * t / 2.0); });
    rest(x, 48000, 0.5);
    for (bool live : {false, true}) {
        const auto a = run(x, 48000, mode(live), 1);
        for (int block : {37, 512, 4096}) {
            const auto b = run(x, 48000, mode(live), block);
            CHECK(a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](const MidiEvent& p, const MidiEvent& q) {
                      return p.time == q.time && p.size == q.size && std::equal(p.bytes, p.bytes + p.size, q.bytes);
                  }));
        }
    }
}

// Product rule: louder singing gives higher velocity, in both modes, also when
// the note swells in slowly as voices do.
static void testDynamics() {
    for (double attack : {0.01, 0.08}) {
        for (bool live : {false, true}) {
            std::vector<float> x;
            rest(x, 48000, 0.1);
            for (double a : {0.03, 0.12, 0.5}) {
                voice(x, 48000, 0.5, [](double) { return 60.0; }, [&](double t) { return a * std::min(1.0, t / attack); });
                rest(x, 48000, 0.3);
            }
            const auto ev = run(x, 48000, mode(live), 512);
            const auto vel = velocities(ev);
            std::printf("  %s attack %.0f ms: %zu notes, velocities", live ? "live" : "studio", attack * 1000, vel.size());
            for (int q : vel) std::printf(" %d", q);
            std::printf("\n");
            CHECK(vel.size() == 3 && vel[0] < vel[1] && vel[1] < vel[2]);
        }
    }
}

// Note + bend (Mono mode, bend range 2) heard at a sample time; 0 when silent.
static double heardAt(const std::vector<MidiEvent>& ev, std::int64_t t) {
    double bend = 0;
    int note = -1;
    for (const auto& e : ev) {
        if (e.time > t) break;
        const int status = e.bytes[0] & 0xF0;
        if (status == 0xE0) bend = ((e.bytes[1] | e.bytes[2] << 7) - 8192) / 8192.0 * 2;
        if (status == 0x90 && e.bytes[2]) note = e.bytes[1];
        else if (status == 0x80 && e.bytes[1] == note) note = -1;
    }
    return note < 0 ? 0.0 : note + bend;
}

// Default strictness: vibrato stays one note, a scoop up lands on the target.
static void testVibratoAndScoop() {
    for (bool live : {false, true}) {
        for (double depth : {0.5, 0.8}) {
            std::vector<float> x;
            rest(x, 48000, 0.1);
            voice(x, 48000, 3.0, [&](double t) { return 62 + depth * std::sin(2 * std::numbers::pi * 5.5 * t); },
                  [](double) { return 0.3; });
            rest(x, 48000, 0.4);
            const auto ev = run(x, 48000, mode(live), 512);
            std::printf("  %s vibrato +-%.0f cents: %zu notes\n", live ? "live" : "studio", depth * 100, noteOns(ev).size());
            CHECK(hanging(ev) == 0);
            if (depth < 0.6) CHECK(noteOns(ev) == std::vector<int>{62});
            else CHECK(noteOns(ev).size() == 1);
        }
        for (double from : {1.0, 2.0, 3.0}) {
            std::vector<float> x;
            rest(x, 48000, 0.1);
            voice(x, 48000, 1.0, [&](double t) { return 62 - from * std::max(0.0, 1.0 - t / 0.15); }, [](double) { return 0.3; });
            rest(x, 48000, 0.4);
            Settings st = mode(live);
            st.rt.mode = OutputMode::Mono;
            const auto ev = run(x, 48000, st, 512);
            const double end = heardAt(ev, static_cast<std::int64_t>(0.8 * 48000));
            std::printf("  %s scoop from -%.0f st: notes", live ? "live" : "studio", from);
            for (int m : noteOns(ev)) std::printf(" %d", m);
            std::printf(", heard %.2f at 0.8 s\n", end);
            CHECK(std::fabs(end - 62) < 0.15 && hanging(ev) == 0);
            // Live is causal and may keep the note it opened on; Studio looks ahead.
            if (!live) CHECK(noteOns(ev) == std::vector<int>{62});
        }
    }
}

// Auto-tune changes note names only: note + bend stays the sung pitch.
static void testAutoTune() {
    for (double cents : {-40.0, 40.0, 50.0}) {
        std::vector<float> x;
        rest(x, 48000, 0.1);
        const std::vector<int> song{60, 62, 64, 65, 67, 65, 64, 62, 60, 62, 64, 60};
        for (int m : song) {
            voice(x, 48000, 0.5, [&](double) { return m + cents / 100; }, [](double) { return 0.3; });
            rest(x, 48000, 0.2);
        }
        Settings st;
        st.rt.autoTune = true;
        st.rt.mode = OutputMode::Mono;
        st.rt.monoBendRange = 2;
        const auto ev = run(x, 48000, st, 512);
        double worst = 0;
        for (std::size_t k = 0; k < song.size(); ++k) {  // middle of each note
            const auto t = static_cast<std::int64_t>((0.1 + 0.7 * static_cast<double>(k) + 0.3) * 48000);
            worst = std::max(worst, std::fabs(heardAt(ev, t) - (song[k] + cents / 100)));
        }
        std::printf("  auto-tune %+.0f cents: %zu notes, worst note+bend error %.0f cents\n", cents, noteOns(ev).size(), worst * 100);
        CHECK(noteOns(ev).size() == song.size() && hanging(ev) == 0);
        CHECK(worst < 0.15);
    }
}

// The FFT difference function must find the same pitch as the direct loop.
static void testFftYin() {
    std::mt19937 rng(3);
    std::uniform_real_distribution<float> u(0.0f, 1.0f);
    int frames = 0, disagree = 0;
    for (float sr : {22050.0f, 44100.0f, 48000.0f, 96000.0f, 192000.0f}) {
        YinConfig c;
        c.sampleRate = sr;
        c.minHz = 70;
        c.maxHz = 1500;
        c.window = static_cast<std::size_t>(sr * 0.02f);
        YinDetector fast(c);
        c.directDifference = true;
        YinDetector slow(c);
        std::vector<float> f(fast.frameSize() + 1);
        for (int i = 0; i < 200; ++i) {
            const float hz = 75.0f * std::pow(18.0f, u(rng)), amp = std::pow(10.0f, -4.0f * u(rng)), noise = 0.05f * u(rng);
            for (std::size_t n = 0; n < f.size(); ++n) {
                const float w = 2.0f * std::numbers::pi_v<float> * hz * static_cast<float>(n) / sr;
                f[n] = amp * (std::sin(w) + 0.5f * std::sin(2 * w) + noise * (u(rng) - 0.5f));
            }
            const auto a = fast.process(f.data()), b = slow.process(f.data());
            ++frames;
            if (a.voiced != b.voiced || (a.voiced && std::fabs(12 * std::log2(a.frequency / b.frequency)) > 0.05f)) ++disagree;
        }
    }
    std::printf("  FFT vs direct YIN: %d of %d frames disagree\n", disagree, frames);
    CHECK(disagree == 0);
}

// Live mode under random blocks and settings changes: never a hanging note.
static void testLiveChurn() {
    std::mt19937 rng(23);
    auto pick = [&](int lo, int hi) { return std::uniform_int_distribution<int>(lo, hi)(rng); };
    std::vector<float> x;
    for (int i = 0; i < 80; ++i) {
        tone_(x, 48000, pick(2, 30) / 100.0, pick(40, 80), pick(2, 90) / 100.0);
        if (pick(0, 1)) rest(x, 48000, pick(1, 15) / 100.0);
    }
    rest(x, 48000, 0.5);
    Voice2Midi v;
    v.prepare(48000, mode(true));
    Sink s;
    for (std::size_t pos = 0; pos < x.size();) {
        const int n = static_cast<int>(std::min<std::size_t>(static_cast<std::size_t>(pick(0, 3000)), x.size() - pos));
        if (pick(0, 9) == 0) {
            RuntimeSettings r;
            r.mode = pick(0, 1) ? OutputMode::Mpe : OutputMode::Mono;
            r.legato = pick(0, 1) ? LegatoMode::Retrigger : LegatoMode::Glide;
            r.transpose = pick(-36, 36);
            r.monoChannel = pick(1, 16);
            r.strictness = static_cast<float>(pick(0, 10)) / 10.0f;
            r.onsetSensitivity = static_cast<float>(pick(0, 10)) / 10.0f;
            v.setRuntime(r);
        }
        s.blockSize = n;
        v.process(x.data() + pos, n, s);
        s.blockStart += n;
        pos += static_cast<std::size_t>(n);
    }
    std::printf("  live churn: %zu note-ons, hanging %d\n", noteOns(s.ev).size(), hanging(s.ev));
    CHECK(noteOns(s.ev).size() > 20);
    CHECK(hanging(s.ev) == 0 && wellFormed(s.ev) && !s.badOffsets);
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

static void printNotes(const char* what, const std::vector<MidiEvent>& ev) {
    std::printf("  %s: %zu notes [", what, noteOns(ev).size());
    int shown = 0;
    for (int m : noteOns(ev))
        if (shown++ < 12) std::printf(" %d", m);
    std::printf(" ], hanging %d\n", hanging(ev));
}

// Vibrato at many rates, depths, centres (also off pitch) and sample rates.
static void testVibratoMatrix() {
    for (bool live : {false, true}) {
        int total = 0, split = 0;
        std::map<std::pair<int, int>, int> by;  // (depth, centre) in cents -> split cases of 9
        for (double sr : {44100.0, 48000.0, 96000.0})
            for (double rate : {4.5, 5.5, 7.0})
                for (double depth : {0.3, 0.5, 0.8})
                    for (double centre : {62.0, 62.3, 62.45, 45.0, 74.0}) {
                        std::vector<float> x;
                        rest(x, sr, 0.1);
                        voice(x, sr, 2.5, [&](double t) { return centre + depth * std::sin(2 * std::numbers::pi * rate * t); },
                              [](double) { return 0.3; });
                        rest(x, sr, 0.4);
                        const auto ev = run(x, sr, mode(live), 512);
                        CHECK(hanging(ev) == 0 && wellFormed(ev));
                        ++total;
                        if (noteOns(ev).size() != 1) {
                            ++split;
                            ++by[{static_cast<int>(std::lround(depth * 100)), static_cast<int>(std::lround(centre * 100))}];
                        }
                        // Up to +-50 cents around an in-tune centre must be one note.
                        // Wider too around 62 and 74, and everywhere in tune in Live.
                        if (centre == std::floor(centre) && (depth < 0.6 || live || centre != 45.0))
                            CHECK(noteOns(ev).size() == 1);
                    }
        std::printf("  %s vibrato matrix: %d of %d cases are not exactly one note;", live ? "LIVE" : "STUDIO", split, total);
        for (const auto& [k, c] : by) std::printf(" +-%d@%.2f:%d/9", k.first, k.second / 100.0, c);
        std::printf("\n");
    }
}

// Vibrato handling must not swallow real steps sung with vibrato.
static void testStepsWithVibrato() {
    for (bool live : {false, true}) {
        for (double step : {1.0, 2.0, 4.0}) {
            std::vector<float> x;
            rest(x, 48000, 0.1);
            voice(x, 48000, 3.0,
                  [&](double t) { return 60 + (t > 1.0 && t <= 2.0 ? step : 0.0) + 0.5 * std::sin(2 * std::numbers::pi * 5.5 * t); },
                  [](double) { return 0.3; });
            rest(x, 48000, 0.4);
            const auto ev = run(x, 48000, mode(live), 512);
            char what[96];
            std::snprintf(what, sizeof what, "%s 60 -> +%.0f -> 60 legato with vibrato", live ? "live" : "studio", step);
            printNotes(what, ev);
            CHECK(hanging(ev) == 0);
            // The same without vibrato.
            std::vector<float> y;
            rest(y, 48000, 0.1);
            voice(y, 48000, 3.0, [&](double t) { return 60 + (t > 1.0 && t <= 2.0 ? step : 0.0); }, [](double) { return 0.3; });
            rest(y, 48000, 0.4);
            const auto plain = run(y, 48000, mode(live), 512);
            std::snprintf(what, sizeof what, "%s the same +%.0f, no vibrato", live ? "live" : "studio", step);
            printNotes(what, plain);
            const int top = 60 + static_cast<int>(step);
            CHECK((noteOns(plain) == std::vector<int>{60, top, 60}));
            if (!live) CHECK((noteOns(ev) == std::vector<int>{60, top, 60}));
            else PROBE((noteOns(ev) == std::vector<int>{60, top, 60}), "Live: legato steps sung with vibrato get wrong note names");
        }
        // Plain legato scale, 150 ms per step.
        std::vector<float> x;
        rest(x, 48000, 0.1);
        voice(x, 48000, 1.2, [](double t) { const int s[] = {60, 62, 64, 65, 67, 65, 64, 62}; return double(s[std::min(7, int(t / 0.15))]); },
              [](double) { return 0.3; });
        rest(x, 48000, 0.4);
        const auto ev = run(x, 48000, mode(live), 512);
        printNotes(live ? "live legato scale (8 expected)" : "studio legato scale (8 expected)", ev);
        CHECK(noteOns(ev).size() >= 6 && hanging(ev) == 0);
    }
}

// A note must end whatever follows it, and non-singing must not make notes.
static void testReleaseAndNoise() {
    std::mt19937 rng(5);
    std::uniform_real_distribution<float> u(-1.0f, 1.0f);
    for (bool live : {false, true}) {
        const char* name = live ? "live" : "studio";
        for (double db : {-60.0, -46.0, -30.0, -10.0}) {
            std::vector<float> x;
            rest(x, 48000, 0.1);
            tone_(x, 48000, 0.5, 60, 0.3);
            const auto amp = static_cast<float>(std::pow(10.0, db / 20.0) * std::sqrt(3.0));
            for (int i = 0; i < 96000; ++i) x.push_back(amp * u(rng));
            const auto ev = run(x, 48000, mode(live), 512);
            char what[96];
            std::snprintf(what, sizeof what, "%s note then %.0f dB white noise", name, db);
            printNotes(what, ev);
            CHECK(hanging(ev) == 0 && noteOns(ev).size() >= 1);
        }
        std::vector<float> clicks(96000, 0.0f);
        for (std::size_t i = 1000; i < clicks.size(); i += 7000) clicks[i] = 1.0f;
        CHECK(noteOns(run(clicks, 48000, mode(live), 512)).empty());

        // Mains hum below the lowest note must stay silent.
        std::vector<float> hum;
        for (int i = 0; i < 96000; ++i) hum.push_back(static_cast<float>(0.1 * std::sin(2 * std::numbers::pi * 50.0 * i / 48000)));
        const auto h = run(hum, 48000, mode(live), 512);
        printNotes(live ? "live 50 Hz hum" : "studio 50 Hz hum", h);

        // Gate raised above the signal, and legato switched, while a note sounds.
        std::vector<float> x;
        rest(x, 48000, 0.1);
        tone_(x, 48000, 2.0, 60, 0.05);
        Voice2Midi v;
        v.prepare(48000, mode(live));
        Sink s;
        feed(v, {x.begin(), x.begin() + 24000}, s, 512);
        CHECK(hanging(s.ev) == 1);
        RuntimeSettings r;
        r.gateDb = -20.0f;
        r.legato = LegatoMode::Glide;
        v.setRuntime(r);
        feed(v, {x.begin() + 24000, x.begin() + 72000}, s, 512);
        std::printf("  %s gate raised above a sounding note: hanging %d\n", name, hanging(s.ev));
        CHECK(hanging(s.ev) == 0);
    }
}

static std::vector<float> steady(double sr, double seconds, auto pitch) {
    std::vector<float> x;
    rest(x, sr, 0.1);
    voice(x, sr, seconds, pitch, [](double) { return 0.3; });
    rest(x, sr, 0.4);
    return x;
}

// Holding vibrato as one note must not hide what was sung: after a wide vibrato a
// small step still gets its own name, and note + bend follows the voice.
static void testVibratoHidesNothing() {
    for (bool live : {false, true}) {
        const char* name = live ? "live" : "studio";
        for (double step : {-2.0, -1.0, 1.0, 2.0}) {
            const auto x = steady(48000, 3.0, [&](double t) {
                return t < 1.5 ? 60 + 0.8 * std::sin(2 * std::numbers::pi * 5.5 * t) : 60 + step;
            });
            const auto ev = run(x, 48000, mode(live), 512);
            char what[96];
            std::snprintf(what, sizeof what, "%s +-80 vibrato then steady %+.0f st", name, step);
            printNotes(what, ev);
            const auto ons = noteOns(ev);
            CHECK(hanging(ev) == 0 && !ons.empty());
            PROBE(!ons.empty() && ons.back() == 60 + static_cast<int>(step), what);
        }
        for (double depth : {0.5, 0.8}) {
            auto pitch = [&](double t) { return 62 + depth * std::sin(2 * std::numbers::pi * 5.5 * t); };
            Settings st = mode(live);
            st.rt.mode = OutputMode::Mono;
            const auto ev = run(steady(48000, 3.0, pitch), 48000, st, 512);
            const double delay = [&] { Voice2Midi v; v.prepare(48000, st); return v.latencySamples() / 48000.0; }();
            // Live has 0 reported latency: find the analysis lag that fits best.
            double best = 1e9;
            for (double lag = 0.0; lag <= 0.04; lag += 0.002) {
                double sum = 0;
                int n = 0;
                for (double t = 0.5; t < 2.5; t += 0.005, ++n) {
                    const double e = heardAt(ev, static_cast<std::int64_t>((0.1 + t + delay + lag) * 48000)) - pitch(t);
                    sum += e * e;
                }
                best = std::min(best, std::sqrt(sum / n));
            }
            std::printf("  %s +-%.0f cents: note+bend rms error %.0f cents\n", name, depth * 100, best * 100);
            CHECK(best < 0.25);
        }
    }
}

// Vibrato around an in-tune pitch must be named after that pitch, not after the
// side of the wave the attack happened to land on (synths without bend play the name).
static void testVibratoNames() {
    for (bool live : {false, true}) {
        int wrong = 0, total = 0;
        std::map<int, int> byDepth;
        for (double centre : {48.0, 60.0, 62.0, 69.0})
            for (double depth : {0.3, 0.5, 0.6, 0.7, 0.8})
                for (double rate : {4.5, 5.5, 7.0})
                    for (double dir : {1.0, -1.0}) {
                        const auto ev = run(steady(48000, 2.0, [&](double t) {
                            return centre + dir * depth * std::sin(2 * std::numbers::pi * rate * t);
                        }), 48000, mode(live), 512);
                        const auto ons = noteOns(ev);
                        ++total;
                        if (ons.empty() || ons.front() != static_cast<int>(centre)) {
                            ++wrong;
                            ++byDepth[static_cast<int>(std::lround(depth * 100))];
                            if (depth < 0.55) std::printf("    wrong at +-%.0f: centre %.0f rate %.1f dir %+.0f\n", depth * 100, centre, rate, dir);
                        }
                    }
        std::printf("  %s vibrato names: %d of %d wrong;", live ? "live" : "studio", wrong, total);
        for (auto [d, c] : byDepth) std::printf(" +-%d:%d/24", d, c);
        std::printf("\n");
        CHECK(byDepth[30] == 0 && byDepth[50] == 0);
        if (live) CHECK(wrong == 0);
        else PROBE(wrong == 0, "Studio: vibrato of +-60 cents or more around an in-tune pitch is named a semitone off");
    }
}

// A quiet note sung right after a loud one must not be taken for its tail, and
// velocity must follow loudness on slow (sung) attacks too.
static void testSoftAfterLoudAndSlowAttacks() {
    for (bool live : {false, true}) {
        const char* name = live ? "live" : "studio";
        for (double gap : {0.05, 0.15, 0.3}) {
            for (double soft : {0.08, 0.03}) {
                std::vector<float> x;
                rest(x, 48000, 0.1);
                tone_(x, 48000, 0.5, 60, 0.5);
                rest(x, 48000, gap);
                const double start = static_cast<double>(x.size()) / 48000;
                voice(x, 48000, 0.6, [](double) { return 64.0; }, [&](double t) { return soft * std::min(1.0, t / 0.08); });
                rest(x, 48000, 0.4);
                const Settings st = mode(live);
                const auto ev = run(x, 48000, st, 64);
                double onMs = -1;
                Voice2Midi v;
                v.prepare(48000, st);
                for (const auto& e : ev)
                    if ((e.bytes[0] & 0xF0) == 0x90 && e.bytes[2] && e.bytes[1] == 64 && onMs < 0)
                        onMs = (static_cast<double>(e.time - v.latencySamples()) / 48000 - start) * 1000;
                std::printf("  %s soft %.2f after loud, gap %.0f ms: note-on %.0f ms after start\n", name, soft, gap * 1000, onMs);
                CHECK(noteOns(ev) == (std::vector<int>{60, 64}) && hanging(ev) == 0);
            }
        }
        for (double attack : {0.04, 0.15, 0.3}) {
            std::printf("  %s attack %3.0f ms, velocity at amp 0.03/0.12/0.5:", name, attack * 1000);
            std::vector<int> all;
            for (double a : {0.03, 0.12, 0.5}) {
                std::vector<float> x;
                rest(x, 48000, 0.1);
                voice(x, 48000, 0.8, [](double) { return 60.0; }, [&](double t) { return a * std::min(1.0, t / attack); });
                rest(x, 48000, 0.4);
                const auto vel = velocities(run(x, 48000, mode(live), 512));
                all.push_back(vel.empty() ? 0 : vel.front());
                std::printf(" %d", all.back());
            }
            std::printf("\n");
            CHECK(all[0] > 0 && all[0] <= all[1] && all[1] <= all[2]);
            if (!live) CHECK(all[0] > 1 && all[2] - all[0] > 40);
            else PROBE(all[0] > 1 && all[2] - all[0] > 40, "Live: slow attacks get velocity 1 / a collapsed range");
        }
    }
}

// Breath-like noise bursts and unpitched consonants must not make notes.
static void testBreath() {
    std::mt19937 rng(17);
    std::uniform_real_distribution<float> u(-1.0f, 1.0f);
    for (bool live : {false, true}) {
        for (double coeff : {1.0, 0.3, 0.1, 0.03}) {  // white .. strongly low-passed
            std::vector<float> x;
            double lp = 0;
            for (int i = 0; i < 48000 * 6; ++i) {
                lp += coeff * (u(rng) - lp);
                const double t = std::fmod(i / 48000.0, 0.5);
                const double env = t < 0.25 ? std::sin(std::numbers::pi * t / 0.25) : 0.0;
                x.push_back(static_cast<float>(env * lp * 0.3 / std::sqrt(coeff)));
            }
            const auto ev = run(x, 48000, mode(live), 512);
            std::printf("  %s breath low-pass %.2f: %zu notes in 12 bursts\n", live ? "live" : "studio", coeff, noteOns(ev).size());
            CHECK(hanging(ev) == 0);
            if (coeff > 0.5) CHECK(noteOns(ev).empty());
        }
    }
}

// reset() at any block boundary: nothing stays on and no orphan note-off.
static void testResetAnywhere() {
    const auto x = phrase(48000);
    for (bool live : {false, true}) {
        int stuck = 0, orphan = 0;
        for (std::size_t cut = 512; cut < x.size(); cut += 512) {
            Voice2Midi v;
            v.prepare(48000, mode(live));
            Sink s;
            feed(v, {x.begin(), x.begin() + static_cast<std::ptrdiff_t>(cut)}, s, 512);
            v.reset();
            feed(v, std::vector<float>(48000, 0.0f), s, 512);
            const int h = hanging(s.ev);
            stuck += h > 0;
            orphan += h < 0;
        }
        std::printf("  %s reset at every block: %d stuck, %d orphan note-offs\n", live ? "live" : "studio", stuck, orphan);
        CHECK(stuck == 0);
        CHECK(orphan == 0);
    }
}

// Studio reads a soft attack's velocity from the whole lookahead. Every sample
// rate and lookahead: louder swells must stay louder, and never velocity 1.
static void testSoftAttackRatesAndLookahead() {
    for (double sr : {44100.0, 48000.0, 96000.0}) {
        for (float look : {40.0f, 80.0f, 200.0f}) {
            for (double attack : {0.08, 0.15, 0.3}) {
                Settings st;
                st.lookaheadMs = look;
                int v[3] = {};
                int i = 0;
                for (double a : {0.03, 0.12, 0.5}) {
                    std::vector<float> x;
                    rest(x, sr, 0.1);
                    voice(x, sr, 0.8, [](double) { return 60.0; }, [&](double t) { return a * std::min(1.0, t / attack); });
                    rest(x, sr, 0.5);
                    const auto vel = velocities(run(x, sr, st, 441));
                    CHECK(!vel.empty());
                    CHECK(vel.size() == 1);
                    v[i++] = vel.empty() ? 0 : vel.front();
                }
                if (sr == 48000.0)
                    std::printf("  studio lookahead %.0f attack %.0f ms: velocity %d / %d / %d\n", look, attack * 1000, v[0], v[1], v[2]);
                CHECK(v[0] > 1 && v[0] <= v[1] && v[1] < v[2]);
            }
        }
    }
}

// Which Lookahead values attack a single swell twice?
static void testDoubleAttackByLookahead() {
    for (bool live : {false, true}) {
        for (float look : {40.0f, 50.0f, 60.0f, 70.0f, 80.0f}) {
            if (live && look > 40.0f) continue;
            Settings st = mode(live);
            st.lookaheadMs = look;
            int doubled = 0, total = 0;
            for (double attack : {0.04, 0.08, 0.15, 0.3}) {
                for (double a : {0.03, 0.12, 0.5}) {
                    std::vector<float> x;
                    rest(x, 48000, 0.1);
                    voice(x, 48000, 0.8, [](double) { return 60.0; }, [&](double t) { return a * std::min(1.0, t / attack); });
                    rest(x, 48000, 0.5);
                    ++total;
                    doubled += noteOns(run(x, 48000, st, 512)).size() > 1;
                }
            }
            std::printf("  %s lookahead %.0f ms: %d of %d swells attacked twice\n", live ? "live" : "studio", look, doubled, total);
            CHECK(doubled == 0);
        }
    }
}

// The short-lookahead re-attack guard switches off at 70 ms: both sides of that
// edge, at the common sample rates, and it must not swallow real repeated notes.
static void testReattackGuardEdges() {
    for (double sr : {44100.0, 48000.0, 96000.0}) {
        for (float look : {40.0f, 45.0f, 55.0f, 65.0f, 69.0f, 70.0f, 75.0f}) {
            Settings st;
            st.lookaheadMs = look;
            int doubled = 0;
            for (double attack : {0.06, 0.1, 0.2, 0.4}) {
                for (double a : {0.02, 0.06, 0.25, 0.8}) {
                    std::vector<float> x;
                    rest(x, sr, 0.1);
                    voice(x, sr, 0.8, [](double) { return 60.0; }, [&](double t) { return a * std::min(1.0, t / attack); });
                    rest(x, sr, 0.5);
                    doubled += noteOns(run(x, sr, st, 512)).size() != 1;
                }
            }
            if (doubled) std::printf("  sr %.0f lookahead %.0f: %d of 16 swells not exactly one note\n", sr, look, doubled);
            CHECK(doubled == 0);
            // Same pitch repeated, note-ons 90 to 180 ms apart.
            for (double len : {0.07, 0.1, 0.15}) {
                std::vector<float> x;
                rest(x, sr, 0.1);
                for (int k = 0; k < 4; ++k) { tone_(x, sr, len, 60, 0.3); rest(x, sr, 0.03); }
                rest(x, sr, 0.5);
                const auto ev = run(x, sr, st, 512);
                if (noteOns(ev).size() != 4)
                    std::printf("  sr %.0f lookahead %.0f: 4 repeats of %.0f ms gave %zu notes\n", sr, look, len * 1000, noteOns(ev).size());
                CHECK(noteOns(ev).size() == 4 && hanging(ev) == 0);
            }
        }
    }
}

// A soft note must not borrow its velocity from the loud note that follows it,
// nor from a crescendo sung after the attack.
static void testVelocityNotBorrowed() {
    for (bool live : {false, true}) {
        for (float look : {40.0f, 80.0f, 120.0f, 200.0f}) {
            if (live && look != 80.0f) continue;  // Live ignores lookahead
            Settings st = mode(live);
            st.lookaheadMs = look;
            auto firstVel = [&](double length, double gap, bool follow) {
                std::vector<float> x;
                rest(x, 48000, 0.1);
                voice(x, 48000, length, [](double) { return 60.0; }, [](double) { return 0.03; });
                rest(x, 48000, gap);
                if (follow) voice(x, 48000, 0.5, [](double) { return 64.0; }, [](double) { return 0.5; });
                rest(x, 48000, 0.5);
                const auto vel = velocities(run(x, 48000, st, 512));
                return vel.empty() ? 0 : vel.front();
            };
            for (double length : {0.1, 0.15, 0.4}) {
                for (double gap : {0.0, 0.03, 0.06}) {
                    const int alone = firstVel(length, gap, false), followed = firstVel(length, gap, true);
                    if (followed > alone + 5)
                        std::printf("  %s lookahead %.0f: soft %.0f ms note, gap %.0f ms, velocity %d alone but %d before a loud note\n",
                                    live ? "live" : "studio", look, length * 1000, gap * 1000, alone, followed);
                    CHECK(followed <= alone + 5);
                }
            }
            // Soft onset, then a slow swell to loud over one second.
            std::vector<float> x;
            rest(x, 48000, 0.1);
            voice(x, 48000, 1.5, [](double) { return 60.0; },
                  [](double t) { return 0.03 + 0.47 * std::clamp(t - 0.05, 0.0, 1.0); });
            rest(x, 48000, 0.5);
            const auto vel = velocities(run(x, 48000, st, 512));
            std::printf("  %s lookahead %.0f soft onset then 1 s crescendo: velocity %d\n", live ? "live" : "studio", look,
                        vel.empty() ? 0 : vel.front());
            CHECK(vel.size() == 1 && vel.front() < 80);
        }
    }
}

int main() {
    testVibratoMatrix();
    testStepsWithVibrato();
    testReleaseAndNoise();
    CHECK(RuntimeSettings{}.strictness == 0.5f);  // owner's product rule
    testSampleRatesAndBlocks();
    testLevels();
    testBadSamples();
    testLongNote();
    testExtremeSettings();
    testRuntimeChurn();
    testPrepareMidNote();
    testHugeBlock();
    testDoublePrepare();
    testReconfigureMidNote();
    testLiveRatesAndPresets();
    testBlockInvariance();
    testDynamics();
    testVibratoAndScoop();
    testAutoTune();
    testFftYin();
    testLiveChurn();
    testVibratoHidesNothing();
    testSoftAfterLoudAndSlowAttacks();
    testBreath();
    testResetAnywhere();
    testVibratoNames();
    testSoftAttackRatesAndLookahead();
    testDoubleAttackByLookahead();
    testReattackGuardEdges();
    testVelocityNotBorrowed();
    std::printf("%d/%d checks passed, %d known defects\n", gChecks - gFailures, gChecks, gDefects);
    return gFailures == 0 ? 0 : 1;
}
