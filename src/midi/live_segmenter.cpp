#include "midi/live_segmenter.hpp"

#include <algorithm>
#include <cmath>
#include <limits>

namespace tone {
namespace {
constexpr float kNaN = std::numeric_limits<float>::quiet_NaN();
// Strictness mapping, same values as NoteSegmenter.
constexpr float kHystLoose = 0.55f, kHystStrict = 0.15f;
constexpr float kCenterPastMaxMs = 120.0f;
constexpr float kDecisionMs = 60.0f;      // shortest median window for a legato step
constexpr float kInNoteGateDrop = 6.0f;
constexpr int kStableFrames = 2;      // consecutive agreeing estimates that open a note
constexpr float kStableStep = 0.6f;       // semitones between neighbouring estimates
constexpr float kVelocityMs = 10.0f;
constexpr float kScoopMs = 120.0f;        // early on, pitch movement is bent, not retriggered
constexpr float kScoopMaxSemis = 2.0f;
constexpr float kSettleMs = 40.0f;
constexpr float kSettleSpan = 0.6f;
constexpr float kMaxUnconfirmedJump = 4.0f;
constexpr float kJumpConfirmMs = 40.0f;
constexpr float kRiseGain = 1.0f;          // velocity extrapolation of a rising attack
constexpr float kRiseCapDb = 5.0f;
constexpr float kRiseWindowMs = 30.0f;
constexpr float kReopenMs = 8.0f;
constexpr float kTailMs = 500.0f;          // after a note-off
constexpr float kTailDropDb = 15.0f;       // below the recent peak
constexpr int kTailFrames = 16;
constexpr float kClearConfidence = 0.93f;
constexpr int kUnclearFrames = 5;
constexpr float kAttackRiseDb = 25.0f;
}  // namespace

void LiveSegmenter::prepare(double sampleRate, int hop, float) {
    sr_ = sampleRate;
    hop_ = hop;
    reset();
}

void LiveSegmenter::reset() {
    midi_.fill(kNaN);
    level_.fill(-120.0f);
    newest_ = -1;
    inNote_ = false;
    note_ = ref_ = 0;
    noteStart_ = reopenAt_ = 0;
    lastOffAt_ = -kRing;
    stable_ = inactive_ = jump_ = 0;
    prevRaw_ = kNaN;
    lastBend_ = 0;
    pressEma_ = timbreEma_ = 0;
}

int LiveSegmenter::frames(float ms) const {
    return std::clamp(static_cast<int>(std::lround(ms * 0.001 * sr_ / hop_)), 1, kRing - 1);
}

float LiveSegmenter::smoothPitch() const {
    if (std::isnan(pitchAt(newest_))) return kNaN;
    float v[3];
    int n = 0;
    for (std::int64_t i = std::max<std::int64_t>(0, newest_ - 2); i <= newest_; ++i)
        if (!std::isnan(pitchAt(i))) v[n++] = pitchAt(i);
    if (n == 3) return std::max(std::min(v[0], v[1]), std::min(std::max(v[0], v[1]), v[2]));
    return n == 2 ? 0.5f * (v[0] + v[1]) : v[0];
}

float LiveSegmenter::medianPitch(std::int64_t from) {
    int n = 0;
    for (std::int64_t i = std::max<std::int64_t>({0, from, newest_ - kRing + 1}); i <= newest_; ++i)
        if (!std::isnan(pitchAt(i))) scratch_[static_cast<std::size_t>(n++)] = pitchAt(i);
    if (n == 0) return kNaN;
    std::nth_element(scratch_.begin(), scratch_.begin() + n / 2, scratch_.begin() + n);
    return scratch_[static_cast<std::size_t>(n / 2)];
}

bool LiveSegmenter::settled(int len) const {
    float lo = 1000.0f, hi = -1000.0f;
    int n = 0;
    for (std::int64_t i = std::max<std::int64_t>(0, newest_ - len + 1); i <= newest_; ++i) {
        const float m = pitchAt(i);
        if (std::isnan(m)) continue;
        lo = std::min(lo, m);
        hi = std::max(hi, m);
        ++n;
    }
    return n * 10 >= len * 8 && hi - lo < kSettleSpan;
}

float LiveSegmenter::maxLevel(int len) const {
    float m = -120.0f;
    for (std::int64_t i = std::max<std::int64_t>(0, newest_ - len + 1); i <= newest_; ++i) m = std::max(m, levelAt(i));
    return m;
}

float LiveSegmenter::minLevel(int len) const {
    float m = 0.0f;
    for (std::int64_t i = std::max<std::int64_t>(0, newest_ - len + 1); i <= newest_; ++i) m = std::min(m, levelAt(i));
    return m;
}

// The note-on goes out before a soft attack has reached its peak, so a level
// that is still rising is extrapolated. A finished (hard) attack has no rise.
float LiveSegmenter::attackLevel() const {
    const int w = frames(kVelocityMs);
    const float now = maxLevel(w);
    float before = -120.0f;
    for (std::int64_t i = std::max<std::int64_t>(0, newest_ - 2 * w + 1); i <= newest_ - w; ++i)
        before = std::max(before, levelAt(i));
    return now + kRiseGain * std::clamp(now - before, 0.0f, kRiseCapDb);
}

float LiveSegmenter::mapRange(float db, float lo, float hi) const {
    if (hi <= lo) return db >= hi ? 1.0f : 0.0f;
    return std::clamp((db - lo) / (hi - lo), 0.0f, 1.0f);
}

void LiveSegmenter::noteOn(int note, float velDb, float pitch, ExprEvent* out, int& n) {
    lastBend_ = pitch - static_cast<float>(note);
    ExprEvent on;
    on.time = last_.time;
    on.type = ExprEvent::Type::NoteOn;
    on.note = note + rt_.transpose;
    on.velocity = std::pow(mapRange(velDb, rt_.velMinDb, rt_.velMaxDb), std::max(0.1f, rt_.velCurve));
    on.bend = lastBend_;
    on.pressure = pressEma_;
    on.timbre = timbreEma_;
    out[n++] = on;
    inNote_ = true;
    note_ = ref_ = note;
    noteStart_ = newest_;
    inactive_ = jump_ = 0;
}

void LiveSegmenter::noteOff(int note, ExprEvent* out, int& n) {
    ExprEvent off;
    off.time = last_.time;
    off.type = ExprEvent::Type::NoteOff;
    off.note = note + rt_.transpose;
    out[n++] = off;
    lastOffAt_ = newest_;
}

// How many agreeing pitch estimates open a note. Clean attacks need two; what
// looks like a blip has to last longer, which drops most of them.
int LiveSegmenter::framesToOpen(const FeatureFrame& f) const {
    // The tail of the previous note: much quieter than the recent singing and
    // close behind a note-off.
    // A level that just jumped up from near silence is a clean attack, not a
    // tail; its first estimates may be unclear because the window is half empty.
    const bool attack = f.levelDb - minLevel(frames(kRiseWindowMs)) > kAttackRiseDb;
    if (attack) return kStableFrames;
    if (newest_ - lastOffAt_ < frames(kTailMs) && f.levelDb < maxLevel(kRing - 1) - kTailDropDb) return kTailFrames;
    // Breath, consonants and noise: the pitch estimate is not clearly periodic.
    return f.confidence < kClearConfidence ? kUnclearFrames : kStableFrames;
}

int LiveSegmenter::forceNoteOff(ExprEvent* out) {
    if (!inNote_) return 0;
    int n = 0;
    noteOff(note_, out, n);
    inNote_ = false;
    stable_ = 0;
    return n;
}

int LiveSegmenter::push(const FeatureFrame& f, ExprEvent* out) {
    ++newest_;
    last_ = f;
    const float raw = (f.voiced && f.f0 > 0) ? 69.0f + 12.0f * std::log2(f.f0 / rt_.a4Hz) : kNaN;
    midi_[static_cast<std::size_t>(newest_ % kRing)] = raw;
    level_[static_cast<std::size_t>(newest_ % kRing)] = f.levelDb;

    if (std::isnan(raw)) stable_ = 0;
    else stable_ = (!std::isnan(prevRaw_) && std::fabs(raw - prevRaw_) < kStableStep) ? stable_ + 1 : 1;
    prevRaw_ = raw;

    // Expression envelopes (~15 ms time constant).
    const float alpha = 1.0f - std::exp(-static_cast<float>(hop_) / static_cast<float>(sr_ * 0.015));
    const float press = mapRange(f.levelDb, rt_.dynMinDb, rt_.dynMaxDb);
    const float tim = f.centroidHz > 0 ? std::clamp((std::log2(f.centroidHz) - std::log2(300.0f)) /
                                                        (std::log2(6000.0f) - std::log2(300.0f)), 0.0f, 1.0f)
                                       : timbreEma_;
    pressEma_ += alpha * (press - pressEma_);
    timbreEma_ += alpha * (tim - timbreEma_);

    int n = 0;
    const float sm = smoothPitch();

    if (!inNote_) {
        if (f.levelDb > rt_.gateDb && stable_ >= framesToOpen(f) && newest_ >= reopenAt_) {
            // Start the envelopes at the attack's level instead of ramping from zero.
            pressEma_ = press;
            timbreEma_ = tim;
            noteOn(static_cast<int>(std::lround(sm)), attackLevel(), sm, out, n);
        }
        return n;
    }

    const std::int64_t age = newest_ - noteStart_;
    const int minNoteF = frames(rt_.minNoteMs);

    // Re-articulation: a steep level rise inside a note. Release now and reopen
    // through the normal attack path, so velocity is measured on the new attack.
    const float riseDb = 14.0f - 11.0f * std::clamp(rt_.onsetSensitivity, 0.0f, 1.0f);
    if (age >= minNoteF && f.levelDb > rt_.gateDb && f.levelDb - minLevel(frames(kRiseWindowMs)) > riseDb) {
        noteOff(note_, out, n);
        inNote_ = false;
        stable_ = 0;
        reopenAt_ = newest_ + frames(kReopenMs);
        return n;
    }

    // Release: wait out short dropouts (consonants, breaks in the voice).
    if (std::isnan(raw) || f.levelDb <= rt_.gateDb - kInNoteGateDrop) {
        if (++inactive_ >= frames(std::max(40.0f, rt_.gapMs))) {
            noteOff(note_, out, n);
            inNote_ = false;
            stable_ = 0;
        }
        return n;
    }
    inactive_ = 0;

    // Large jumps (octave errors of the detector) must persist before they count.
    const float current = static_cast<float>(note_) + lastBend_;
    if (std::fabs(sm - current) > kMaxUnconfirmedJump) ++jump_;
    else jump_ = 0;
    const bool glitch = jump_ > 0 && jump_ < frames(kJumpConfirmMs);

    const bool retrigger = rt_.legato == LegatoMode::Retrigger;
    const float bendRange = static_cast<float>(rt_.mode == OutputMode::Mpe ? rt_.mpeBendRange : rt_.monoBendRange);
    int target = note_;
    bool change = false;
    if (!glitch && settled(frames(kSettleMs))) {
        if (!retrigger) {
            target = static_cast<int>(std::lround(sm));
            change = std::fabs(sm - static_cast<float>(note_)) > bendRange - 0.5f;
        } else if (age < frames(kScoopMs)) {
            // Scoop into the note: bend follows it, unless bend cannot reach.
            const int near = static_cast<int>(std::lround(sm));
            if (std::fabs(sm - static_cast<float>(note_)) <= std::min(kScoopMaxSemis, bendRange)) ref_ = near;
            else {
                target = near;
                change = near != note_;
            }
        } else {
            const float strict = std::clamp(rt_.strictness, 0.0f, 1.0f);
            const float hysteresis = kHystLoose + (kHystStrict - kHystLoose) * strict;
            const int win = frames(kDecisionMs + (1.0f - strict) * kCenterPastMaxMs);
            const float med = medianPitch(std::max(noteStart_, newest_ - win + 1));
            const int t = static_cast<int>(std::lround(med));
            if (t != ref_ && std::fabs(med - static_cast<float>(ref_)) > 0.5f + hysteresis &&
                std::fabs(sm - static_cast<float>(t)) < kStableStep) {
                if (t == note_) ref_ = t;  // back on the sounding note: nothing to retrigger
                else {
                    target = t;
                    change = true;
                }
            }
        }
    }
    if (change && target != note_) {
        const int old = note_;
        noteOn(target, maxLevel(frames(30.0f)), sm, out, n);
        noteOff(old, out, n);  // overlap: new note on before old note off
        return n;
    }

    if (!glitch) lastBend_ = sm - static_cast<float>(note_);
    ExprEvent e;
    e.time = f.time;
    e.type = ExprEvent::Type::Bend;
    e.bend = lastBend_;
    out[n++] = e;
    e.type = ExprEvent::Type::Pressure;
    e.pressure = pressEma_;
    out[n++] = e;
    e.type = ExprEvent::Type::Timbre;
    e.timbre = timbreEma_;
    out[n++] = e;
    return n;
}

}  // namespace tone
