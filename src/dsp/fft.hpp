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

private:
    std::size_t n_;
    std::vector<std::size_t> bitrev_;
    std::vector<std::complex<float>> twiddle_;
};

}  // namespace tone
