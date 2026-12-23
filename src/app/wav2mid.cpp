// Offline: WAV -> MIDI file (+ optional per-frame feature CSV). Applies the
// same latency compensation a DAW would, so MIDI lines up with the audio.
#include <algorithm>
#include <cmath>
#include <iterator>
#include <cstdio>
#include <string>
#include <vector>

#include "audio/wav_source.hpp"
#include "core/note.hpp"
#include "dsp/feature_analyzer.hpp"
#include "engine/voice_to_midi.hpp"
#include "midi/smf_writer.hpp"

namespace {
struct CollectSink : tone::MidiSink {
    std::int64_t blockStart = 0;
    std::vector<tone::MidiEvent> events;
    void add(const std::uint8_t* b, int size, int offset) override {
        tone::MidiEvent e;
        e.time = blockStart + offset;
        for (int i = 0; i < size; ++i) e.bytes[i] = b[i];
        e.size = static_cast<std::uint8_t>(size);
        events.push_back(e);
    }
};

void usage() {
    std::puts(
        "usage: wav2mid input.wav output.mid [options]\n"
        "  --preset N        0 Voice, 1 Clarinet, 2 Sax/Low, 3 Flute/High, 4 Wide\n"
        "  --mode mpe|mono   (default mpe)\n"
        "  --legato retrigger|glide\n"
        "  --gate DB  --sens 0..1  --min-note MS  --gap MS  --transpose N  --a4 HZ\n"
        "  --strict 0..1     note strictness: 0 loose (one note, bend) .. 1 strict\n"
        "  --auto-tune 0|1   follow the singer's tuning when naming notes (default 0)\n"
        "  --lookahead MS    segmenter lookahead (changes latency, default 80)\n"
        "  --min-hz HZ  --max-hz HZ   pitch range (after --preset)\n"
        "  --live            low-latency Live segmenter; MIDI times show its real delay\n"
        "  --csv FILE        dump per-frame features\n"
        "  --notes FILE      write notes as CSV: onset_s,offset_s,note,velocity\n"
        "  --quiet           do not print the note list\n"
        "  --block N         processing block size (default 512)");
}
}  // namespace

