#pragma once
// YIN fundamental-frequency estimator (de Cheveigné & Kawahara, 2002).
#include <cstddef>
#include <vector>

namespace tone {

struct PitchEstimate {
    float frequency = 0;   // Hz, valid only if voiced
    float confidence = 0;  // 1 - d'(tau), in [0, 1]
    float rms = 0;         // linear RMS of the analysis window
    bool voiced = false;
};

struct YinConfig {
    float sampleRate = 48000;
    std::size_t window = 2048;  // integration window W
    float minHz = 50;
    float maxHz = 2000;
    float threshold = 0.15f;
};

class YinDetector {
public:
    explicit YinDetector(const YinConfig& cfg);

    // Samples that process() reads: W + tauMax.
    std::size_t frameSize() const { return cfg_.window + tauMax_; }
    const YinConfig& config() const { return cfg_; }

    // frame must hold frameSize() samples. Does not allocate.
    PitchEstimate process(const float* frame);

private:
    YinConfig cfg_;
    std::size_t tauMin_;
    std::size_t tauMax_;
    std::vector<float> diff_;  // d(tau), then d'(tau) in place
};

}  // namespace tone
