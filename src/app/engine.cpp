#include "app/engine.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <numbers>

namespace tone {

Engine::Engine(EngineConfig cfg)
    : cfg_(cfg), ring_(cfg.ringCapacity), yin_(cfg.yin), tracker_(cfg.tracker) {
    frame_.assign(yin_.frameSize(), 0.0f);
    hopBuf_.assign(cfg_.hop, 0.0f);
    // One-pole DC blocker, ~20 Hz corner.
    dcR_ = 1.0f - 2.0f * std::numbers::pi_v<float> * 20.0f / cfg_.yin.sampleRate;
}

void Engine::push(const float* samples, std::size_t n) {
    const std::size_t written = ring_.push(samples, n);
    if (written < n) overruns_.fetch_add(n - written, std::memory_order_relaxed);
}

void Engine::start() {
    running_ = true;
    thread_ = std::thread([this] { run(); });
}

void Engine::stop() {
    running_ = false;
    if (thread_.joinable()) thread_.join();
}

EngineState Engine::latest() const {
    std::lock_guard lock(stateMutex_);
    return state_;
}

void Engine::run() {
    const std::size_t hop = cfg_.hop, n = frame_.size();
    unsigned long frames = 0;
    while (running_.load(std::memory_order_relaxed)) {
        if (ring_.available() < hop) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
            continue;
        }
        ring_.pop(hopBuf_.data(), hop);
        for (auto& s : hopBuf_) {  // DC blocker: y = x - x1 + R*y1
            const float y = s - dcX1_ + dcR_ * dcY1_;
            dcX1_ = s;
            dcY1_ = y;
            s = y;
        }
        // Slide analysis frame by one hop.
        if (hop < n) {
            std::move(frame_.begin() + static_cast<long>(hop), frame_.end(), frame_.begin());
            std::copy(hopBuf_.begin(), hopBuf_.end(), frame_.end() - static_cast<long>(hop));
        } else {
            std::copy(hopBuf_.end() - static_cast<long>(n), hopBuf_.end(), frame_.begin());
        }

        const PitchEstimate est = yin_.process(frame_.data());
        const TrackedPitch tp = tracker_.update(est);
        ++frames;

        std::lock_guard lock(stateMutex_);
        state_.pitch = tp;
        state_.overruns = overruns_.load(std::memory_order_relaxed);
        state_.frames = frames;
    }
}

}  // namespace tone
