#pragma once
// Owns the ring buffer and the DSP thread. Audio thread -> push(); DSP thread
// runs YIN + tracker; UI thread reads latest().
#include <atomic>
#include <mutex>
#include <thread>
#include <vector>

#include "core/ring_buffer.hpp"
#include "dsp/pitch_tracker.hpp"
#include "dsp/yin.hpp"

namespace tone {

struct EngineConfig {
    YinConfig yin;
    TrackerConfig tracker;
    std::size_t hop = 512;
    std::size_t ringCapacity = 16384;
};

struct EngineState {
    TrackedPitch pitch;
    unsigned long overruns = 0;   // samples dropped because DSP fell behind
    unsigned long frames = 0;     // analysis frames processed
};

class Engine {
public:
    explicit Engine(EngineConfig cfg);
    ~Engine() { stop(); }

    // Real-time safe. Call from the audio thread only.
    void push(const float* samples, std::size_t n);

    void start();
    void stop();
    EngineState latest() const;

private:
    void run();

    EngineConfig cfg_;
    SpscRingBuffer<float> ring_;
    YinDetector yin_;
    PitchTracker tracker_;
    std::vector<float> frame_, hopBuf_;
    float dcX1_ = 0, dcY1_ = 0, dcR_ = 0.997f;

    std::atomic<bool> running_{false};
    std::atomic<unsigned long> overruns_{0};
    std::thread thread_;

    mutable std::mutex stateMutex_;
    EngineState state_;
};

}  // namespace tone
