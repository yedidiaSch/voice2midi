#include "midi/note_segmenter.hpp"

#include <algorithm>
#include <cmath>
#include <limits>

namespace tone {
namespace {
constexpr float kNaN = std::numeric_limits<float>::quiet_NaN();
// Strictness (RuntimeSettings, 0..1) sets two things for Retrigger legato steps:
//  - hysteresis: semitones beyond the 0.5 boundary before a step counts;
//  - centre window: legato decisions use the median pitch over a window that also
//    reaches this far back into the note. Vibrato is a 4-7 Hz oscillation around
//    the note; a window close to one cycle has its median at the centre, so vibrato
//    stops crossing semitone boundaries. A real step still flips the median within
//    about (past - forward) / 2 of the step.
// Default 0.5 = 0.35 st and 60 ms, the best note F-measure on real singing
// (tools/v2m_eval.py, vocadito). 1.0 = 0.15 st and no look-back, the old behaviour,
// which split 38% of sung notes.
constexpr float kHystLoose = 0.55f, kHystStrict = 0.15f;
constexpr float kCenterPastMaxMs = 120.0f;
constexpr float kInNoteGateDrop = 6.0f;     // dB of gate hysteresis inside a note
constexpr float kMinDwellMs = 80.0f;        // shorter stays on a semitone mid-glide are passing tones
constexpr float kMaxSettledTravel = 0.5f;   // semitones of drift allowed inside the decision window
constexpr float kMaxUnconfirmedJump = 4.0f; // larger in-note pitch jumps must persist...
constexpr float kJumpConfirmMs = 40.0f;     // ...this long, or they are detector glitches
// Tuning reference. A window of about one vibrato cycle is "stable" if its two
// halves agree (no glide); its median is then the centre of what is being sung.
constexpr float kTuneWindowMs = 180.0f;
constexpr float kTuneMaxTrend = 0.25f;      // semitones between the halves
constexpr float kTuneMemoryMs = 4000.0f;    // of stable singing
constexpr float kTuneMinEvidenceMs = 400.0f;
constexpr float kTuneSlewPerSec = 0.25f;    // semitones per second
// Scoop: a rise this large across the lookahead means the attack has not landed;
// while it is still climbing, the note-on waits up to kScoopMaxWaitMs.
constexpr float kScoopRise = 0.25f;
constexpr float kScoopClimb = 0.07f;        // semitones per 15 ms
constexpr float kScoopMaxWaitMs = 50.0f;
// Vibrato: the pitch turns back and forth every half cycle of a 4-8 Hz wave.
constexpr float kVibWindowMs = 500.0f;      // history searched for turning points
constexpr float kVibMinHalfMs = 55.0f, kVibMaxHalfMs = 135.0f;
constexpr float kVibMinSwing = 0.35f, kVibMaxSwing = 3.0f;  // peak to trough, semitones
constexpr float kVibMaxDrift = 0.6f;        // between successive peaks (or troughs)
constexpr float kVibMargin = 0.4f;          // pitch beyond the swing by this is a step
constexpr float kVibHoldMs = 100.0f;        // bridges one irregular cycle
constexpr float kVibMaxStrictness = 0.75f;  // stricter settings split vibrato on purpose
constexpr float kVibAttackMs = 300.0f;      // an attack name can still be re-read as part of a wave
constexpr float kVibNameSlack = 0.3f;       // the name lies this close to the wave's range...
constexpr float kVibMaxRename = 1.3f;       // ...and this close to its middle
// Velocity of soft attacks (see velocityLevel).
constexpr float kStillRisingDb = 1.0f;
constexpr float kVelWindowMs = 80.0f;       // further ahead may already be the next note
// A level that has not dipped since the note began is still the same attack.
// Only short lookaheads need this: from 70 ms no swell was attacked twice.
constexpr float kShortLookaheadMs = 70.0f, kAttackMs = 100.0f, kAttackDipDb = 1.5f;
constexpr float kMinVelocity = 0.03f, kQuietVelocitySpan = 0.05f;  // about 5..11 of 127
}  // namespace

void NoteSegmenter::prepare(double sampleRate, int hop, float lookaheadMs) {
    sr_ = sampleRate;
    hop_ = hop;
    K_ = std::max(8, frames(lookaheadMs));
    const int past = frames(std::max({kTuneWindowMs, kCenterPastMaxMs, kVibWindowMs})) + 4;
    ring_.assign(static_cast<std::size_t>(K_ + past + 8), Stored{FeatureFrame{}, kNaN});
    scratch_.assign(ring_.size(), 0.0f);
    reset();
}

void NoteSegmenter::reset() {
    newest_ = -1;
    inNote_ = false;
    note_ = 0;
    noteStart_ = 0;
    lastBend_ = 0;
    pressEma_ = timbreEma_ = 0;
    tuneRe_ = tuneIm_ = tuneWeight_ = offset_ = 0;
    tuneFrames_ = 0;
    waitStart_ = -1;
    vibUntil_ = -1;
}

// Is the pitch around frame t a vibrato? Finds the turning points of the recent
// pitch (past frames plus the lookahead) and asks that the last three or four be
// spaced like a 4-8 Hz wave with steady peaks and troughs. centre is the middle
// of that wave: the note being sung.
bool NoteSegmenter::vibratoCentre(std::int64_t t, float& centre) {
    struct Turn { std::int64_t i; float v; };
    Turn turns[4];  // the latest ones, oldest first
    int count = 0;
    const int maxGap = frames(rt_.gapMs);
    int gap = 0, dir = 0;
    Turn hi{0, kNaN}, lo{0, kNaN};
    auto add = [&](Turn x) {
        if (count == 4) { std::copy(turns + 1, turns + 4, turns); --count; }
        turns[count++] = x;
    };
    for (std::int64_t i = std::max<std::int64_t>(0, newest_ - frames(kVibWindowMs)); i <= newest_; ++i) {
        const float m = smoothMidi(i);
        if (std::isnan(m)) {
            if (++gap > maxGap) { count = 0; dir = 0; hi.v = lo.v = kNaN; }
            continue;
        }
        gap = 0;
        if (std::isnan(hi.v)) { hi = lo = {i, m}; continue; }
        if (m > hi.v) hi = {i, m};
        if (m < lo.v) lo = {i, m};
        if (dir >= 0 && hi.v - m >= kVibMinSwing) {  // turned down: hi was a peak
            if (dir > 0) add(hi);
            dir = -1;
            lo = {i, m};
        } else if (dir <= 0 && m - lo.v >= kVibMinSwing) {  // turned up: lo was a trough
            if (dir < 0) add(lo);
            dir = 1;
            hi = {i, m};
        }
    }

    const int minHalf = frames(kVibMinHalfMs), maxHalf = frames(kVibMaxHalfMs);
    int first = count - 1;  // oldest turn that still belongs to the wave
    while (first > 0) {
        const Turn &a = turns[first - 1], &b = turns[first];
        const auto half = b.i - a.i;
        const float swing = std::fabs(b.v - a.v);
        if (half < minHalf || half > maxHalf || swing > kVibMaxSwing) break;
        if (first + 1 < count && std::fabs(turns[first + 1].v - a.v) > kVibMaxDrift) break;
        --first;
    }
    const bool recent = count > 0 && newest_ - turns[count - 1].i <= maxHalf;
    // One peak and one trough: too little to call a vibrato mid-note, but enough
    // to tell that an attack was named on one side of a wave (see push).
    earlyLo_ = earlyHi_ = kNaN;
    if (recent && count - first >= 2) {
        earlyLo_ = std::min(turns[count - 2].v, turns[count - 1].v);
        earlyHi_ = std::max(turns[count - 2].v, turns[count - 1].v);
    }
    if (recent && count - first >= 3) {
        float sum = 0, low = turns[first].v, high = low;
        for (int k = first + 1; k < count; ++k) {
            sum += 0.5f * (turns[k - 1].v + turns[k].v);
            low = std::min(low, turns[k].v);
            high = std::max(high, turns[k].v);
        }
        vibCentre_ = sum / static_cast<float>(count - 1 - first);
        vibLo_ = low;
        vibHi_ = high;
        vibUntil_ = t + frames(kVibHoldMs);
    }
    if (t > vibUntil_) return false;
    // A step leaves the range the wave has been covering.
    for (std::int64_t i = t; i <= newest_; ++i) {
        const float m = smoothMidi(i);
        if (!std::isnan(m) && (m < vibLo_ - kVibMargin || m > vibHi_ + kVibMargin)) return false;
    }
    centre = vibCentre_;
    return true;
}

void NoteSegmenter::updateTuning() {
    constexpr float kTwoPi = 6.28318530718f;
    const int w = frames(kTuneWindowMs);
    const std::int64_t a = newest_ - w + 1;
    if (a >= 0 && active(newest_, rt_.gateDb) && countActive(a, newest_, rt_.gateDb) == w) {
        const float first = medianSmooth(a, a + w / 2 - 1);
        const float second = medianSmooth(a + w / 2, newest_);
        if (std::fabs(second - first) < kTuneMaxTrend) {  // false if either is NaN
            const float centre = medianSmooth(a, newest_);
            const float k = 1.0f / static_cast<float>(frames(kTuneMemoryMs));
            tuneRe_ += k * (std::cos(kTwoPi * centre) - tuneRe_);
            tuneIm_ += k * (std::sin(kTwoPi * centre) - tuneIm_);
            tuneWeight_ += k * (1.0f - tuneWeight_);
            ++tuneFrames_;
        }
    }
    if (tuneFrames_ < frames(kTuneMinEvidenceMs)) return;
    // Agreement between notes, 0 (scattered) .. 1 (all the same distance off grid).
    const float agreement = std::hypot(tuneRe_, tuneIm_) / tuneWeight_;
    float target = std::atan2(tuneIm_, tuneRe_) / kTwoPi;
    // +0.5 and -0.5 are the same measurement: stay on the side already in use.
    if (target - offset_ > 0.5f) target -= 1.0f;
    if (offset_ - target > 0.5f) target += 1.0f;
    target = std::clamp(target, -0.5f, 0.5f) * std::clamp((agreement - 0.4f) / 0.3f, 0.0f, 1.0f);
    const float step = kTuneSlewPerSec * static_cast<float>(hop_ / sr_);
    offset_ += std::clamp(target - offset_, -step, step);
}

// Pitch that names a freshly attacked note: the median 20-60 ms after the onset
// (skipping the first transient). A singer scooping up into the note has not
// arrived by then, so if the pitch is still well higher at the end of the
// lookahead, use that, leaning upwards while it keeps climbing.
float NoteSegmenter::attackPitch(std::int64_t t) {
    const int skip = frames(20.0f), len = frames(40.0f), tail = frames(15.0f);
    const std::int64_t a = std::min<std::int64_t>(t + skip, newest_);
    const std::int64_t b = std::min<std::int64_t>(t + skip + len, newest_);
    float pitch = medianSmooth(a, b);
    if (std::isnan(pitch)) return medianSmooth(t, newest_);
    const std::int64_t c = newest_ - tail;
    if (c <= b - tail || countActive(c, newest_, rt_.gateDb) <= tail) return pitch;
    const float early = medianSmooth(a, a + tail);
    const float late = medianSmooth(c, newest_);
    if (late - early > kScoopRise && late > pitch) {  // false if either is NaN
        const float before = medianSmooth(c - tail, c);
        const float climb = late - before;
        pitch = late + (climb > 0.25f ? 0.25f : 0.0f);
        // Worth waiting for only if another 60 ms of this climb would rename it.
        climbing_ = climb > kScoopClimb &&
                    std::lround(pitch - tuningOffset()) != std::lround(pitch + 4.0f * climb - tuningOffset());
    }
    return pitch;
}

int NoteSegmenter::frames(float ms) const {
    return std::max(1, static_cast<int>(std::lround(ms * 0.001 * sr_ / hop_)));
}

const NoteSegmenter::Stored& NoteSegmenter::at(std::int64_t i) const {
    static const Stored kEmpty{FeatureFrame{}, kNaN};
    if (!valid(i)) return kEmpty;
    return ring_[static_cast<std::size_t>(i % static_cast<std::int64_t>(ring_.size()))];
}

bool NoteSegmenter::active(std::int64_t i, float gate) const {
    const Stored& s = at(i);
    return valid(i) && s.f.voiced && s.f.levelDb > gate;
}

int NoteSegmenter::countActive(std::int64_t a, std::int64_t b, float gate) const {
    int c = 0;
    for (std::int64_t i = a; i <= b; ++i) c += active(i, gate) ? 1 : 0;
    return c;
}

float NoteSegmenter::smoothMidi(std::int64_t i) const {
    float v[5];
    int n = 0;
    for (std::int64_t j = i - 2; j <= i + 2; ++j) {
        const float m = at(j).midi;
        if (!std::isnan(m)) v[n++] = m;
    }
    if (n == 0) return kNaN;
    for (int i = 1; i < n; ++i)  // insertion sort, n <= 5
        for (int j = i; j > 0 && v[j - 1] > v[j]; --j) std::swap(v[j - 1], v[j]);
    return v[n / 2];
}

float NoteSegmenter::medianSmooth(std::int64_t a, std::int64_t b) {
    int n = 0;
    for (std::int64_t i = a; i <= b && n < static_cast<int>(scratch_.size()); ++i) {
        const float m = smoothMidi(i);
        if (!std::isnan(m)) scratch_[static_cast<std::size_t>(n++)] = m;
    }
    if (n == 0) return kNaN;
    std::nth_element(scratch_.begin(), scratch_.begin() + n / 2, scratch_.begin() + n);
    return scratch_[static_cast<std::size_t>(n / 2)];
}

float NoteSegmenter::maxLevel(std::int64_t a, std::int64_t b) const {
    float m = -120.0f;
    for (std::int64_t i = a; i <= b; ++i)
        if (valid(i)) m = std::max(m, at(i).f.levelDb);
    return m;
}

float NoteSegmenter::minLevel(std::int64_t a, std::int64_t b) const {
    float m = 0.0f;
    for (std::int64_t i = a; i <= b; ++i)
        if (valid(i)) m = std::min(m, at(i).f.levelDb);
    return m;
}

bool NoteSegmenter::onsetAt(std::int64_t t) const {
    // Attack = steepest point of a significant level rise.
    auto slope = [this](std::int64_t i) { return at(i + 1).f.levelDb - at(i - 1).f.levelDb; };
    const float s = slope(t);
    if (s <= 0) return false;
    for (std::int64_t i = t - 2; i <= t + 2; ++i)
        if (i != t && slope(i) > s) return false;
    const float riseDb = 14.0f - 11.0f * std::clamp(rt_.onsetSensitivity, 0.0f, 1.0f);  // 14 dB .. 3 dB
    const float rise = maxLevel(t, t + frames(10.0f)) - minLevel(t - frames(30.0f), t);
    return rise > riseDb;
}

float NoteSegmenter::mapRange(float db, float lo, float hi) const {
    if (hi <= lo) return db >= hi ? 1.0f : 0.0f;
    return std::clamp((db - lo) / (hi - lo), 0.0f, 1.0f);
}

// A soft swell is steepest (in dB) at its start and can still pass for an onset
// once the note is minNote old, which a short lookahead makes very early. A new
// attack needs the level to have fallen first.
bool NoteSegmenter::stillAttacking(std::int64_t t) const {
    if (K_ >= frames(kShortLookaheadMs) || t - noteStart_ > frames(kAttackMs)) return false;
    float peak = -120.0f;
    for (std::int64_t i = noteStart_; i <= t; ++i) {
        if (!valid(i)) continue;
        if (peak - at(i).f.levelDb > kAttackDipDb) return false;
        peak = std::max(peak, at(i).f.levelDb);
    }
    return true;
}

// Level that sets the velocity: how loud the note is about to be. A hard attack
// has arrived after 30 ms and is read there. A soft one is still on its way, so
// take the peak of the first kVelWindowMs of lookahead. The slope beyond it is not
// extrapolated: that overshot 100 ms attacks and tracked real singing worse.
float NoteSegmenter::velocityLevel(std::int64_t t) const {
    const float early = maxLevel(t, t + frames(30.0f));
    const float peak = maxLevel(t, std::min<std::int64_t>(newest_, t + frames(kVelWindowMs)));
    return peak - early > kStillRisingDb ? peak : early;
}

void NoteSegmenter::startNote(std::int64_t t, ExprEvent* out, int& n, bool legato, int oldNote, int knownNote) {
    int newNote = knownNote;
    if (newNote < 0) {
        // Attack from silence / re-articulation.
        climbing_ = false;
        const float pitch = attackPitch(t);
        if (std::isnan(pitch)) return;
        // Mid-scoop into a new phrase: give the voice a moment to land. Not for
        // re-attacks inside a phrase, where a late note-on would leave a hole.
        const bool waiting = waitStart_ >= 0 && t - waitStart_ <= frames(kScoopMaxWaitMs);
        if (climbing_ && (waiting || countActive(t - frames(100.0f), t - frames(20.0f), rt_.gateDb) == 0)) {
            if (!waiting) waitStart_ = t;
            if (t - waitStart_ < frames(kScoopMaxWaitMs)) return;
        }
        waitStart_ = -1;
        newNote = static_cast<int>(std::lround(pitch - tuningOffset()));
    }
    if (legato && newNote == oldNote) return;  // settled back on the same note
    const float level = velocityLevel(t);
    float v = std::pow(mapRange(level, rt_.velMinDb, rt_.velMaxDb), std::max(0.1f, rt_.velCurve));
    // Anything above the gate is heard: never let it fall to velocity 1.
    v = std::max(v, kMinVelocity + kQuietVelocitySpan * mapRange(level, rt_.gateDb, rt_.velMinDb));
    // YIN may still be unvoiced on the attack frame: take the first pitch after it.
    float sm = smoothMidi(t);
    for (std::int64_t i = t + 1; std::isnan(sm) && i <= newest_; ++i) sm = smoothMidi(i);
    lastBend_ = std::isnan(sm) ? 0.0f : sm - static_cast<float>(newNote);

    ExprEvent on;
    on.time = at(t).f.time;
    on.type = ExprEvent::Type::NoteOn;
    on.note = newNote + rt_.transpose;
    on.velocity = v;
    on.bend = lastBend_;
    on.pressure = pressEma_;
    on.timbre = timbreEma_;
    out[n++] = on;
    if (legato) {  // overlap: new note on before old note off
        ExprEvent off;
        off.time = on.time;
        off.type = ExprEvent::Type::NoteOff;
        off.note = oldNote + rt_.transpose;
        out[n++] = off;
    }
    // A new attack, or a step the held wave does not explain, ends its trust.
    if (!legato || std::lround(vibCentre_ - tuningOffset()) != newNote) vibUntil_ = -1;
    inNote_ = true;
    note_ = newNote;
    ref_ = static_cast<float>(newNote);
    attacked_ = !legato;
    noteStart_ = t;
}

void NoteSegmenter::continuous(std::int64_t t, ExprEvent* out, int& n) {
    const std::int64_t time = at(t).f.time;
    const float sm = smoothMidi(t);
    if (!std::isnan(sm) && !isPitchGlitch(t, sm)) lastBend_ = sm - static_cast<float>(note_);
    ExprEvent e;
    e.time = time;
    e.type = ExprEvent::Type::Bend;
    e.bend = lastBend_;
    out[n++] = e;
    e.type = ExprEvent::Type::Pressure;
    e.pressure = pressEma_;
    out[n++] = e;
    e.type = ExprEvent::Type::Timbre;
    e.timbre = timbreEma_;
    out[n++] = e;
}

// A large jump away from the sounding pitch (typically an octave error of the
// detector) only counts if the new pitch holds for kJumpConfirmMs; otherwise the
// frame is a glitch and the bend keeps its previous value.
bool NoteSegmenter::isPitchGlitch(std::int64_t t, float sm) const {
    const float current = static_cast<float>(note_) + lastBend_;
    if (std::fabs(sm - current) <= kMaxUnconfirmedJump) return false;
    int near = 0, total = 0;
    for (std::int64_t i = t; i <= std::min<std::int64_t>(t + frames(kJumpConfirmMs), newest_); ++i) {
        const float m = smoothMidi(i);
        if (std::isnan(m)) continue;
        ++total;
        near += std::fabs(m - sm) < 1.0f ? 1 : 0;
    }
    return total == 0 || near * 10 < total * 8;
}

int NoteSegmenter::forceNoteOff(ExprEvent* out) {
    if (!inNote_) return 0;
    ExprEvent off;
    off.time = valid(newest_ - K_) ? at(newest_ - K_).f.time : 0;
    off.type = ExprEvent::Type::NoteOff;
    off.note = note_ + rt_.transpose;
    out[0] = off;
    inNote_ = false;
    return 1;
}

int NoteSegmenter::push(const FeatureFrame& f, ExprEvent* out) {
    ++newest_;
    Stored& s = ring_[static_cast<std::size_t>(newest_ % static_cast<std::int64_t>(ring_.size()))];
    s.f = f;
    s.midi = (f.voiced && f.f0 > 0) ? 69.0f + 12.0f * std::log2(f.f0 / rt_.a4Hz) : kNaN;

    if (rt_.autoTune) updateTuning();

    const std::int64_t t = newest_ - K_;
    if (t < 0) return 0;
    const Stored& cur = at(t);
    int n = 0;

    // Expression envelopes (always tracked, ~15 ms time constant).
    const float alpha = 1.0f - std::exp(-static_cast<float>(hop_) / static_cast<float>(sr_ * 0.015));
    pressEma_ += alpha * (mapRange(cur.f.levelDb, rt_.dynMinDb, rt_.dynMaxDb) - pressEma_);
    if (cur.f.centroidHz > 0) {
        const float tim = std::clamp((std::log2(cur.f.centroidHz) - std::log2(300.0f)) /
                                         (std::log2(6000.0f) - std::log2(300.0f)), 0.0f, 1.0f);
        timbreEma_ += alpha * (tim - timbreEma_);
    }

    const int minNoteF = std::min(frames(rt_.minNoteMs), K_ - 2);
    const int gapF = std::min(frames(rt_.gapMs), K_ - 1);

    // Onset timing comes from the level envelope (10 ms RMS), which reacts
    // faster than YIN voicing; voicing only confirms a pitched note follows.
    const int soonF = frames(8.0f);
    auto pitchedNoteAhead = [&](float gate) {
        return countActive(t, t + soonF, gate) > 0 && countActive(t, t + minNoteF, gate) * 10 >= (minNoteF + 1) * 7;
    };

    if (!inNote_) {
        if (cur.f.levelDb > rt_.gateDb && pitchedNoteAhead(rt_.gateDb)) startNote(t, out, n, false, 0);
        return n;
    }

    const float gateIn = rt_.gateDb - kInNoteGateDrop;
    const std::int64_t age = t - noteStart_;

    // Re-articulation (tonguing, new syllable). Checked before voicing: YIN is
    // briefly unvoiced exactly at a re-attack.
    if (age >= minNoteF && cur.f.levelDb > gateIn && onsetAt(t) && !stillAttacking(t) && pitchedNoteAhead(rt_.gateDb)) {
        ExprEvent off;
        off.time = cur.f.time;
        off.type = ExprEvent::Type::NoteOff;
        off.note = note_ + rt_.transpose;
        out[n++] = off;
        inNote_ = false;
        startNote(t, out, n, false, 0);
        return n;
    }

    if (!active(t, gateIn)) {
        if (countActive(t + 1, t + gapF, gateIn) == 0) {  // real silence ahead -> note off
            ExprEvent off;
            off.time = cur.f.time;
            off.type = ExprEvent::Type::NoteOff;
            off.note = note_ + rt_.transpose;
            out[n++] = off;
            inNote_ = false;
        }
        return n;  // short dropout: hold everything
    }

    if (age >= minNoteF) {
        // Legato pitch change: the next minNote settles on a different semitone.
        const float strict = std::clamp(rt_.strictness, 0.0f, 1.0f);
        const float hysteresis = kHystLoose + (kHystStrict - kHystLoose) * strict;
        const int pastF = static_cast<int>(std::lround((1.0f - strict) * kCenterPastMaxMs * 0.001f * sr_ / hop_));
        const std::int64_t back = std::max<std::int64_t>(noteStart_, t - pastF);
        const float med = rt_.legato == LegatoMode::Retrigger ? medianSmooth(back, t + minNoteF)
                                                               : medianSmooth(t, t + minNoteF);
        if (!std::isnan(med)) {
            // Note decisions are made on the singer's grid; bends stay on real pitch.
            const float off = tuningOffset();
            const bool retrigger = rt_.legato == LegatoMode::Retrigger;
            const int target = static_cast<int>(std::lround(med - off));
            const float bendLimit = static_cast<float>(rt_.mode == OutputMode::Mpe ? rt_.mpeBendRange : rt_.monoBendRange) - 0.5f;
            bool change = false;
            float centre = 0;
            const bool vibrato = retrigger && strict < kVibMaxStrictness && vibratoCentre(t, centre);
            // An attack can land anywhere on a vibrato wave, so the first name may be
            // a semitone off. A second note would be worse: keep the note (bend carries
            // the true pitch) and judge later changes from the centre of the wave.
            if (retrigger && strict < kVibMaxStrictness && attacked_ && age <= frames(kVibAttackMs) &&
                !std::isnan(earlyLo_)) {
                const float name = static_cast<float>(note_) + off;
                const float mid = 0.5f * (earlyLo_ + earlyHi_);
                if (name > earlyLo_ - kVibNameSlack && name < earlyHi_ + kVibNameSlack &&
                    std::fabs(mid - name) <= kVibMaxRename)
                    ref_ = mid - off;
            }
            const float dist = std::fabs(med - (retrigger ? off + ref_ : static_cast<float>(note_)));
            if (vibrato) {
                // Inside a vibrato only the centre of the wave names notes.
                const int settled = static_cast<int>(std::lround(centre - off));
                if (settled != note_ && std::fabs(centre - off - ref_) > 0.5f + hysteresis) {
                    startNote(t, out, n, true, note_, settled);
                    return n;
                }
            } else if (retrigger) {
                if (target != note_ && dist > 0.5f + hysteresis) {
                    int onTarget = 0, total = 0;
                    for (std::int64_t i = t; i <= t + minNoteF; ++i) {
                        const float m = smoothMidi(i);
                        if (std::isnan(m)) continue;
                        ++total;
                        onTarget += std::lround(m - off) == target ? 1 : 0;
                    }
                    change = total > 0 && onTarget * 10 >= total * 6;
                }
                // Still travelling: if the pitch moves by more than half a semitone across
                // the window in the direction of the change, we are mid-glide. Wait until
                // it settles (works even when the lookahead is too short to see the end).
                if (change) {
                    const int dir = target > note_ ? 1 : -1;
                    float first = kNaN, last = kNaN;
                    for (std::int64_t i = t; i <= t + minNoteF; ++i) {
                        const float m = smoothMidi(i);
                        if (std::isnan(m)) continue;
                        if (std::isnan(first)) first = m;
                        last = m;
                    }
                    if (!std::isnan(first) && (last - first) * static_cast<float>(dir) > kMaxSettledTravel) change = false;
                }
                // Passing-tone rejection: in a glide between notes the pitch crosses the
                // intermediate semitones and keeps going. If it continues past the
                // candidate (same direction) after dwelling on it for less than
                // kMinDwellMs, the candidate is a passing tone, not a new note.
                if (change) {
                    const int dir = target > note_ ? 1 : -1;
                    int dwell = 0;
                    for (std::int64_t i = t - 1; valid(i) && i > noteStart_; --i) {  // dwell before t
                        const float m = smoothMidi(i);
                        if (std::isnan(m) || std::lround(m - off) != target) break;
                        ++dwell;
                    }
                    for (std::int64_t i = t; i <= newest_; ++i) {
                        const float m = smoothMidi(i);
                        if (std::isnan(m)) continue;
                        if ((m - off - static_cast<float>(target)) * static_cast<float>(dir) > 0.5f) {
                            change = dwell >= frames(kMinDwellMs);
                            break;
                        }
                        if (std::lround(m - off) == target) ++dwell;
                    }
                }
            } else {
                change = dist > bendLimit;
            }
            if (change) {
                const int old = note_;
                // Legato: the note is the settled target found above (re-measuring
                // later would land mid-glide on a passing semitone).
                startNote(t, out, n, true, old, rt_.legato == LegatoMode::Retrigger ? target : -1);
                return n;
            }
        }
    }

    continuous(t, out, n);
    return n;
}

}  // namespace tone
