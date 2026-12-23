#include "dsp/yin.hpp"

#include <algorithm>
#include <cmath>

namespace tone {

YinDetector::YinDetector(const YinConfig& cfg) : cfg_(cfg) {
    tauMin_ = std::max<std::size_t>(2, static_cast<std::size_t>(std::floor(cfg.sampleRate / cfg.maxHz)));
    tauMax_ = static_cast<std::size_t>(std::ceil(cfg.sampleRate / cfg.minHz));
    diff_.assign(lags(), 0.0f);
    // The circular correlation is alias-free for every lag once L >= frameSize().
    std::size_t n = 2;
    while (n < frameSize()) n <<= 1;
    fft_.emplace(n);
    re_.assign(n, 0.0f);
    im_.assign(n, 0.0f);
}

void YinDetector::differenceDirect(const float* x, float* out) const {
    // Hot loop: built with reassociation enabled so it vectorizes (CMakeLists.txt).
    const std::size_t W = cfg_.window;
    out[0] = 0;
    for (std::size_t tau = 1; tau < lags(); ++tau) {
        const float* y = x + tau;
        float sum = 0;
        for (std::size_t j = 0; j < W; ++j) {
            const float d = x[j] - y[j];
            sum += d * d;
        }
        out[tau] = sum;
    }
}

void YinDetector::difference(const float* x, float* out) {
    // d(tau) = E(0) + E(tau) - 2 r(tau), with E(tau) the energy of the window at
    // lag tau and r the cross-correlation of x[0..W) with the whole frame.
    const std::size_t W = cfg_.window, N = frameSize(), L = fft_->size();
    float* re = re_.data();
    float* im = im_.data();

    // Both real inputs packed into one complex transform.
    std::fill(std::copy(x, x + W, re), re + L, 0.0f);
    std::fill(std::copy(x, x + N, im), im + L, 0.0f);
    fft_->forwardSplit(re, im);

    // Separate the two spectra and form conj(conj(A) * B), which is Hermitian.
    for (std::size_t k = 0; k <= L / 2; ++k) {
        const std::size_t m = (L - k) & (L - 1);
        const float pr = re[k], pi = im[k], qr = re[m], qi = im[m];
        const float ar = 0.5f * (pr + qr), ai = 0.5f * (pi - qi);
        const float br = 0.5f * (pi + qi), bi = 0.5f * (qr - pr);
        const float cr = ar * br + ai * bi, ci = ar * bi - ai * br;
        re[k] = cr;
        im[k] = -ci;
        re[m] = cr;
        im[m] = ci;
    }
    fft_->forwardSplit(re, im);  // re is now L * r(tau)

    // Energies in double: the running update must not drift.
    double e0 = 0;
    for (std::size_t j = 0; j < W; ++j) e0 += static_cast<double>(x[j]) * x[j];
    double e = e0;
    const double scale = 2.0 / static_cast<double>(L);
    out[0] = 0;
    for (std::size_t tau = 1; tau < lags(); ++tau) {
        const double in = x[tau + W - 1], gone = x[tau - 1];
        e += in * in - gone * gone;
        out[tau] = static_cast<float>(std::max(0.0, e0 + e - scale * re[tau]));
    }
}

PitchEstimate YinDetector::process(const float* x) {
    PitchEstimate est;
    const std::size_t W = cfg_.window;

    float energy = 0;
    for (std::size_t j = 0; j < W; ++j) energy += x[j] * x[j];
    est.rms = std::sqrt(energy / static_cast<float>(W));
    if (est.rms < 1e-6f) return est;

    // 1. Difference function.
    if (cfg_.directDifference)
        differenceDirect(x, diff_.data());
    else
        difference(x, diff_.data());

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
