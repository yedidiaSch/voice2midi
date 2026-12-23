// NoteSegmenter tests on synthetic feature frames: tuning reference and scoops.
#include <cmath>
#include <cstdio>
#include <functional>
#include <vector>

#include "engine/voice_to_midi.hpp"
#include "midi/note_segmenter.hpp"

static int gFailures = 0;
#define CHECK(cond)                                                                                \
    do {                                                                                           \
        if (!(cond)) { ++gFailures; std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); } \
    } while (0)

using namespace tone;

constexpr double kSr = 48000;
constexpr int kHop = 128;

struct Result {
    std::vector<int> notes;
    float offset = 0;
    float maxBendError = 0;  // |note + bend - sung pitch| on held frames
};

// Notes of `dur` seconds separated by 100 ms of silence; pitch(i, u) is the MIDI
// pitch of note i at u seconds into it.
static Result sing(const RuntimeSettings& rt, int count, double dur, const std::function<float(int, double)>& pitch) {
    NoteSegmenter seg;
    seg.prepare(kSr, kHop, 80.0f);
    seg.setRuntime(rt);
    Result r;
    std::vector<float> sung;
    ExprEvent out[NoteSegmenter::kMaxEventsPerFrame];
    const double period = dur + 0.1;
    const auto total = static_cast<int>((period * count + 0.3) * kSr / kHop);
    int note = 0;
    for (int f = 0; f < total; ++f) {
        const double time = f * kHop / kSr;
        const int i = static_cast<int>(time / period);
        const double u = time - i * period;
        FeatureFrame fr{};
        fr.time = f * kHop;
        fr.voiced = i < count && u < dur;
        fr.levelDb = fr.voiced ? -15.0f : -90.0f;
        const float m = fr.voiced ? pitch(i, u) : 0.0f;
        fr.f0 = fr.voiced ? 440.0f * std::exp2((m - 69.0f) / 12.0f) : 0.0f;
        sung.push_back(m);
        const int n = seg.push(fr, out);
        const int t = f - seg.lookaheadFrames();
        for (int k = 0; k < n; ++k) {
            if (out[k].type == ExprEvent::Type::NoteOn) {
                note = out[k].note;
                r.notes.push_back(note);
            } else if (out[k].type == ExprEvent::Type::Bend) {
                const float real = sung[static_cast<std::size_t>(t)];
                if (real > 0) r.maxBendError = std::max(r.maxBendError, std::fabs(static_cast<float>(note) + out[k].bend - real));
            }
        }
    }
    r.offset = seg.tuningOffset();
    return r;
}

// A singer 40 cents sharp whose pitch wobbles across the semitone boundary.
static void testSharpSinger() {
    const int scale[] = {60, 62, 64, 65, 67, 69, 71, 72, 71, 69, 67, 65};
    auto pitch = [&](int i, double u) {
        return static_cast<float>(scale[i]) + 0.4f + 0.2f * static_cast<float>(std::sin(2 * 3.14159265 * 5.5 * u));
    };
    RuntimeSettings on, off;
    on.autoTune = true;
    const Result a = sing(on, 12, 0.6, pitch), b = sing(off, 12, 0.6, pitch);
    std::printf("  sharp singer: offset %.2f, bend error %.3f\n", a.offset, a.maxBendError);
    CHECK(a.offset > 0.3f && a.offset < 0.45f);
    CHECK(b.offset == 0.0f);
    CHECK(a.notes.size() == 12);
    // Once learnt (second half of the phrase), every note is the intended one.
    if (a.notes.size() == 12)
        for (int i = 6; i < 12; ++i) CHECK(a.notes[static_cast<std::size_t>(i)] == scale[i]);
    CHECK(a.maxBendError < 0.25f);  // note + bend is still what was sung (5-frame smoothing)
}

static void testInTuneSingerUnaffected() {
    auto pitch = [](int i, double) { return 60.0f + static_cast<float>(i) + (i % 2 ? 0.06f : -0.06f); };
    RuntimeSettings on;
    on.autoTune = true;
    const Result a = sing(on, 8, 0.6, pitch);
    CHECK(std::fabs(a.offset) < 0.08f);
    CHECK(a.notes.size() == 8);
    for (std::size_t i = 0; i < a.notes.size(); ++i) CHECK(a.notes[i] == 60 + static_cast<int>(i));
}

