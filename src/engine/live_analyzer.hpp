#pragma once
// Causal feature extraction for Live mode: every frame describes the newest audio
// (time = newest sample), unlike FeatureAnalyzer which centres a long window and
// so reports 18 ms late. Pitch comes from YIN at four window lengths aligned to
// the newest sample: short ones react fast to high voices, the long ones cover
// low notes and overrule octave errors of the short ones.
#include <array>
#include <complex>
#include <cstdint>
#include <memory>
#include <vector>

#include "dsp/feature_analyzer.hpp"

namespace tone {

class LiveAnalyzer {
public:
    void prepare(const AnalyzerConfig& cfg);  // allocates
    void reset();

    int hop() const { return hop_; }
    int samplesUntilHop() const { return hop_ - fill_; }
    bool push(const float* in, int n, FeatureFrame& out);  // n <= samplesUntilHop()

private:
    static constexpr int kTiers = 4;
    void analyse(FeatureFrame& out);

    AnalyzerConfig cfg_;
    int hop_ = 128, fill_ = 0, rmsLen_ = 0;
    std::int64_t newest_ = -1;
    std::vector<float> hist_;
    float dcX1_ = 0, dcY1_ = 0, dcR_ = 0.997f;
    std::array<std::unique_ptr<YinDetector>, kTiers> yin_;  // shortest first
    std::unique_ptr<Fft> fft_;
    std::vector<float> window_;
    std::vector<std::complex<float>> spec_;
};

}  // namespace tone
