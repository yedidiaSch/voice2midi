#pragma once
// Lookahead note segmentation: turns feature frames into note on/off events and
// continuous expression curves. Decides frame t once frame t+K is available.
#include <cstdint>
#include <vector>

#include "dsp/feature_analyzer.hpp"
#include "engine/settings.hpp"
#include "midi/expr_event.hpp"

namespace tone {

class NoteSegmenter {
public:
    static constexpr int kMaxEventsPerFrame = 8;

    void prepare(double sampleRate, int hop, float lookaheadMs);  // allocates
    void reset();
    void setRuntime(const RuntimeSettings& rt) { rt_ = rt; }

    int lookaheadFrames() const { return K_; }

    // Push the newest frame. Writes events for frame (newest - K) into `out`.
    int push(const FeatureFrame& f, ExprEvent* out);

    // Force the current note (if any) to end now; the segmenter restarts it on
    // the next active frame. Returns number of events written.
    int forceNoteOff(ExprEvent* out);

    bool inNote() const { return inNote_; }
    // Features of the frame decided by the last push() (nullptr before the
    // lookahead has filled).
    const FeatureFrame* decidedFrame() const { return valid(newest_ - K_) ? &at(newest_ - K_).f : nullptr; }
    int soundingNote() const { return inNote_ ? note_ + rt_.transpose : -1; }
    // Semitones the singer is judged to sit above the a4Hz grid (0 if autoTune is off).
    float tuningOffset() const { return rt_.autoTune ? offset_ : 0.0f; }

private:
    struct Stored {
        FeatureFrame f;
        float midi;  // NaN if unvoiced
    };

    const Stored& at(std::int64_t i) const;
    bool valid(std::int64_t i) const { return i >= 0 && i <= newest_ && i > newest_ - static_cast<std::int64_t>(ring_.size()); }
    bool active(std::int64_t i, float gate) const;
    int countActive(std::int64_t a, std::int64_t b, float gate) const;
    float smoothMidi(std::int64_t i) const;
    float medianSmooth(std::int64_t a, std::int64_t b);
    bool onsetAt(std::int64_t t) const;
    float maxLevel(std::int64_t a, std::int64_t b) const;
    float velocityLevel(std::int64_t t) const;
    bool stillAttacking(std::int64_t t) const;
    float minLevel(std::int64_t a, std::int64_t b) const;
    int frames(float ms) const;

    float mapRange(float db, float lo, float hi) const;
    void startNote(std::int64_t t, ExprEvent* out, int& n, bool legatoFrom, int oldNote, int knownNote = -1);
    void continuous(std::int64_t t, ExprEvent* out, int& n);
    bool isPitchGlitch(std::int64_t t, float sm) const;
    void updateTuning();
    float attackPitch(std::int64_t t);
    bool vibratoCentre(std::int64_t t, float& centre);

    double sr_ = 48000;
    int hop_ = 128, K_ = 30;
    RuntimeSettings rt_;
    std::vector<Stored> ring_;
    std::vector<float> scratch_;
    std::int64_t newest_ = -1;

    bool inNote_ = false;
    int note_ = 0;  // concert MIDI note
    std::int64_t noteStart_ = 0;
    float lastBend_ = 0;
    float pressEma_ = 0, timbreEma_ = 0;

    // Tuning estimate: forgetting average of exp(2*pi*i * pitch) over stable frames.
    float tuneRe_ = 0, tuneIm_ = 0, tuneWeight_ = 0;
    int tuneFrames_ = 0;
    float offset_ = 0;  // applied offset, semitones, [-0.5, 0.5]

    bool climbing_ = false;         // attackPitch: still scooping at the lookahead end
    std::int64_t waitStart_ = -1;   // first frame a scooping note-on was held back
    // Last detected vibrato, trusted until frame vibUntil_.
    float vibCentre_ = 0, vibLo_ = 0, vibHi_ = 0;
    std::int64_t vibUntil_ = -1;
    // Range of the latest peak/trough pair, NaN if the pitch is not turning.
    float earlyLo_ = 0, earlyHi_ = 0;
    // The pitch (on the singer's grid) the sounding note stands for: note_, except
    // when the attack turned out to be one side of a vibrato.
    float ref_ = 0;
    bool attacked_ = false;  // note_ was named from an attack, not a legato step
};

}  // namespace tone
