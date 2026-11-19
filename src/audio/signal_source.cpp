#include "audio/signal_source.hpp"

#include <chrono>
#include <cmath>
#include <numbers>
#include <random>
#include <sstream>

namespace tone {

SignalSource::SignalSource(float frequency, float sampleRate, float noise, int harmonics)
    : freq_(frequency), rate_(sampleRate), noise_(noise), harmonics_(harmonics) {}

bool SignalSource::open() {
    block_.assign(256, 0.0f);
    return true;
}

bool SignalSource::start(Callback cb) {
    running_ = true;
    thread_ = std::thread([this, cb = std::move(cb)] {
        std::mt19937 rng(1234);
        std::normal_distribution<float> gauss(0.0f, noise_);
        double phase = 0;
        const double inc = 2.0 * std::numbers::pi * freq_ / rate_;
        const auto period = std::chrono::duration<double>(block_.size() / static_cast<double>(rate_));
        auto next = std::chrono::steady_clock::now();
        while (running_) {
            for (auto& s : block_) {
                float v = 0;
                for (int h = 1; h <= harmonics_; ++h) v += std::sin(phase * h) / static_cast<float>(h);
                s = 0.4f * v + gauss(rng);
                phase += inc;
            }
            cb(block_.data(), block_.size());
            next += std::chrono::duration_cast<std::chrono::steady_clock::duration>(period);
            std::this_thread::sleep_until(next);
        }
    });
    return true;
}

void SignalSource::stop() {
    running_ = false;
    if (thread_.joinable()) thread_.join();
}

std::string SignalSource::description() const {
    std::ostringstream os;
    os << "sine " << freq_ << " Hz @ " << rate_ << " Hz";
    return os.str();
}

}  // namespace tone
