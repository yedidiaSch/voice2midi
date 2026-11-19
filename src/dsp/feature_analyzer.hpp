#pragma once
// Per-hop feature extraction: pitch (YIN), level, spectral centroid, flux.
// Each frame describes the audio centred at `time` (absolute input sample).
#include <complex>
#include <cstdint>
#include <memory>
#include <vector>

#include "dsp/fft.hpp"
#include "dsp/yin.hpp"

namespace tone {

struct FeatureFrame {
    std::int64_t time = 0;  // centre sample index
    float f0 = 0;
    float confidence = 0;
    bool voiced = false;
    float levelDb = -120;
    float centroidHz = 0;
    float flux = 0;
};

struct AnalyzerConfig {
    double sampleRate = 48000;
    float minHz = 70;
    float maxHz = 1500;
    float yinThreshold = 0.15f;
};

class FeatureAnalyzer {
public:
    void prepare(const AnalyzerConfig& cfg);  // allocates
    void reset();

    int hop() const { return hop_; }
    int span() const { return span_; }
    int delay() const { return span_ - 1 - span_ / 2; }  // newest sample - frame centre

    // Feed exactly up to the next hop boundary; returns true when `out` is filled.
    // samplesUntilHop() tells how many samples complete the current hop.
    int samplesUntilHop() const { return hop_ - fill_; }
    bool push(const float* in, int n, FeatureFrame& out);

private:
    void analyse(FeatureFrame& out);

    AnalyzerConfig cfg_;
    int hop_ = 128, span_ = 0, fill_ = 0, yinFrame_ = 0, rmsLen_ = 0;
    std::int64_t newest_ = -1;   // absolute index of newest sample in hist_
    std::vector<float> hist_, dcOut_;
    float dcX1_ = 0, dcY1_ = 0, dcR_ = 0.997f;
    std::unique_ptr<YinDetector> yin_;
    std::unique_ptr<Fft> fft_;
    std::vector<float> window_, prevLogMag_;
    std::vector<std::complex<float>> spec_;
};

}  // namespace tone
