#include "audio/alsa_source.hpp"

#include <alsa/asoundlib.h>
#include <pthread.h>

#include <chrono>
#include <sstream>

namespace tone {

AlsaSource::~AlsaSource() {
    stop();
    if (pcm_) snd_pcm_close(pcm_);
}

bool AlsaSource::open() {
    auto fail = [this](const char* what, int err) {
        error_ = std::string(what) + ": " + snd_strerror(err);
        if (pcm_) { snd_pcm_close(pcm_); pcm_ = nullptr; }
        return false;
    };
    int err = snd_pcm_open(&pcm_, device_.c_str(), SND_PCM_STREAM_CAPTURE, 0);
    if (err < 0) { pcm_ = nullptr; return fail(("cannot open device '" + device_ + "'").c_str(), err); }

    snd_pcm_hw_params_t* hw;
    snd_pcm_hw_params_alloca(&hw);
    if ((err = snd_pcm_hw_params_any(pcm_, hw)) < 0) return fail("hw_params_any", err);
    if ((err = snd_pcm_hw_params_set_access(pcm_, hw, SND_PCM_ACCESS_RW_INTERLEAVED)) < 0) return fail("set_access", err);
    if (snd_pcm_hw_params_set_format(pcm_, hw, SND_PCM_FORMAT_FLOAT_LE) == 0) isFloat_ = true;
    else if ((err = snd_pcm_hw_params_set_format(pcm_, hw, SND_PCM_FORMAT_S16_LE)) == 0) isFloat_ = false;
    else return fail("no supported sample format (float/s16)", err);

    channels_ = 1;
    if ((err = snd_pcm_hw_params_set_channels_near(pcm_, hw, &channels_)) < 0) return fail("set_channels", err);
    rate_ = requestedRate_;
    if ((err = snd_pcm_hw_params_set_rate_near(pcm_, hw, &rate_, nullptr)) < 0) return fail("set_rate", err);
    snd_pcm_uframes_t period = period_;
    if ((err = snd_pcm_hw_params_set_period_size_near(pcm_, hw, &period, nullptr)) < 0) return fail("set_period", err);
    snd_pcm_uframes_t buffer = period * 4;
    if ((err = snd_pcm_hw_params_set_buffer_size_near(pcm_, hw, &buffer)) < 0) return fail("set_buffer", err);
    if ((err = snd_pcm_hw_params(pcm_, hw)) < 0) return fail("hw_params", err);
    period_ = period;

    // All allocation happens here, never on the audio thread.
    rawF_.assign(period_ * channels_, 0.0f);
    rawS_.assign(period_ * channels_, 0);
    mono_.assign(period_, 0.0f);
    return true;
}

bool AlsaSource::start(Callback cb) {
    if (!pcm_) { error_ = "not open"; return false; }
    running_ = true;
    alive_ = true;
    thread_ = std::thread([this, cb = std::move(cb)] {
        // Best effort real-time priority (needs rtprio limits / CAP_SYS_NICE).
        sched_param sp{};
        sp.sched_priority = 70;
        pthread_setschedparam(pthread_self(), SCHED_FIFO, &sp);
        run(cb);
    });
    return true;
}

void AlsaSource::run(const Callback& cb) {
    snd_pcm_prepare(pcm_);
    snd_pcm_start(pcm_);
    int consecutiveFailures = 0;
    while (running_.load(std::memory_order_relaxed)) {
        snd_pcm_sframes_t n = isFloat_ ? snd_pcm_readi(pcm_, rawF_.data(), period_)
                                       : snd_pcm_readi(pcm_, rawS_.data(), period_);
        if (n == 0) continue;
        if (n < 0) {
            // Never let the capture thread die silently: record, recover, retry.
            errors_.fetch_add(1, std::memory_order_relaxed);
            lastError_.store(static_cast<int>(n), std::memory_order_relaxed);
            if (n == -EPIPE) xruns_.fetch_add(1, std::memory_order_relaxed);
            if (snd_pcm_recover(pcm_, static_cast<int>(n), 1) >= 0) {
                snd_pcm_start(pcm_);
                continue;
            }
            ++consecutiveFailures;
            snd_pcm_drop(pcm_);
            snd_pcm_prepare(pcm_);
            snd_pcm_start(pcm_);
            if (consecutiveFailures >= 20) {  // device is gone or wedged: reopen it
                snd_pcm_close(pcm_);
                pcm_ = nullptr;
                while (running_.load(std::memory_order_relaxed) && !reopen())
                    std::this_thread::sleep_for(std::chrono::milliseconds(500));
                if (!pcm_) break;
                reopens_.fetch_add(1, std::memory_order_relaxed);
                snd_pcm_prepare(pcm_);
                snd_pcm_start(pcm_);
                consecutiveFailures = 0;
            } else {
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
            continue;
        }
        consecutiveFailures = 0;
        const float inv = 1.0f / static_cast<float>(channels_);
        for (snd_pcm_sframes_t i = 0; i < n; ++i) {
            float acc = 0;
            for (unsigned c = 0; c < channels_; ++c) {
                const std::size_t k = static_cast<std::size_t>(i) * channels_ + c;
                acc += isFloat_ ? rawF_[k] : rawS_[k] / 32768.0f;
            }
            mono_[static_cast<std::size_t>(i)] = acc * inv;
        }
        cb(mono_.data(), static_cast<std::size_t>(n));
    }
    alive_ = false;
}

bool AlsaSource::reopen() {
    const auto savedRate = rate_;
    requestedRate_ = savedRate;  // keep the engine's sample rate
    if (!open()) return false;
    if (rate_ != savedRate) {    // cannot change rate under a running engine
        snd_pcm_close(pcm_);
        pcm_ = nullptr;
        rate_ = savedRate;
        return false;
    }
    return true;
}

std::string AlsaSource::lastErrorText() const {
    const int e = lastError_.load(std::memory_order_relaxed);
    return e ? snd_strerror(e) : "";
}

void AlsaSource::stop() {
    running_ = false;
    if (thread_.joinable()) thread_.join();
    if (pcm_) snd_pcm_drop(pcm_);
}

std::string AlsaSource::description() const {
    std::ostringstream os;
    os << "ALSA '" << device_ << "' " << rate_ << " Hz, " << channels_ << " ch, "
       << (isFloat_ ? "f32" : "s16") << ", period " << period_;
    return os.str();
}

}  // namespace tone
