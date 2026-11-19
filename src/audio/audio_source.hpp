#pragma once
// Abstract audio input. Every implementation delivers mono float32 in [-1, 1]
// from its own thread. The callback runs on that (real-time) thread and must
// not block, allocate or lock.
#include <cstddef>
#include <functional>
#include <string>

namespace tone {

class AudioSource {
public:
    using Callback = std::function<void(const float* samples, std::size_t count)>;

    virtual ~AudioSource() = default;
    virtual bool open() = 0;                 // negotiate format, allocate buffers
    virtual float sampleRate() const = 0;    // valid after open()
    virtual bool start(Callback cb) = 0;     // spawns the audio thread
    virtual void stop() = 0;                 // joins the audio thread
    virtual bool finished() const { return false; }  // finite sources (WAV)
    virtual unsigned long xruns() const { return 0; }
    virtual unsigned long errors() const { return 0; }       // device read errors (recovered)
    virtual std::string lastErrorText() const { return {}; }
    virtual bool alive() const { return true; }               // capture thread still running
    virtual std::string description() const = 0;
    const std::string& error() const { return error_; }

protected:
    std::string error_;
};

}  // namespace tone
