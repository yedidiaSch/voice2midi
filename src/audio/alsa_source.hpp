#pragma once
// Linux microphone capture through ALSA (works with PulseAudio/PipeWire via
// the "default" device).
#include <atomic>
#include <string>
#include <thread>
#include <vector>

#include "audio/audio_source.hpp"

typedef struct _snd_pcm snd_pcm_t;

namespace tone {

class AlsaSource : public AudioSource {
public:
    AlsaSource(std::string device, unsigned rate, unsigned periodFrames = 256)
        : device_(std::move(device)), requestedRate_(rate), period_(periodFrames) {}
    ~AlsaSource() override;
    bool open() override;
    float sampleRate() const override { return static_cast<float>(rate_); }
    bool start(Callback cb) override;
    void stop() override;
    unsigned long xruns() const override { return xruns_.load(std::memory_order_relaxed); }
    std::string description() const override;

private:
    void run(const Callback& cb);

    std::string device_;
    unsigned requestedRate_, rate_ = 0, channels_ = 1;
    unsigned long period_;
    bool isFloat_ = true;
    snd_pcm_t* pcm_ = nullptr;
    std::vector<float> rawF_, mono_;
    std::vector<short> rawS_;
    std::atomic<bool> running_{false};
    std::atomic<unsigned long> xruns_{0};
    std::thread thread_;
};

}  // namespace tone
