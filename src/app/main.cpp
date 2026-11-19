// toneDetector: real-time monophonic pitch detection -> note name on screen.
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <thread>

#include "app/engine.hpp"
#include "audio/signal_source.hpp"
#include "audio/wav_source.hpp"
#include "core/note.hpp"
#include "ui/terminal_display.hpp"
#ifdef TONE_HAVE_ALSA
#include "audio/alsa_source.hpp"
#endif

namespace {
std::atomic<bool> gQuit{false};
void onSignal(int) { gQuit = true; }

void usage() {
    std::puts(
        "usage: tone_detector [options]\n"
        "  input:   --device NAME     ALSA capture device (default: \"default\")\n"
        "           --wav FILE        analyse a WAV file in real time\n"
        "           --sine HZ         synthetic test tone\n"
        "  audio:   --rate HZ         sample rate (default 48000)\n"
        "  music:   --a4 HZ           reference pitch (default 440)\n"
        "           --spelling S      common | sharps | flats (default common)\n"
        "           --instrument I    concert | Bb | Eb | F (default concert)\n"
        "  dsp:     --min HZ --max HZ detection range (default 50..2000)\n"
        "           --window N        YIN window (default 2048)\n"
        "           --hop N           analysis hop (default 512)\n"
        "           --threshold T     YIN threshold (default 0.15)");
}
}  // namespace

int main(int argc, char** argv) {
    using namespace tone;
    std::string device = "default", wav;
    float sine = 0, rate = 48000;
    NoteNamer namer;
    EngineConfig cfg;

    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        auto next = [&]() -> std::string {
            if (i + 1 >= argc) { std::fprintf(stderr, "missing value for %s\n", a.c_str()); std::exit(1); }
            return argv[++i];
        };
        if (a == "-h" || a == "--help") { usage(); return 0; }
        else if (a == "--device") device = next();
        else if (a == "--wav") wav = next();
        else if (a == "--sine") sine = std::stof(next());
        else if (a == "--rate") rate = std::stof(next());
        else if (a == "--a4") namer.a4Hz = std::stof(next());
        else if (a == "--min") cfg.yin.minHz = std::stof(next());
        else if (a == "--max") cfg.yin.maxHz = std::stof(next());
        else if (a == "--window") cfg.yin.window = std::stoul(next());
        else if (a == "--hop") cfg.hop = std::stoul(next());
        else if (a == "--threshold") cfg.yin.threshold = std::stof(next());
        else if (a == "--spelling") { if (!parseSpelling(next(), namer.spelling)) { usage(); return 1; } }
        else if (a == "--instrument") { if (!parseInstrument(next(), namer.transpose)) { usage(); return 1; } }
        else { std::fprintf(stderr, "unknown option %s\n", a.c_str()); usage(); return 1; }
    }

    std::unique_ptr<AudioSource> source;
    if (!wav.empty()) source = std::make_unique<WavSource>(wav);
    else if (sine > 0) source = std::make_unique<SignalSource>(sine, rate);
    else {
#ifdef TONE_HAVE_ALSA
        source = std::make_unique<AlsaSource>(device, static_cast<unsigned>(rate));
#else
        std::fputs("built without ALSA: use --wav or --sine\n", stderr);
        return 2;
#endif
    }
    if (!source->open()) {
        std::fprintf(stderr, "error: %s\n", source->error().c_str());
        if (wav.empty() && sine <= 0) std::fputs("hint: list devices with `arecord -l`, try --device hw:0\n", stderr);
        return 2;
    }

    cfg.yin.sampleRate = source->sampleRate();
    cfg.tracker.hopSeconds = static_cast<float>(cfg.hop) / cfg.yin.sampleRate;
    cfg.tracker.a4Hz = namer.a4Hz;
    Engine engine(cfg);

    std::signal(SIGINT, onSignal);
    std::signal(SIGTERM, onSignal);

    engine.start();
    source->start([&engine](const float* s, std::size_t n) { engine.push(s, n); });

    {
        TerminalDisplay display(namer, source->description());
        while (!gQuit && !source->finished()) {
            display.render(engine.latest(), source->xruns());
            std::this_thread::sleep_for(std::chrono::milliseconds(33));
        }
        display.render(engine.latest(), source->xruns());
    }
    source->stop();
    engine.stop();
    return 0;
}