// Scoop from below into C4: only the target note may open.
static void testScoop() {
    for (float depth : {1.0f, 2.0f, 3.0f}) {
        for (double arrive : {0.06, 0.09}) {
            const Result a = sing(RuntimeSettings{}, 1, 0.6, [&](int, double u) {
                return 60.0f - depth * static_cast<float>(std::max(0.0, 1.0 - u / arrive));
            });
            std::printf("  scoop %.0f st over %.0f ms:", depth, arrive * 1000);
            for (int n : a.notes) std::printf(" %d", n);
            std::printf("\n");
            CHECK(a.notes.size() == 1 && a.notes[0] == 60);
        }
    }
}

// Singers ease into vibrato: full depth after 400 ms.
static double grow(double u) { return std::min(1.0, u / 0.4); }

// A held note with vibrato around a centre 40 cents above F# is one note.
static void testVibrato() {
    for (double rate : {5.0, 5.5, 6.0, 7.0}) {
        for (double depth : {0.8, 1.0}) {
            for (double phase : {0.0, 0.25, 0.5, 0.75}) {
                const Result a = sing(RuntimeSettings{}, 1, 3.0, [&](int, double u) {
                    return 66.4f + static_cast<float>(grow(u) * depth * std::sin(2 * 3.14159265 * (rate * u + phase)));
                });
                if (a.notes.size() != 1) {
                    std::printf("  vibrato %.1f Hz +-%.1f phase %.2f:", rate, depth, phase);
                    for (int n : a.notes) std::printf(" %d", n);
                    std::printf("\n");
                }
                CHECK(a.notes.size() == 1);
            }
        }
    }
}

// The note-on carries the sung offset even if the attack frames are unpitched.
static void testBendAtNoteOn() {
    NoteSegmenter seg;
    seg.prepare(kSr, kHop, 80.0f);
    ExprEvent out[NoteSegmenter::kMaxEventsPerFrame];
    float bend = -9.0f;
    for (int f = 0; f < 200; ++f) {
        FeatureFrame fr{};
        fr.time = f * kHop;
        fr.levelDb = f >= 20 ? -15.0f : -90.0f;
        fr.voiced = f >= 28;  // pitch appears 21 ms after the level
        fr.f0 = fr.voiced ? 440.0f * std::exp2((60.4f - 69.0f) / 12.0f) : 0.0f;
        const int n = seg.push(fr, out);
        for (int k = 0; k < n; ++k)
            if (out[k].type == ExprEvent::Type::NoteOn) bend = out[k].bend;
    }
    std::printf("  bend at note-on: %.2f\n", bend);
    CHECK(std::fabs(bend - 0.4f) < 0.05f);
}

// Steps still open notes, plain or with vibrato on both sides.
static void testStepsThroughVibrato() {
    for (double depth : {0.0, 0.5, 0.8}) {
        for (float step : {-2.0f, -1.0f, 1.0f, 2.0f}) {
            const Result a = sing(RuntimeSettings{}, 1, 2.4, [&](int, double u) {
                return 66.0f + (u < 1.2 ? 0.0f : step) + static_cast<float>(grow(u) * depth * std::sin(2 * 3.14159265 * 5.5 * u));
            });
            std::printf("  step %+.0f, vibrato +-%.1f:", step, depth);
            for (int n : a.notes) std::printf(" %d", n);
            std::printf("\n");
            CHECK(a.notes.size() == 2 && a.notes.back() == 66 + static_cast<int>(step));
        }
    }
}

// The 150 ms scoop is one note too.
static void testSlowScoop() {
    for (float depth : {1.0f, 2.0f, 3.0f}) {
        const Result a = sing(RuntimeSettings{}, 1, 1.0, [&](int, double u) {
            return 62.0f - depth * static_cast<float>(std::max(0.0, 1.0 - u / 0.15));
        });
        std::printf("  scoop %.0f st over 150 ms:", depth);
        for (int n : a.notes) std::printf(" %d", n);
        std::printf("\n");
        CHECK(a.notes.size() == 1 && a.notes[0] == 62);
    }
}

// Vibrato at full depth from the first instant: the attack lands on the upswing.
static void testImmediateVibrato() {
    int split = 0, total = 0;
    for (double rate : {4.5, 5.5, 7.0}) {
        for (double depth : {0.3, 0.5, 0.8}) {
            for (double centre : {62.0, 62.3, 62.45, 45.0, 74.0}) {
                for (double phase : {0.0, 0.5}) {
                    const Result a = sing(RuntimeSettings{}, 1, 2.5, [&](int, double u) {
                        return static_cast<float>(centre + depth * std::sin(2 * 3.14159265 * (rate * u + phase)));
                    });
                    ++total;
                    if (a.notes.size() == 1) continue;
                    ++split;
                    std::printf("  %.1f Hz +-%.1f @%.2f phase %.1f:", rate, depth, centre, phase);
                    for (int n : a.notes) std::printf(" %d", n);
                    std::printf("\n");
                }
            }
        }
    }
    std::printf("  immediate vibrato: %d of %d not one note\n", split, total);
    // Known limit: 4.5 Hz around 62.30 names the attack 63 and moves to 62 before
    // the first trough of the wave is inside the lookahead.
    CHECK(split <= 3);
}

