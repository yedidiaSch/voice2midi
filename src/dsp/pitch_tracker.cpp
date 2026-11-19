#include "dsp/pitch_tracker.hpp"

#include <algorithm>
#include <cmath>

namespace tone {

void PitchTracker::reset() {
    const float level = out_.levelDb;
    out_ = TrackedPitch{};
    out_.levelDb = level;
    histCount_ = histPos_ = 0;
    candidate_ = -1;
    candidateFrames_ = 0;
}

float PitchTracker::median() const {
    std::array<float, kMedian> tmp = history_;
    for (std::size_t i = 1; i < histCount_; ++i)  // insertion sort, n <= 5
        for (std::size_t j = i; j > 0 && tmp[j - 1] > tmp[j]; --j) std::swap(tmp[j - 1], tmp[j]);
    return tmp[histCount_ / 2];
}

TrackedPitch PitchTracker::update(const PitchEstimate& e) {
    out_.levelDb = 20.0f * std::log10(e.rms + 1e-9f);
    const bool valid = e.voiced && e.frequency > 0 && out_.levelDb > cfg_.silenceDb;

    if (!valid) {
        ++silentFrames_;
        if (static_cast<float>(silentFrames_) * cfg_.hopSeconds > cfg_.holdSeconds) reset();
        return out_;
    }
    silentFrames_ = 0;

    // Median over log-frequency rejects isolated octave errors.
    history_[histPos_] = 69.0f + 12.0f * std::log2(e.frequency / cfg_.a4Hz);
    histPos_ = (histPos_ + 1) % kMedian;
    histCount_ = std::min(histCount_ + 1, kMedian);
    const float m = median();
    const int nearest = static_cast<int>(std::lround(m));

    bool switched = false;
    if (out_.note < 0) {
        out_.note = nearest;
        switched = true;
    } else if (nearest != out_.note) {
        if (nearest == candidate_) {
            if (++candidateFrames_ >= cfg_.noteChangeFrames) {
                out_.note = nearest;
                switched = true;
            }
        } else {
            candidate_ = nearest;
            candidateFrames_ = 1;
        }
    } else {
        candidate_ = -1;
        candidateFrames_ = 0;
    }
    if (switched) {
        candidate_ = -1;
        candidateFrames_ = 0;
    }

    out_.exactMidi = (switched || !out_.active) ? m : out_.exactMidi + cfg_.smoothing * (m - out_.exactMidi);
    out_.cents = (out_.exactMidi - static_cast<float>(out_.note)) * 100.0f;
    out_.frequency = cfg_.a4Hz * std::exp2((out_.exactMidi - 69.0f) / 12.0f);
    out_.confidence = e.confidence;
    out_.active = true;
    return out_;
}

}  // namespace tone
