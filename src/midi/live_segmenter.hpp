#pragma once
// Low-latency note segmentation for live playing: strictly causal, no lookahead.
// Same push() interface as NoteSegmenter, but expects frames that describe the
// newest audio (see engine/live_analyzer.hpp). A note opens on the first stable
// pitch, pitch bend then carries the exact pitch, and notes close late.
#include <array>
#include <cstdint>

#include "dsp/feature_analyzer.hpp"
#include "engine/settings.hpp"
#include "midi/expr_event.hpp"

namespace tone {

class LiveSegmenter {
public:
    static constexpr int kMaxEventsPerFrame = 8;

    void prepare(double sampleRate, int hop, float lookaheadMs);  // lookahead is ignored
    void reset();
    void setRuntime(const RuntimeSettings& rt) { rt_ = rt; }

    int lookaheadFrames() const { return 0; }

    // Push the newest frame; writes the events it causes into `out`.
    int push(const FeatureFrame& f, ExprEvent* out);
    int forceNoteOff(ExprEvent* out);

    bool inNote() const { return inNote_; }
    const FeatureFrame* decidedFrame() const { return newest_ >= 0 ? &last_ : nullptr; }
    int soundingNote() const { return inNote_ ? note_ + rt_.transpose : -1; }

private:
    static constexpr int kRing = 1024;  // frames of history (> 2.7 s)

    int frames(float ms) const;
    float pitchAt(std::int64_t i) const { return midi_[static_cast<std::size_t>(i % kRing)]; }
    float levelAt(std::int64_t i) const { return level_[static_cast<std::size_t>(i % kRing)]; }
    float smoothPitch() const;                       // median of the last 3 frames
    float medianPitch(std::int64_t from);            // median of from..newest
    bool settled(int len) const;                     // pitch nearly still over len frames
    float maxLevel(int len) const;
    float minLevel(int len) const;
    float attackLevel() const;                       // velocity level at a note-on
    float mapRange(float db, float lo, float hi) const;
    int framesToOpen(const FeatureFrame& f) const;   // stable estimates needed for a note-on
    void noteOn(int note, float velDb, float pitch, ExprEvent* out, int& n);
    void noteOff(int note, ExprEvent* out, int& n);

    double sr_ = 48000;
    int hop_ = 128;
    RuntimeSettings rt_;
    std::array<float, kRing> midi_{}, level_{}, scratch_{};
    FeatureFrame last_;
    std::int64_t newest_ = -1;

    bool inNote_ = false;
    int note_ = 0;             // concert MIDI note
    int ref_ = 0;              // semitone the singer settled on (differs from note_ after a scoop)
    std::int64_t noteStart_ = 0, reopenAt_ = 0, lastOffAt_ = -kRing;
    int stable_ = 0, inactive_ = 0, jump_ = 0;
    float prevRaw_ = 0, lastBend_ = 0;
    float pressEma_ = 0, timbreEma_ = 0;
};

}  // namespace tone