// A real step shortly after the attack is not mistaken for part of a wave.
static void testEarlySteps() {
    for (double when : {0.12, 0.18, 0.25}) {
        for (float step : {-2.0f, -1.0f, 1.0f, 2.0f}) {
            const Result a = sing(RuntimeSettings{}, 1, 1.0, [&](int, double u) {
                return 66.0f + (u < when ? 0.0f : step);
            });
            std::printf("  step %+.0f at %.0f ms:", step, when * 1000);
            for (int n : a.notes) std::printf(" %d", n);
            std::printf("\n");
            CHECK(a.notes.size() == 2 && a.notes.back() == 66 + static_cast<int>(step));
        }
    }
}

// Velocity (MIDI 1..127) of a tone whose amplitude ramps linearly over `attack`
// seconds up to `finalDb`; also checks that pressure follows the real level.
static int swellVelocity(float finalDb, double attack) {
    NoteSegmenter seg;
    seg.prepare(kSr, kHop, 80.0f);
    const RuntimeSettings rt;
    ExprEvent out[NoteSegmenter::kMaxEventsPerFrame];
    int velocity = -1, notes = 0;
    float pressure = 0;
    for (int f = 0; f < 400; ++f) {
        const double u = (f - 20) * kHop / kSr;
        FeatureFrame fr{};
        fr.time = f * kHop;
        fr.voiced = u > 0;
        fr.levelDb = u > 0 ? finalDb + 20.0f * std::log10(static_cast<float>(std::min(1.0, u / attack))) : -90.0f;
        fr.f0 = fr.voiced ? 261.63f : 0.0f;
        const int n = seg.push(fr, out);
        for (int k = 0; k < n; ++k) {
            if (out[k].type == ExprEvent::Type::NoteOn) {
                ++notes;
                velocity = static_cast<int>(std::lround(1.0f + out[k].velocity * 126.0f));
            } else if (out[k].type == ExprEvent::Type::Pressure) {
                pressure = out[k].pressure;
            }
        }
    }
    CHECK(notes == 1);
    CHECK(std::fabs(pressure - (finalDb - rt.dynMinDb) / (rt.dynMaxDb - rt.dynMinDb)) < 0.02f);
    return velocity;
}

static void testSoftAttackVelocity() {
    const float levels[] = {-35.7f, -23.7f, -11.4f};
    int fast[3] = {};
    for (double ms : {10.0, 30.0, 50.0, 100.0, 150.0, 200.0, 300.0}) {
        int v[3];
        for (int i = 0; i < 3; ++i) v[i] = swellVelocity(levels[i], ms / 1000);
        std::printf("  attack %3.0f ms: velocity %d / %d / %d\n", ms, v[0], v[1], v[2]);
        CHECK(v[0] > 4 && v[1] > v[0] + 10 && v[2] > v[1] + 10);
        for (int i = 0; i < 3; ++i) {
            if (ms == 10.0) {
                fast[i] = v[i];
                const RuntimeSettings rt;
                const float full = (levels[i] - rt.velMinDb) / (rt.velMaxDb - rt.velMinDb);
                CHECK(std::abs(v[i] - static_cast<int>(std::lround(1.0f + full * 126.0f))) <= 1);
            }
            CHECK(v[i] <= fast[i] + 2);
            if (ms >= 150.0) CHECK(v[i] < fast[i]);
        }
    }
}

// Velocities of all note-ons for a level curve db(seconds) on one held pitch.
static std::vector<int> attacks(float lookaheadMs, double seconds, const std::function<float(double)>& db) {
    NoteSegmenter seg;
    seg.prepare(kSr, kHop, lookaheadMs);
    ExprEvent out[NoteSegmenter::kMaxEventsPerFrame];
    std::vector<int> velocities;
    const auto total = static_cast<int>((seconds + 0.5) * kSr / kHop);
    for (int f = 0; f < total; ++f) {
        const double u = f * kHop / kSr - 0.05;
        FeatureFrame fr{};
        fr.time = f * kHop;
        fr.voiced = u > 0 && u < seconds;
        fr.levelDb = fr.voiced ? db(u) : -90.0f;
        fr.f0 = fr.voiced ? 261.63f : 0.0f;
        const int n = seg.push(fr, out);
        for (int k = 0; k < n; ++k)
            if (out[k].type == ExprEvent::Type::NoteOn)
                velocities.push_back(static_cast<int>(std::lround(1.0f + out[k].velocity * 126.0f)));
    }
    return velocities;
}

