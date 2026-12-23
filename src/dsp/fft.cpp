#include "dsp/fft.hpp"

#include <cmath>
#include <numbers>
#include <stdexcept>
#include <utility>

namespace tone {

Fft::Fft(std::size_t size) : n_(size), bitrev_(size), twiddle_(size / 2), stageRe_(size), stageIm_(size) {
    if (size < 2 || (size & (size - 1))) throw std::invalid_argument("FFT size must be a power of two");
    std::size_t bits = 0;
    while ((std::size_t{1} << bits) < size) ++bits;
    for (std::size_t i = 0; i < size; ++i) {
        std::size_t r = 0;
        for (std::size_t b = 0; b < bits; ++b) r |= ((i >> b) & 1) << (bits - 1 - b);
        bitrev_[i] = r;
    }
    for (std::size_t k = 0; k < size / 2; ++k) {
        const double a = -2.0 * std::numbers::pi * static_cast<double>(k) / static_cast<double>(size);
        twiddle_[k] = {static_cast<float>(std::cos(a)), static_cast<float>(std::sin(a))};
    }
    for (std::size_t half = 1; half < size; half <<= 1) {
        for (std::size_t k = 0; k < half; ++k) {
            stageRe_[half + k] = twiddle_[k * (size / (2 * half))].real();
            stageIm_[half + k] = twiddle_[k * (size / (2 * half))].imag();
        }
    }
}

void Fft::forward(std::complex<float>* x) const {
    for (std::size_t i = 0; i < n_; ++i)
        if (i < bitrev_[i]) std::swap(x[i], x[bitrev_[i]]);
    for (std::size_t len = 2; len <= n_; len <<= 1) {
        const std::size_t half = len / 2, step = n_ / len;
        for (std::size_t i = 0; i < n_; i += len) {
            for (std::size_t k = 0; k < half; ++k) {
                const std::complex<float> t = twiddle_[k * step] * x[i + k + half];
                x[i + k + half] = x[i + k] - t;
                x[i + k] += t;
            }
        }
    }
}

namespace {

// Contiguous, non-aliasing arrays so the compiler vectorizes this.
void butterflies(float* __restrict ar, float* __restrict ai, float* __restrict br, float* __restrict bi,
                 const float* __restrict wr, const float* __restrict wi, std::size_t count) {
    for (std::size_t k = 0; k < count; ++k) {
        const float tr = wr[k] * br[k] - wi[k] * bi[k];
        const float ti = wr[k] * bi[k] + wi[k] * br[k];
        br[k] = ar[k] - tr;
        bi[k] = ai[k] - ti;
        ar[k] += tr;
        ai[k] += ti;
    }
}

}  // namespace

void Fft::forwardSplit(float* re, float* im) const {
    for (std::size_t i = 0; i < n_; ++i) {
        const std::size_t r = bitrev_[i];
        if (i < r) {
            std::swap(re[i], re[r]);
            std::swap(im[i], im[r]);
        }
    }
    if (n_ == 2) {
        butterflies(re, im, re + 1, im + 1, &stageRe_[1], &stageIm_[1], 1);
        return;
    }
    // First two stages together: their twiddles are only 1 and -i.
    for (std::size_t i = 0; i < n_; i += 4) {
        const float ar = re[i] + re[i + 1], ai = im[i] + im[i + 1];
        const float br = re[i] - re[i + 1], bi = im[i] - im[i + 1];
        const float cr = re[i + 2] + re[i + 3], ci = im[i + 2] + im[i + 3];
        const float dr = re[i + 2] - re[i + 3], di = im[i + 2] - im[i + 3];
        re[i] = ar + cr;
        im[i] = ai + ci;
        re[i + 1] = br + di;
        im[i + 1] = bi - dr;
        re[i + 2] = ar - cr;
        im[i + 2] = ai - ci;
        re[i + 3] = br - di;
        im[i + 3] = bi + dr;
    }
    for (std::size_t half = 4; half < n_; half <<= 1)
        for (std::size_t i = 0; i < n_; i += 2 * half)
            butterflies(re + i, im + i, re + i + half, im + i + half, &stageRe_[half], &stageIm_[half], half);
}

}  // namespace tone
