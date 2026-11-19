#include "midi/smf_writer.hpp"

#include <cmath>
#include <cstdint>
#include <fstream>

namespace tone {
namespace {
void be32(std::vector<std::uint8_t>& v, std::uint32_t x) {
    for (int s = 24; s >= 0; s -= 8) v.push_back(static_cast<std::uint8_t>(x >> s));
}
void vlq(std::vector<std::uint8_t>& v, std::uint32_t x) {
    std::uint8_t buf[5];
    int n = 0;
    buf[n++] = x & 0x7F;
    while (x >>= 7) buf[n++] = static_cast<std::uint8_t>((x & 0x7F) | 0x80);
    while (n) v.push_back(buf[--n]);
}
}  // namespace

bool writeSmf(const std::string& path, const std::vector<MidiEvent>& events, double sampleRate, std::string* error) {
    constexpr int kPpq = 960;
    constexpr double kTicksPerSecond = kPpq * 2.0;  // 120 BPM
    std::vector<std::uint8_t> trk;
    vlq(trk, 0);  // tempo 500000 us/quarter
    trk.insert(trk.end(), {0xFF, 0x51, 0x03, 0x07, 0xA1, 0x20});
    std::int64_t lastTick = 0;
    for (const auto& e : events) {
        const auto tick = static_cast<std::int64_t>(std::llround(std::max<double>(0, static_cast<double>(e.time)) / sampleRate * kTicksPerSecond));
        vlq(trk, static_cast<std::uint32_t>(std::max<std::int64_t>(0, tick - lastTick)));
        lastTick = std::max(lastTick, tick);
        trk.insert(trk.end(), e.bytes, e.bytes + e.size);
    }
    vlq(trk, 0);
    trk.insert(trk.end(), {0xFF, 0x2F, 0x00});

    std::vector<std::uint8_t> out = {'M', 'T', 'h', 'd'};
    be32(out, 6);
    out.insert(out.end(), {0, 0, 0, 1, kPpq >> 8, kPpq & 0xFF});
    out.insert(out.end(), {'M', 'T', 'r', 'k'});
    be32(out, static_cast<std::uint32_t>(trk.size()));
    out.insert(out.end(), trk.begin(), trk.end());

    std::ofstream f(path, std::ios::binary);
    if (!f) {
        if (error) *error = "cannot write " + path;
        return false;
    }
    f.write(reinterpret_cast<const char*>(out.data()), static_cast<std::streamsize>(out.size()));
    return static_cast<bool>(f);
}

}  // namespace tone
