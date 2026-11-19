#include "audio/wav_source.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <fstream>

namespace tone {
namespace {
std::uint32_t le32(const unsigned char* p) { return p[0] | (p[1] << 8) | (p[2] << 16) | (std::uint32_t(p[3]) << 24); }
std::uint16_t le16(const unsigned char* p) { return static_cast<std::uint16_t>(p[0] | (p[1] << 8)); }
}  // namespace

bool WavSource::open() {
    std::ifstream f(path_, std::ios::binary);
    if (!f) { error_ = "cannot open " + path_; return false; }
    std::vector<unsigned char> d((std::istreambuf_iterator<char>(f)), {});
    if (d.size() < 12 || std::memcmp(d.data(), "RIFF", 4) || std::memcmp(d.data() + 8, "WAVE", 4)) {
        error_ = "not a RIFF/WAVE file";
        return false;
    }
    std::uint16_t fmt = 0, channels = 0, bits = 0;
    const unsigned char* data = nullptr;
    std::size_t dataLen = 0;
    for (std::size_t pos = 12; pos + 8 <= d.size();) {
        const std::uint32_t len = le32(&d[pos + 4]);
        const unsigned char* body = &d[pos + 8];
        const std::size_t avail = std::min<std::size_t>(len, d.size() - pos - 8);
        if (!std::memcmp(&d[pos], "fmt ", 4) && avail >= 16) {
            fmt = le16(body);
            channels = le16(body + 2);
            rate_ = static_cast<float>(le32(body + 4));
            bits = le16(body + 14);
            if (fmt == 0xFFFE && avail >= 26) fmt = le16(body + 24);  // WAVE_FORMAT_EXTENSIBLE
        } else if (!std::memcmp(&d[pos], "data", 4)) {
            data = body;
            dataLen = avail;
        }
        pos += 8 + len + (len & 1);
    }
    if (!data || !channels || rate_ <= 0) { error_ = "missing fmt/data chunk"; return false; }
    if (!((fmt == 1 && (bits == 16 || bits == 24 || bits == 32)) || (fmt == 3 && bits == 32))) {
        error_ = "unsupported WAV encoding (need PCM16/24/32 or float32)";
        return false;
    }
    const std::size_t bps = bits / 8, frames = dataLen / (bps * channels);
    mono_.assign(frames, 0.0f);
    for (std::size_t i = 0; i < frames; ++i) {
        float acc = 0;
        for (std::size_t c = 0; c < channels; ++c) {
            const unsigned char* p = data + (i * channels + c) * bps;
            float v;
            if (fmt == 3) std::memcpy(&v, p, 4);
            else if (bits == 16) v = static_cast<std::int16_t>(le16(p)) / 32768.0f;
            else if (bits == 24) v = static_cast<float>(static_cast<std::int32_t>((std::uint32_t(p[0]) << 8) | (std::uint32_t(p[1]) << 16) | (std::uint32_t(p[2]) << 24)) >> 8) / 8388608.0f;
            else v = static_cast<float>(static_cast<std::int32_t>(le32(p))) / 2147483648.0f;
            acc += v;
        }
        mono_[i] = acc / static_cast<float>(channels);
    }
    return true;
}

bool WavSource::start(Callback cb) {
    running_ = true;
    thread_ = std::thread([this, cb = std::move(cb)] {
        constexpr std::size_t kBlock = 256;
        const auto period = std::chrono::duration<double>(kBlock / static_cast<double>(rate_));
        auto next = std::chrono::steady_clock::now();
        std::size_t pos = 0;
        while (running_) {
            if (pos >= mono_.size()) {
                if (!loop_) break;
                pos = 0;
            }
            const std::size_t n = std::min(kBlock, mono_.size() - pos);
            cb(mono_.data() + pos, n);
            pos += n;
            next += std::chrono::duration_cast<std::chrono::steady_clock::duration>(period);
            std::this_thread::sleep_until(next);
        }
        finished_ = true;
    });
    return true;
}

void WavSource::stop() {
    running_ = false;
    if (thread_.joinable()) thread_.join();
}

}  // namespace tone
