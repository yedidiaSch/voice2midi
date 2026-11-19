#include "dsp/feature_analyzer.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace tone {

void FeatureAnalyzer::prepare(const AnalyzerConfig& cfg) {
    cfg_ = cfg;
    const double sr = cfg.sampleRate;
    hop_ = std::max(16, static_cast<int>(std::lround(sr * 128.0 / 48000.0)));

    YinConfig yc;
    yc.sampleRate = static_cast<float>(sr);
    yc.minHz = cfg.minHz;
    yc.maxHz = cfg.maxHz;
    yc.threshold = cfg.yinThreshold;
    const auto tauMax = static_cast<std::size_t>(std::ceil(sr / cfg.minHz));
    yc.window = std::max<std::size_t>(256, tauMax * 3 / 2);
    yin_ = std::make_unique<YinDetector>(yc);
    yinFrame_ = static_cast<int>(yin_->frameSize());

    const int nfft = sr > 50000 ? 2048 : 1024;
    fft_ = std::make_unique<Fft>(static_cast<std::size_t>(nfft));
    window_.resize(static_cast<std::size_t>(nfft));
    for (int i = 0; i < nfft; ++i)
        window_[static_cast<std::size_t>(i)] =
            0.5f - 0.5f * std::cos(2.0f * std::numbers::pi_v<float> * static_cast<float>(i) / static_cast<float>(nfft));
    spec_.assign(static_cast<std::size_t>(nfft), {});
    prevLogMag_.assign(static_cast<std::size_t>(nfft / 2 + 1), 0.0f);

    rmsLen_ = static_cast<int>(std::lround(sr * 0.010));
    span_ = std::max({yinFrame_, nfft, rmsLen_});
    span_ += span_ & 1;  // even, so the centre is exact
    hist_.assign(static_cast<std::size_t>(span_), 0.0f);
    dcR_ = 1.0f - 2.0f * std::numbers::pi_v<float> * 20.0f / static_cast<float>(sr);
    reset();
}

void FeatureAnalyzer::reset() {
    std::fill(hist_.begin(), hist_.end(), 0.0f);
    std::fill(prevLogMag_.begin(), prevLogMag_.end(), 0.0f);
    fill_ = 0;
    newest_ = -1;
    dcX1_ = dcY1_ = 0;
}

bool FeatureAnalyzer::push(const float* in, int n, FeatureFrame& out) {
    // Caller guarantees n <= samplesUntilHop().
    const auto h = static_cast<std::size_t>(hist_.size());
    const auto un = static_cast<std::size_t>(n);
    std::move(hist_.begin() + static_cast<long>(un), hist_.end(), hist_.begin());
    for (std::size_t i = 0; i < un; ++i) {
        const float y = in[i] - dcX1_ + dcR_ * dcY1_;
        dcX1_ = in[i];
        dcY1_ = y;
        hist_[h - un + i] = y;
    }
    newest_ += n;
    fill_ += n;
    if (fill_ < hop_) return false;
    fill_ = 0;
    analyse(out);
    return true;
}

void FeatureAnalyzer::analyse(FeatureFrame& out) {
    const int centre = span_ / 2;  // index of centre sample in hist_
    out.time = newest_ - delay();

    // Level: RMS over rmsLen_ centred.
    {
        const int start = centre - rmsLen_ / 2;
        float e = 0;
        for (int i = 0; i < rmsLen_; ++i) e += hist_[static_cast<std::size_t>(start + i)] * hist_[static_cast<std::size_t>(start + i)];
        out.levelDb = 10.0f * std::log10(e / static_cast<float>(rmsLen_) + 1e-12f);
    }

    // Pitch: YIN frame centred.
    {
        const auto est = yin_->process(hist_.data() + (centre - yinFrame_ / 2));
        out.f0 = est.frequency;
        out.confidence = est.confidence;
        out.voiced = est.voiced;
    }

    // Spectrum: centroid + positive log flux.
    {
        const int n = static_cast<int>(fft_->size());
        const int start = centre - n / 2;
        for (int i = 0; i < n; ++i)
            spec_[static_cast<std::size_t>(i)] = {hist_[static_cast<std::size_t>(start + i)] * window_[static_cast<std::size_t>(i)], 0.0f};
        fft_->forward(spec_.data());
        const float binHz = static_cast<float>(cfg_.sampleRate) / static_cast<float>(n);
        float num = 0, den = 0, flux = 0;
        for (int k = 1; k <= n / 2; ++k) {
            const float mag = std::abs(spec_[static_cast<std::size_t>(k)]);
            num += mag * binHz * static_cast<float>(k);
            den += mag;
            const float lm = std::log1p(100.0f * mag);
            flux += std::max(0.0f, lm - prevLogMag_[static_cast<std::size_t>(k)]);
            prevLogMag_[static_cast<std::size_t>(k)] = lm;
        }
        out.centroidHz = den > 1e-9f ? num / den : 0.0f;
        out.flux = flux / static_cast<float>(n / 2);
    }
}

}  // namespace tone
