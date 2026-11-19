#pragma once
// Synthetic test signal (sine + harmonics + noise), paced at real time.
#include <atomic>
#include <thread>
#include <vector>

#include "audio/audio_source.hpp"

namespace tone {

class SignalSource : public AudioSource {
public:
    SignalSource(float frequency, float sampleRate, float noise = 0.01f, int harmonics = 3);
    ~SignalSource() override { stop(); }
    bool open() override;
    float sampleRate() const override { return rate_; }
    bool start(Callback cb) override;
    void stop() override;
    std::string description() const override;

private:
    float freq_, rate_, noise_;
    int harmonics_;
    std::vector<float> block_;
    std::atomic<bool> running_{false};
    std::thread thread_;
};

}  // namespace tone