// A short lookahead allows notes as short as 35 ms: one swell is still one attack,
// while a tongued re-attack that early is still a new one.
static void testShortLookaheadAttacks() {
    for (float look : {40.0f, 50.0f, 60.0f, 80.0f}) {
        for (double attack : {0.04, 0.08, 0.15, 0.3}) {
            const auto v = attacks(look, 0.8, [&](double u) {
                return -12.0f + 20.0f * std::log10(static_cast<float>(std::min(1.0, u / attack)));
            });
            CHECK(v.size() == 1);
        }
        const auto tongued = attacks(look, 0.8, [](double u) { return u > 0.3 && u < 0.33 ? -35.0f : -12.0f; });
        CHECK(tongued.size() == 2);
    }
}

// A long lookahead must not give a soft note the loudness of what follows it.
static void testVelocityNotFromNextNote() {
    for (double length : {0.1, 0.15}) {
        const auto v = attacks(200.0f, length + 0.4, [&](double u) { return u < length ? -35.0f : -11.0f; });
        const auto alone = attacks(200.0f, length, [](double) { return -35.0f; });
        CHECK(!v.empty() && !alone.empty() && v.front() == alone.front());
    }
}

// The same two cases on real audio through the whole engine.
struct AudioSink : MidiSink {
    std::vector<int> vel;
    void add(const std::uint8_t* b, int, int) override {
        if ((b[0] & 0xF0) == 0x90 && b[2]) vel.push_back(b[2]);
    }
};

static void voice(std::vector<float>& x, double seconds, double midi, const std::function<double(double)>& amp) {
    double phase = 0;
    for (int i = 0; i < static_cast<int>(seconds * kSr); ++i) {
        const double t = i / kSr;
        phase += 2 * 3.14159265358979 * 440.0 * std::exp2((midi - 69.0) / 12.0) / kSr;
        const double env = std::max(0.0, std::min({1.0, t / 0.01, (seconds - t) / 0.01}));
        double s = 0;
        for (int h = 1; h <= 4; ++h) s += std::sin(h * phase) / h;
        x.push_back(static_cast<float>(amp(t) * env * s * 0.6));
    }
}

static std::vector<int> play(std::vector<float> x, float lookaheadMs) {
    x.insert(x.end(), static_cast<std::size_t>(0.5 * kSr), 0.0f);
    Settings st;
    st.lookaheadMs = lookaheadMs;
    Voice2Midi v;
    v.prepare(kSr, st);
    AudioSink sink;
    for (std::size_t p = 0; p < x.size(); p += 512)
        v.process(x.data() + p, static_cast<int>(std::min<std::size_t>(512, x.size() - p)), sink);
    return sink.vel;
}

static void testAudioAttacks() {
    for (float look : {40.0f, 50.0f, 60.0f, 70.0f, 80.0f}) {
        int doubled = 0;
        for (double attack : {0.04, 0.08, 0.15, 0.3}) {
            for (double a : {0.03, 0.12, 0.5}) {
                std::vector<float> x(4800, 0.0f);
                voice(x, 0.8, 60, [&](double t) { return a * std::min(1.0, t / attack); });
                doubled += play(x, look).size() > 1;
            }
        }
        std::printf("  lookahead %.0f ms: %d of 12 swells attacked twice\n", look, doubled);
        CHECK(doubled == 0);
    }
    for (double length : {0.1, 0.15, 0.4}) {
        for (double gap : {0.0, 0.03, 0.06}) {
            std::vector<float> x(4800, 0.0f);
            voice(x, length, 60, [](double) { return 0.03; });
            x.insert(x.end(), static_cast<std::size_t>(gap * kSr), 0.0f);
            const auto alone = play(x, 200.0f);
            voice(x, 0.5, 64, [](double) { return 0.5; });
            const auto followed = play(x, 200.0f);
            CHECK(!alone.empty() && !followed.empty() && followed.front() <= alone.front() + 5);
        }
    }
}

int main() {
    testAudioAttacks();
    testShortLookaheadAttacks();
    testVelocityNotFromNextNote();
    testSoftAttackVelocity();
    testImmediateVibrato();
    testEarlySteps();
    testVibrato();
    testStepsThroughVibrato();
    testSlowScoop();
    testBendAtNoteOn();
    testSharpSinger();
    testInTuneSingerUnaffected();
    testScoop();
    std::printf("%s (%d failures)\n", gFailures ? "FAILED" : "OK", gFailures);
    return gFailures ? 1 : 0;
}