int main(int argc, char** argv) {
    using namespace tone;
    if (argc < 3) { usage(); return 1; }
    const std::string inPath = argv[1], outPath = argv[2];
    std::string csvPath, notesPath;
    bool quiet = false;
    Settings s;
    int block = 512;
    for (int i = 3; i < argc; ++i) {
        const std::string a = argv[i];
        auto next = [&] { return i + 1 < argc ? std::string(argv[++i]) : std::string(); };
        if (a == "--preset") {
            const auto& p = kPresets[std::clamp(std::stoi(next()), 0, static_cast<int>(std::size(kPresets)) - 1)];
            s.minHz = p.minHz;
            s.maxHz = p.maxHz;
        } else if (a == "--mode") s.rt.mode = next() == "mono" ? OutputMode::Mono : OutputMode::Mpe;
        else if (a == "--legato") s.rt.legato = next() == "glide" ? LegatoMode::Glide : LegatoMode::Retrigger;
        else if (a == "--gate") s.rt.gateDb = std::stof(next());
        else if (a == "--sens") s.rt.onsetSensitivity = std::stof(next());
        else if (a == "--min-note") s.rt.minNoteMs = std::stof(next());
        else if (a == "--transpose") s.rt.transpose = std::stoi(next());
        else if (a == "--a4") s.rt.a4Hz = std::stof(next());
        else if (a == "--gap") s.rt.gapMs = std::stof(next());
        else if (a == "--strict") s.rt.strictness = std::stof(next());
        else if (a == "--auto-tune") s.rt.autoTune = next() == "1";
        else if (a == "--lookahead") s.lookaheadMs = std::stof(next());
        else if (a == "--min-hz") s.minHz = std::stof(next());
        else if (a == "--max-hz") s.maxHz = std::stof(next());
        else if (a == "--notes") notesPath = next();
        else if (a == "--quiet") quiet = true;
        else if (a == "--live") s.live = true;
        else if (a == "--csv") csvPath = next();
        else if (a == "--block") block = std::max(1, std::stoi(next()));
        else { usage(); return 1; }
    }

    WavSource wav(inPath);
    if (!wav.open()) { std::fprintf(stderr, "error: %s\n", wav.error().c_str()); return 2; }
    const auto& x = wav.samples();
    const double sr = wav.sampleRate();

    Voice2Midi engine;
    engine.prepare(sr, s);
    const int L = engine.latencySamples();

    // Feed audio plus L samples of silence so the tail is decided.
    std::vector<float> padded(x);
    padded.resize(x.size() + static_cast<std::size_t>(L) + static_cast<std::size_t>(block), 0.0f);
    CollectSink sink;
    for (std::size_t pos = 0; pos < padded.size(); pos += static_cast<std::size_t>(block)) {
        const int n = static_cast<int>(std::min<std::size_t>(static_cast<std::size_t>(block), padded.size() - pos));
        sink.blockStart = static_cast<std::int64_t>(pos);
        engine.process(padded.data() + pos, n, sink);
    }
    for (auto& e : sink.events) e.time = std::max<std::int64_t>(0, e.time - L);  // PDC

    std::string err;
    if (!writeSmf(outPath, sink.events, sr, &err)) { std::fprintf(stderr, "error: %s\n", err.c_str()); return 2; }

    // Human-readable note list.
    NoteNamer namer;
    namer.a4Hz = s.rt.a4Hz;
    // Notes are paired by (channel, note number): MPE puts each note on its own channel.
    struct Open { int ch; int note; std::int64_t t; int vel; };
    std::vector<Open> open;
    FILE* nf = nullptr;
    if (!notesPath.empty()) {
        nf = std::fopen(notesPath.c_str(), "w");
        if (!nf) { std::fprintf(stderr, "cannot write %s\n", notesPath.c_str()); return 2; }
        std::fprintf(nf, "onset_s,offset_s,note,velocity\n");
    }
    int notes = 0;
    if (!quiet) std::printf("%-9s %-6s %-5s %s\n", "start(s)", "note", "vel", "dur(ms)");
    for (const auto& e : sink.events) {
        const int st = e.bytes[0] & 0xF0, ch = e.bytes[0] & 0x0F;
        if (st == 0x90 && e.bytes[2] > 0) open.push_back({ch, e.bytes[1], e.time, e.bytes[2]});
        else if (st == 0x80 || (st == 0x90 && e.bytes[2] == 0)) {
            for (auto it = open.begin(); it != open.end(); ++it) {
                if (it->ch != ch || it->note != e.bytes[1]) continue;
                if (!quiet)
                    std::printf("%-9.3f %-6s %-5d %.0f\n", static_cast<double>(it->t) / sr, namer.name(it->note).c_str(),
                                it->vel, static_cast<double>(e.time - it->t) / sr * 1000.0);
                if (nf)
                    std::fprintf(nf, "%.6f,%.6f,%d,%d\n", static_cast<double>(it->t) / sr, static_cast<double>(e.time) / sr,
                                 it->note, it->vel);
                ++notes;
                open.erase(it);
                break;
            }
        }
    }
    if (nf) std::fclose(nf);
    std::printf("\n%d notes, %zu MIDI events, latency %d samples (%.1f ms), wrote %s\n", notes, sink.events.size(), L,
                L / sr * 1000.0, outPath.c_str());

    if (!csvPath.empty()) {
        FeatureAnalyzer fa;
        AnalyzerConfig ac;
        ac.sampleRate = sr;
        ac.minHz = s.minHz;
        ac.maxHz = s.maxHz;
        fa.prepare(ac);
        FILE* f = std::fopen(csvPath.c_str(), "w");
        if (!f) { std::fprintf(stderr, "cannot write %s\n", csvPath.c_str()); return 2; }
        std::fprintf(f, "time_s,f0,midi,confidence,voiced,level_db,centroid_hz,flux\n");
        FeatureFrame fr;
        std::size_t pos = 0;
        while (pos < x.size()) {
            const int m = static_cast<int>(std::min<std::size_t>(static_cast<std::size_t>(fa.samplesUntilHop()), x.size() - pos));
            if (fa.push(x.data() + pos, m, fr))
                std::fprintf(f, "%.5f,%.3f,%.3f,%.3f,%d,%.2f,%.1f,%.4f\n", static_cast<double>(fr.time) / sr, fr.f0,
                             fr.f0 > 0 ? 69.0 + 12.0 * std::log2(fr.f0 / s.rt.a4Hz) : 0.0, fr.confidence, fr.voiced ? 1 : 0,
                             fr.levelDb, fr.centroidHz, fr.flux);
            pos += static_cast<std::size_t>(m);
        }
        std::fclose(f);
    }
    return 0;
}
