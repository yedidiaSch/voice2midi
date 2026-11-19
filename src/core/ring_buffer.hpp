#pragma once
// Single-producer / single-consumer lock-free ring buffer.
// Producer = audio thread, consumer = DSP thread. Never blocks, never allocates
// after construction.
#include <algorithm>
#include <atomic>
#include <cstddef>
#include <vector>

namespace tone {

template <typename T>
class SpscRingBuffer {
public:
    explicit SpscRingBuffer(std::size_t minCapacity)
        : buf_(roundUpPow2(minCapacity)), mask_(buf_.size() - 1) {}

    std::size_t capacity() const { return buf_.size(); }

    // Producer side. Returns number of elements actually written.
    std::size_t push(const T* data, std::size_t n) {
        const std::size_t w = write_.load(std::memory_order_relaxed);
        const std::size_t r = read_.load(std::memory_order_acquire);
        n = std::min(n, buf_.size() - (w - r));
        for (std::size_t i = 0; i < n; ++i) buf_[(w + i) & mask_] = data[i];
        write_.store(w + n, std::memory_order_release);
        return n;
    }

    // Consumer side. Returns number of elements actually read.
    std::size_t pop(T* out, std::size_t n) {
        const std::size_t r = read_.load(std::memory_order_relaxed);
        const std::size_t w = write_.load(std::memory_order_acquire);
        n = std::min(n, w - r);
        for (std::size_t i = 0; i < n; ++i) out[i] = buf_[(r + i) & mask_];
        read_.store(r + n, std::memory_order_release);
        return n;
    }

    std::size_t available() const {
        return write_.load(std::memory_order_acquire) - read_.load(std::memory_order_acquire);
    }

private:
    static std::size_t roundUpPow2(std::size_t v) {
        std::size_t p = 1;
        while (p < v) p <<= 1;
        return p;
    }

    std::vector<T> buf_;
    std::size_t mask_;
    alignas(64) std::atomic<std::size_t> write_{0};
    alignas(64) std::atomic<std::size_t> read_{0};
};

}  // namespace tone
