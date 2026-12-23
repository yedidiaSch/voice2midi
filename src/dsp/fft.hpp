#pragma once
// Small iterative radix-2 complex FFT. Tables are built in the constructor;
// forward() does not allocate.
#include <complex>
#include <cstddef>
#include <vector>

namespace tone {

class Fft {
public:
    explicit Fft(std::size_t size);  // size must be a power of two
    std::size_t size() const { return n_; }
    void forward(std::complex<float>* data) const;  // in place
    // Same transform on separate real/imaginary arrays; vectorizes, much faster.
    void forwardSplit(float* re, float* im) const;

private:
    std::size_t n_;
    std::vector<std::size_t> bitrev_;
    std::vector<std::complex<float>> twiddle_;
    std::vector<float> stageRe_, stageIm_;  // twiddles of the stage with half-size h at [h, 2h)
};

}  // namespace tone
