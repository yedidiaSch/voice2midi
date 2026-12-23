#include "engine/live_analyzer.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace tone {

void LiveAnalyzer::prepare(const AnalyzerConfig& cfg) {
    cfg_ = cfg;
    const double sr = cfg.sampleRate;
    hop_ = std::max(16, static_cast<int>(std::lround(sr * 128.0 / 48000.0)));

    const float floorHz[kTiers] = {190.0f, 125.0f, 90.0f, cfg.minHz};
    std::size_t longest = 0;
    for (int i = 0; i < kTiers; ++i) {
        YinConfig yc;
        yc.sampleRate = static_cast<float>(sr);
        yc.minHz = std::max(cfg.minHz, floorHz[i]);
        yc.maxHz = cfg.maxHz;
        yc.threshold = cfg.yinThreshold;
        const auto tauMax = static_cast<std::size_t>(std::ceil(sr / yc.minHz));
        yc.window = std::max(static_cast<std::size_t>(std::lround(sr * 0.004)), tauMax);
        auto& y = yin_[static_cast<std::size_t>(i)];
        y = std::make_unique<YinDetector>(yc);
        longest = std::max(longest, y->frameSize());
    }

    const int nfft = sr > 50000 ? 1024 : 512;
    fft_ = std::make_unique<Fft>(static_cast<std::size_t>(nfft));
    window_.resize(static_cast<std::size_t>(nfft));
    for (int i = 0; i < nfft; ++i)
        window_[static_cast<std::size_t>(i)] =
            0.5f - 0.5f * std::cos(2.0f * std::numbers::pi_v<float> * static_cast<float>(i) / static_cast<float>(nfft));
    spec_.assign(static_cast<std::size_t>(nfft), {});

    rmsLen_ = static_cast<int>(std::lround(sr * 0.005));
    // +1: YinDetector::process reads one sample beyond frameSize().
    hist_.assign(std::max({longest + 1, static_cast<std::size_t>(nfft), static_cast<std::size_t>(rmsLen_)}), 0.0f);
    dcR_ = 1.0f - 2.0f * std::numbers::pi_v<float> * 20.0f / static_cast<float>(sr);
    reset();
}

void LiveAnalyzer::reset() {
    std::fill(hist_.begin(), hist_.end(), 0.0f);
    fill_ = 0;
    newest_ = -1;
    dcX1_ = dcY1_ = 0;
}

bool LiveAnalyzer::push(const float* in, int n, FeatureFrame& out) {
    const auto un = static_cast<std::size_t>(n);
    std::move(hist_.begin() + static_cast<long>(un), hist_.end(), hist_.begin());
    for (std::size_t i = 0; i < un; ++i) {
        const float y = in[i] - dcX1_ + dcR_ * dcY1_;
        dcX1_ = in[i];
        dcY1_ = y;
        hist_[hist_.size() - un + i] = y;
    }
    newest_ += n;
    fill_ += n;
    if (fill_ < hop_) return false;
    fill_ = 0;
    analyse(out);
    return true;
}

void LiveAnalyzer::analyse(FeatureFrame& out) {
    out.time = newest_;
    const float* end = hist_.data() + hist_.size();

    float e = 0;
    for (const float* p = end - rmsLen_; p < end; ++p) e += *p * *p;
    out.levelDb = 10.0f * std::log10(e / static_cast<float>(rmsLen_) + 1e-12f);

    std::array<PitchEstimate, kTiers> est;
    for (std::size_t i = 0; i < kTiers; ++i) est[i] = yin_[i]->process(end - yin_[i]->frameSize() - 1);
    // Freshest useful estimate: the second window, else the shortest, else longer ones.
    PitchEstimate best = est[1].voiced ? est[1] : est[0].voiced ? est[0] : est[2].voiced ? est[2] : est[3];
    // A longer window wins when a shorter one sits on a harmonic of it.
    for (std::size_t i = 2; i < kTiers; ++i) {
        if (!best.voiced || !est[i].voiced) continue;
        const float ratio = best.frequency / est[i].frequency;
        if (ratio > 1.8f && std::fabs(ratio - std::round(ratio)) < 0.06f * ratio) best = est[i];
    }
    out.f0 = best.frequency;
    out.confidence = best.confidence;
    out.voiced = best.voiced;

    const int n = static_cast<int>(fft_->size());
    for (int i = 0; i < n; ++i) spec_[static_cast<std::size_t>(i)] = {end[i - n] * window_[static_cast<std::size_t>(i)], 0.0f};
    fft_->forward(spec_.data());
    const float binHz = static_cast<float>(cfg_.sampleRate) / static_cast<float>(n);
    float num = 0, den = 0;
    for (int k = 1; k <= n / 2; ++k) {
        const float mag = std::abs(spec_[static_cast<std::size_t>(k)]);
        num += mag * binHz * static_cast<float>(k);
        den += mag;
    }
    out.centroidHz = den > 1e-9f ? num / den : 0.0f;
    out.flux = 0;
}

}  // namespace tone
