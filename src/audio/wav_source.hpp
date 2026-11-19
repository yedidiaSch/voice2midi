#pragma once
// Plays a WAV file (PCM16/24/32 or float32, any channel count) at real time.
#include <atomic>
#include <string>
#include <thread>
#include <vector>

#include "audio/audio_source.hpp"

namespace tone {

class WavSource : public AudioSource {
public:
    explicit WavSource(std::string path, bool loop = false) : path_(std::move(path)), loop_(loop) {}
    ~WavSource() override { stop(); }
    bool open() override;
    float sampleRate() const override { return rate_; }
    bool start(Callback cb) override;
    void stop() override;
    bool finished() const override { return finished_; }
    std::string description() const override { return "wav " + path_; }

    const std::vector<float>& samples() const { return mono_; }

private:
    std::string path_;
    bool loop_;
    float rate_ = 0;
    std::vector<float> mono_;
    std::atomic<bool> running_{false}, finished_{false};
    std::thread thread_;
};

}  // namespace tone
