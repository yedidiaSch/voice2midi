#pragma once
// Turns noisy per-frame estimates into a stable, display-ready pitch:
// gate -> median (log-freq) -> note lock with hysteresis -> EMA -> hold.
#include <array>
#include <cstddef>

#include "dsp/yin.hpp"

namespace tone {

struct TrackerConfig {
    float hopSeconds = 512.0f / 48000.0f;
    float silenceDb = -55.0f;
    int noteChangeFrames = 3;
    float holdSeconds = 0.25f;
    float smoothing = 0.35f;  // EMA coefficient for the new value (1 = no smoothing)
    float a4Hz = 440.0f;
};

struct TrackedPitch {
    bool active = false;   // a note is being shown
    int note = -1;         // locked concert MIDI note
    float exactMidi = 0;   // smoothed fractional MIDI
    float cents = 0;       // smoothed deviation from `note`
    float frequency = 0;   // smoothed Hz
    float confidence = 0;
    float levelDb = -120;  // input level, always updated
};

class PitchTracker {
public:
    static constexpr std::size_t kMedian = 5;

    explicit PitchTracker(const TrackerConfig& cfg) : cfg_(cfg) {}
    TrackedPitch update(const PitchEstimate& e);
    void reset();

private:
    float median() const;

    TrackerConfig cfg_;
    TrackedPitch out_;
    std::array<float, kMedian> history_{};
    std::size_t histCount_ = 0, histPos_ = 0;
    int candidate_ = -1, candidateFrames_ = 0;
    int silentFrames_ = 0;
};

}  // namespace tone
