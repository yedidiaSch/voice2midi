#pragma once
// YIN fundamental-frequency estimator (de Cheveigné & Kawahara, 2002).
#include <cstddef>
#include <optional>
#include <vector>

#include "dsp/fft.hpp"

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
    bool directDifference = false;  // O(W*tauMax) reference loop, for tests
};

class YinDetector {
public:
    explicit YinDetector(const YinConfig& cfg);  // allocates

    // Samples that process() reads: W + tauMax + 1 (the extra lag is for
    // parabolic interpolation at tauMax).
    std::size_t frameSize() const { return cfg_.window + tauMax_ + 1; }
    const YinConfig& config() const { return cfg_; }

    // Lags of the difference function: 0 .. lags() - 1.
    std::size_t lags() const { return tauMax_ + 2; }

    // frame must hold frameSize() samples. Does not allocate.
    PitchEstimate process(const float* frame);

    // d(tau) = sum_{j<W} (x[j] - x[j+tau])^2 into out[0 .. lags()-1].
    // Both forms are equivalent up to float rounding. Neither allocates.
    void difference(const float* frame, float* out);  // FFT, O(N log N)
    void differenceDirect(const float* frame, float* out) const;

private:
    YinConfig cfg_;
    std::size_t tauMin_;
    std::size_t tauMax_;
    std::vector<float> diff_;  // d(tau), then d'(tau) in place
    std::optional<Fft> fft_;
    std::vector<float> re_, im_;  // FFT work buffers
};

}  // namespace tone
