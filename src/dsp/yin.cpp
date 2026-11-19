#include "dsp/yin.hpp"

#include <algorithm>
#include <cmath>

namespace tone {

YinDetector::YinDetector(const YinConfig& cfg) : cfg_(cfg) {
    tauMin_ = std::max<std::size_t>(2, static_cast<std::size_t>(std::floor(cfg.sampleRate / cfg.maxHz)));
    tauMax_ = static_cast<std::size_t>(std::ceil(cfg.sampleRate / cfg.minHz));
    diff_.assign(tauMax_ + 2, 0.0f);
}

PitchEstimate YinDetector::process(const float* x) {
    PitchEstimate est;
    const std::size_t W = cfg_.window;

    float energy = 0;
    for (std::size_t j = 0; j < W; ++j) energy += x[j] * x[j];
    est.rms = std::sqrt(energy / static_cast<float>(W));
    if (est.rms < 1e-6f) return est;

    // 1. Difference function. Hot loop: built with reassociation enabled so it
    //    vectorizes (see CMakeLists.txt).
    diff_[0] = 0;
    for (std::size_t tau = 1; tau <= tauMax_ + 1; ++tau) {
        const float* y = x + tau;
        float sum = 0;
        for (std::size_t j = 0; j < W; ++j) {
            const float d = x[j] - y[j];
            sum += d * d;
        }
        diff_[tau] = sum;
    }

    // 2. Cumulative mean normalized difference (in place).
    diff_[0] = 1.0f;
    float running = 0;
    for (std::size_t tau = 1; tau <= tauMax_ + 1; ++tau) {
        running += diff_[tau];
        diff_[tau] = running > 0 ? diff_[tau] * static_cast<float>(tau) / running : 1.0f;
    }

    // 3. Absolute threshold, then descend to the local minimum.
    std::size_t tau = 0;
    for (std::size_t t = tauMin_; t <= tauMax_; ++t) {
        if (diff_[t] < cfg_.threshold) {
            while (t + 1 <= tauMax_ && diff_[t + 1] < diff_[t]) ++t;
            tau = t;
            break;
        }
    }
    if (tau == 0) {  // no clear periodicity -> unvoiced; still report best guess
        tau = tauMin_;
        for (std::size_t t = tauMin_ + 1; t <= tauMax_; ++t)
            if (diff_[t] < diff_[tau]) tau = t;
        est.confidence = std::clamp(1.0f - diff_[tau], 0.0f, 1.0f);
        est.frequency = cfg_.sampleRate / static_cast<float>(tau);
        est.voiced = false;
        return est;
    }

    // 4. Parabolic interpolation for sub-sample precision.
    float refined = static_cast<float>(tau);
    {
        const float a = diff_[tau - 1], b = diff_[tau], c = diff_[tau + 1];
        const float denom = a - 2.0f * b + c;
        if (std::fabs(denom) > 1e-12f) refined += std::clamp(0.5f * (a - c) / denom, -1.0f, 1.0f);
    }

    est.frequency = cfg_.sampleRate / refined;
    est.confidence = std::clamp(1.0f - diff_[tau], 0.0f, 1.0f);
    est.voiced = true;
    return est;
}

}  // namespace tone
