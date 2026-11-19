#include "ui/terminal_display.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace tone {
namespace {
constexpr int kLines = 5;
constexpr int kBarWidth = 41;  // odd, centre = in tune
const char* kReset = "\033[0m";
const char* kBold = "\033[1m";
const char* kDim = "\033[2m";
}  // namespace

TerminalDisplay::TerminalDisplay(const NoteNamer& namer, std::string header)
    : namer_(namer), header_(std::move(header)) {
    std::printf("\033[?25l");  // hide cursor
}

TerminalDisplay::~TerminalDisplay() {
    std::printf("%s\033[?25h\n", kReset);  // show cursor
    std::fflush(stdout);
}

void TerminalDisplay::render(const EngineState& s, unsigned long xruns) {
    if (!first_) std::printf("\033[%dA", kLines);
    first_ = false;
    const TrackedPitch& p = s.pitch;
    auto line = [](const std::string& text) { std::printf("\033[2K%s\n", text.c_str()); };
    char buf[256];

    line(std::string(kDim) + "  " + header_ + kReset);

    if (p.active) {
        const float c = p.cents;
        const char* color = std::fabs(c) <= 5 ? "\033[32m" : std::fabs(c) <= 15 ? "\033[33m" : "\033[31m";
        std::string concertNote;
        if (namer_.transpose != 0) {
            NoteNamer concert = namer_;
            concert.transpose = 0;
            concertNote = "  (concert " + concert.name(p.note) + ")";
        }
        std::snprintf(buf, sizeof buf, "  %s%s%-5s%s %8.2f Hz%s%s%s", kBold, color, namer_.name(p.note).c_str(), kReset,
                      p.frequency, kDim, concertNote.c_str(), kReset);
        line(buf);

        std::string bar(kBarWidth, '-');
        bar[kBarWidth / 2] = '|';
        const int pos = std::clamp(static_cast<int>(std::lround((c + 50.0f) / 100.0f * (kBarWidth - 1))), 0, kBarWidth - 1);
        std::string needle = bar.substr(0, static_cast<std::size_t>(pos)) + color + "O" + kReset +
                             bar.substr(static_cast<std::size_t>(pos) + 1);
        std::snprintf(buf, sizeof buf, "  -50 [%s] +50   %s%+5.1f c%s", needle.c_str(), color, c, kReset);
        line(buf);
    } else {
        line(std::string("  ") + kDim + "--        (listening...)" + kReset);
        line(std::string("  -50 [") + std::string(kBarWidth, ' ') + "] +50");
    }

    const float db = std::clamp(p.levelDb, -80.0f, 0.0f);
    const int fill = static_cast<int>((db + 80.0f) / 80.0f * 20.0f);
    std::string meter;
    for (int i = 0; i < 20; ++i) meter += i < fill ? "#" : ".";
    std::snprintf(buf, sizeof buf, "  level [%s] %6.1f dB   conf %.2f", meter.c_str(), p.levelDb, p.confidence);
    line(buf);
    std::snprintf(buf, sizeof buf, "  %sxruns %lu   overruns %lu   frames %lu   (Ctrl+C to quit)%s", kDim, xruns,
                  s.overruns, s.frames, kReset);
    line(buf);
    std::fflush(stdout);
}

}  // namespace tone
