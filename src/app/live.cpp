// v2m_live: real-time Voice2Midi -> ALSA sequencer MIDI port.
// Sing into the mic and drive any ALSA/RtMidi synth in real time.
//
//   mic / WAV / built-in demo ──▶ Voice2Midi engine ──▶ ALSA seq port "Voice2Midi"
//                                                        └─▶ auto-connect to --to <client>
#include <alsa/asoundlib.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>
#include <numbers>
#include <string>
#include <thread>
#include <vector>

#include "audio/alsa_source.hpp"
#include "audio/wav_source.hpp"
#include "core/note.hpp"
#include "engine/voice_to_midi.hpp"

namespace {
std::atomic<bool> gQuit{false};
void onSignal(int) { gQuit = true; }

// ---------------- ALSA sequencer output ----------------
class SeqOut {
public:
    bool open(const char* clientName) {
        if (snd_seq_open(&seq_, "default", SND_SEQ_OPEN_DUPLEX, 0) < 0) return false;
        snd_seq_set_client_name(seq_, clientName);
        port_ = snd_seq_create_simple_port(seq_, "Voice2Midi out", SND_SEQ_PORT_CAP_READ | SND_SEQ_PORT_CAP_SUBS_READ,
                                           SND_SEQ_PORT_TYPE_MIDI_GENERIC | SND_SEQ_PORT_TYPE_APPLICATION);
        if (port_ < 0) return false;
        if (snd_midi_event_new(256, &parser_) < 0) return false;
        snd_midi_event_no_status(parser_, 1);
        return true;
    }
    ~SeqOut() {
        if (parser_) snd_midi_event_free(parser_);
        if (seq_) snd_seq_close(seq_);
    }
    int client() const { return snd_seq_client_id(seq_); }
    int port() const { return port_; }

    void send(const std::uint8_t* bytes, int size) {
        std::lock_guard lock(mu_);
        snd_seq_event_t ev;
        snd_seq_ev_clear(&ev);
        snd_midi_event_reset_encode(parser_);
        if (snd_midi_event_encode(parser_, bytes, size, &ev) <= 0 || ev.type == SND_SEQ_EVENT_NONE) return;
        snd_seq_ev_set_source(&ev, port_);
        snd_seq_ev_set_subs(&ev);
        snd_seq_ev_set_direct(&ev);
        snd_seq_event_output_direct(seq_, &ev);
        ++sent_;
    }

    // Number of ports currently subscribed to our output.
    int subscribers(std::string* names = nullptr) {
        std::lock_guard lock(mu_);
        snd_seq_query_subscribe_t* q;
        snd_seq_query_subscribe_alloca(&q);
        snd_seq_addr_t root{static_cast<unsigned char>(client()), static_cast<unsigned char>(port_)};
        snd_seq_query_subscribe_set_root(q, &root);
        snd_seq_query_subscribe_set_type(q, SND_SEQ_QUERY_SUBS_READ);
        snd_seq_query_subscribe_set_index(q, 0);
        int n = 0;
        while (snd_seq_query_port_subscribers(seq_, q) >= 0) {
            ++n;
            if (names) {
                const snd_seq_addr_t* a = snd_seq_query_subscribe_get_addr(q);
                snd_seq_client_info_t* ci;
                snd_seq_client_info_alloca(&ci);
                if (snd_seq_get_any_client_info(seq_, a->client, ci) >= 0) {
                    if (!names->empty()) *names += ", ";
                    *names += snd_seq_client_info_get_name(ci);
                }
            }
            snd_seq_query_subscribe_set_index(q, snd_seq_query_subscribe_get_index(q) + 1);
        }
        return n;
    }

    // Fallback routing: if nobody listens yet, connect our output to the first
    // writable port of a client whose name contains `substr` (exactly one link,
    // so the synth never receives duplicated notes).
    int connectTo(const std::string& substr) {
        if (subscribers() > 0) return 0;
        std::lock_guard lock(mu_);
        int made = 0;
        snd_seq_client_info_t* ci;
        snd_seq_port_info_t* pi;
        snd_seq_client_info_alloca(&ci);
        snd_seq_port_info_alloca(&pi);
        snd_seq_client_info_set_client(ci, -1);
        while (snd_seq_query_next_client(seq_, ci) >= 0) {
            const int c = snd_seq_client_info_get_client(ci);
            if (c == client() || std::strstr(snd_seq_client_info_get_name(ci), substr.c_str()) == nullptr) continue;
            snd_seq_port_info_set_client(pi, c);
            snd_seq_port_info_set_port(pi, -1);
            while (snd_seq_query_next_port(seq_, pi) >= 0) {
                const unsigned caps = snd_seq_port_info_get_capability(pi);
                if ((caps & (SND_SEQ_PORT_CAP_WRITE | SND_SEQ_PORT_CAP_SUBS_WRITE)) != (SND_SEQ_PORT_CAP_WRITE | SND_SEQ_PORT_CAP_SUBS_WRITE))
                    continue;
                const int p = snd_seq_port_info_get_port(pi);
                snd_seq_port_subscribe_t* sub;
                snd_seq_port_subscribe_alloca(&sub);
                snd_seq_addr_t s{static_cast<unsigned char>(client()), static_cast<unsigned char>(port_)};
                snd_seq_addr_t d{static_cast<unsigned char>(c), static_cast<unsigned char>(p)};
                snd_seq_port_subscribe_set_sender(sub, &s);
                snd_seq_port_subscribe_set_dest(sub, &d);
                if (snd_seq_get_port_subscription(seq_, sub) == 0) return made;  // already connected
                if (snd_seq_subscribe_port(seq_, sub) == 0) return ++made;
            }
        }
        return made;
    }

    unsigned long sent() const { return sent_.load(); }

private:
    snd_seq_t* seq_ = nullptr;
    snd_midi_event_t* parser_ = nullptr;
    int port_ = -1;
    std::mutex mu_;
    std::atomic<unsigned long> sent_{0};
};

// One logged MIDI message; t = input sample index at which it was emitted.
struct MidiRec {
    std::int64_t t;
    std::uint8_t b[3];
    std::uint8_t n;
};

struct SeqSink : tone::MidiSink {
    SeqOut* out = nullptr;
    std::atomic<unsigned long> notes{0};
    std::vector<MidiRec>* log = nullptr;  // preallocated; never grows on the audio thread
    std::int64_t blockStart = 0;
    void add(const std::uint8_t* b, int size, int offset) override {
        if ((b[0] & 0xF0) == 0x90 && size == 3 && b[2] > 0) notes.fetch_add(1, std::memory_order_relaxed);
        out->send(b, size);
        if (log && log->size() < log->capacity()) {
            MidiRec r{blockStart + offset, {b[0], size > 1 ? b[1] : std::uint8_t{0}, size > 2 ? b[2] : std::uint8_t{0}}, static_cast<std::uint8_t>(size)};
            log->push_back(r);
        }
    }
};

bool writeWavFloat(const std::string& path, const std::vector<float>& x, int sr) {
    FILE* f = std::fopen(path.c_str(), "wb");
    if (!f) return false;
    auto u32 = [&](std::uint32_t v) { std::fwrite(&v, 4, 1, f); };
    auto u16 = [&](std::uint16_t v) { std::fwrite(&v, 2, 1, f); };
    const auto bytes = static_cast<std::uint32_t>(x.size() * sizeof(float));
    std::fwrite("RIFF", 1, 4, f); u32(36 + bytes); std::fwrite("WAVEfmt ", 1, 8, f);
    u32(16); u16(3); u16(1); u32(static_cast<std::uint32_t>(sr)); u32(static_cast<std::uint32_t>(sr) * 4); u16(4); u16(32);
    std::fwrite("data", 1, 4, f); u32(bytes);
    std::fwrite(x.data(), sizeof(float), x.size(), f);
    return std::fclose(f) == 0;
}

// ---------------- automatic input level ----------------
// Learns the noise floor and the singer's level, applies gain so the voice peaks
// around -12 dBFS, and puts the gate ~12 dB above the (gained) noise. Makes the
// mic's volume setting irrelevant. Runs on the capture thread, no allocation.
class AutoLevel {
public:
    void prepare(float sampleRate, std::size_t maxBlock) {
        sr_ = sampleRate;
        buf_.assign(maxBlock, 0.0f);
    }
    // Returns a pointer to the gained samples (valid until the next call).
    const float* process(const float* x, std::size_t n) {
        double e = 0;
        for (std::size_t i = 0; i < n; ++i) e += static_cast<double>(x[i]) * x[i];
        const float lvl = 10.0f * std::log10(static_cast<float>(e / std::max<std::size_t>(n, 1)) + 1e-12f);
        const float dt = static_cast<float>(n) / sr_;
        // Noise floor: falls fast, rises slowly (0.5 dB/s) so singing doesn't drag it up.
        if (lvl < floor_) floor_ += (lvl - floor_) * std::min(1.0f, dt / 0.05f);
        else floor_ = std::min(lvl, floor_ + 0.5f * dt);
        // Voice peak: anything well above the floor; slow decay so it can re-adapt.
        if (lvl > floor_ + 20.0f) peak_ = std::max(peak_, lvl);
        peak_ = std::max(floor_ + 20.0f, peak_ - 0.3f * dt);
        // Gain toward the target, slewed at 10 dB/s.
        const float target = std::clamp(kTargetPeakDb - peak_, 0.0f, kMaxGainDb);
        gainDb_ += std::clamp(target - gainDb_, -10.0f * dt, 10.0f * dt);
        const float g = std::pow(10.0f, gainDb_ / 20.0f);
        const std::size_t m = std::min(n, buf_.size());
        for (std::size_t i = 0; i < m; ++i) buf_[i] = x[i] * g;
        return buf_.data();
    }
    float gainDb() const { return gainDb_; }
    float gateDb() const { return std::clamp(floor_ + gainDb_ + 12.0f, -75.0f, -30.0f); }

private:
    static constexpr float kTargetPeakDb = -12.0f, kMaxGainDb = 40.0f;
    float sr_ = 48000, floor_ = -90.0f, peak_ = -30.0f, gainDb_ = 0.0f;
    std::vector<float> buf_;
};

// ---------------- built-in demo phrase (voice-like tone) ----------------
class DemoSource : public tone::AudioSource {
public:
    explicit DemoSource(float sr, double stallAt = -1) : sr_(sr), stallAt_(stallAt) {}
    ~DemoSource() override { stop(); }
    bool open() override { build(); return true; }
    float sampleRate() const override { return sr_; }
    bool finished() const override { return done_; }
    std::string description() const override { return "built-in demo phrase (" + std::to_string(static_cast<int>(x_.size() / sr_)) + " s)"; }
    bool start(Callback cb) override {
        running_ = true;
        th_ = std::thread([this, cb = std::move(cb)] {
            constexpr std::size_t kBlock = 256;
            auto next = std::chrono::steady_clock::now();
            bool stalledOnce = false;
            for (std::size_t pos = 0; running_ && pos < x_.size(); pos += kBlock) {
                if (!stalledOnce && stallAt_ >= 0 && static_cast<double>(pos) / sr_ >= stallAt_) {
                    stalledOnce = true;  // fault injection: input stops delivering audio
                    std::this_thread::sleep_for(std::chrono::milliseconds(1500));
                    next = std::chrono::steady_clock::now();
                }
                cb(x_.data() + pos, std::min(kBlock, x_.size() - pos));
                next += std::chrono::microseconds(static_cast<long>(kBlock * 1e6 / sr_));
                std::this_thread::sleep_until(next);
            }
            done_ = true;
        });
        return true;
    }
    void stop() override {
        running_ = false;
        if (th_.joinable()) th_.join();
    }

private:
    struct P { double t; float midi, db; };
    void build() {
        std::vector<P> c;
        double t = 0.3;
        auto note = [&](float m, double dur, float db = -12) {  // detached note
            c.push_back({t, m, -120}); c.push_back({t + 0.015, m, db});
            c.push_back({t + dur - 0.03, m, db}); c.push_back({t + dur, m, -120});
            t += dur + 0.08;
        };
        // 1. Detached C-major arpeggio.
        for (float m : {60.f, 64.f, 67.f, 72.f}) note(m, 0.35f);
        t += 0.3;
        // 2. Legato scale down (one breath).
        c.push_back({t, 72, -120}); c.push_back({t + 0.015, 72, -12});
        for (float m : {72.f, 71.f, 69.f, 67.f, 65.f, 64.f, 62.f, 60.f}) {
            c.push_back({t + 0.02, m, -12}); c.push_back({t + 0.28, m, -12}); t += 0.3;
        }
        c.push_back({t, 60, -120});
        t += 0.4;
        // 3. Long A4 with crescendo + growing vibrato (bend + CC7 filter sweep).
        c.push_back({t, 69, -120});
        const double t0 = t;
        for (double u = 0.01; u < 2.5; u += 0.005) {
            const double depth = 0.25 * std::min(1.0, u / 1.2);
            c.push_back({t0 + u, static_cast<float>(69 + depth * std::sin(2 * std::numbers::pi * 5.5 * u)), static_cast<float>(-30 + 24 * std::min(1.0, u / 2.0))});
        }
        t = t0 + 2.5;
        c.push_back({t + 0.02, 69, -120});
        t += 0.4;
        // 4. Tongued repeats on G4.
        for (int i = 0; i < 4; ++i) note(67, 0.18f, -10);
        t += 0.3;
        // 5. Slide up a fourth (scoop into a new note).
        c.push_back({t, 62, -120}); c.push_back({t + 0.015, 62, -12}); c.push_back({t + 0.5, 62, -12});
        c.push_back({t + 0.8, 67, -12}); c.push_back({t + 1.6, 67, -12}); c.push_back({t + 1.63, 67, -120});
        t += 2.0;

        x_.assign(static_cast<std::size_t>(t * sr_), 0.0f);
        double phase = 0;
        std::size_t seg = 0;
        for (std::size_t i = 0; i < x_.size(); ++i) {
            const double ti = static_cast<double>(i) / sr_;
            while (seg + 1 < c.size() && c[seg + 1].t <= ti) ++seg;
            float m = c.back().midi, db = -200;
            if (seg + 1 < c.size() && c[seg].t <= ti) {
                const double u = (ti - c[seg].t) / (c[seg + 1].t - c[seg].t);
                m = static_cast<float>(c[seg].midi + (c[seg + 1].midi - c[seg].midi) * u);
                db = static_cast<float>(c[seg].db + (c[seg + 1].db - c[seg].db) * u);
            }
            phase += 2 * std::numbers::pi * 440.0 * std::exp2((m - 69.0) / 12.0) / sr_;
            double s = 0;
            for (int h = 1; h <= 8; ++h) s += std::sin(phase * h) / (h * h * 0.5 + 0.5);
            x_[i] = static_cast<float>(std::pow(10.0, db / 20.0) * s * 0.5);
        }
    }
    float sr_;
    double stallAt_;
    std::vector<float> x_;
    std::atomic<bool> running_{false}, done_{false};
    std::thread th_;
};

void usage() {
    std::puts(
        "usage: v2m_live [options]\n"
        "  input     --device NAME     ALSA capture device (default \"default\" = your mic)\n"
        "            --wav FILE        play a WAV file in real time instead of the mic\n"
        "            --demo            built-in test phrase (arpeggio, legato, vibrato, repeats, slide)\n"
        "  routing   --to NAME         if no synth connects by itself, link to the first ALSA\n"
        "                              client whose name contains NAME (e.g. \"RtMidi Input Client\")\n"
        "  sound     --preset N        0 Voice, 1 Clarinet, 2 Sax/Low, 3 Flute/High, 4 Wide\n"
        "            --mpe / --mono    output mode (default Mono, for monophonic synths like synthUI)\n"
        "            --glide           legato pitch changes bend the held note instead of new notes\n"
        "                              (smoothest with --mpe: ±48 bend range)\n"
        "            --bend N          mono pitch-bend range in semitones (default 1 = synthUI)\n"
        "            --dyn-cc N        loudness -> CC N (default 7 = synthUI filter cutoff), 0 = off\n"
        "            --transpose N  --gate DB  --sens 0..1  --strict 0..1  --a4 HZ\n"
        "            --auto-tune 0|1     follow your own tuning when naming notes (default 0)\n"
        "            --lookahead MS    decision lookahead (default 40; lower = less delay)\n"
        "            --live            low-latency segmenter (no lookahead; --lookahead is ignored)\n"
        "  timing    --wait-listener  don't start until a synth is connected to our port\n"
        "            --start-delay S   extra seconds to wait after the listener connects\n"
        "  level     --auto-level / --no-auto-level   automatic gain + gate (default: on for the mic)\n"
        "  record    --record-dir DIR  save input.wav, midi.csv and session.json (for analysis)\n"
        "  exit      --seconds N       stop after N seconds\n");
}
}  // namespace

int main(int argc, char** argv) {
    using namespace tone;
    std::string device = "default", wav, to;
    bool demo = false, waitListener = false;
    double seconds = 0, startDelay = 0, stallAt = -1;
    std::string recordDir;
    int autoLevel = -1;  // -1 = default (on for the mic, off for files/demo)
    Settings s;
    s.lookaheadMs = 40;
    s.rt.mode = OutputMode::Mono;
    s.rt.monoBendRange = 1;
    s.rt.dynamicsCC = 7;
    s.rt.sendTimbre = false;
    s.rt.dynMinDb = -45;
    s.rt.dynMaxDb = -10;

    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        auto next = [&]() -> std::string {
            if (i + 1 >= argc) { std::fprintf(stderr, "missing value for %s\n", a.c_str()); std::exit(1); }
            return argv[++i];
        };
        if (a == "-h" || a == "--help") { usage(); return 0; }
        else if (a == "--device") device = next();
        else if (a == "--wav") wav = next();
        else if (a == "--demo") demo = true;
        else if (a == "--to") to = next();
        else if (a == "--preset") {
            const auto& p = kPresets[std::clamp(std::stoi(next()), 0, static_cast<int>(std::size(kPresets)) - 1)];
            s.minHz = p.minHz;
            s.maxHz = p.maxHz;
        } else if (a == "--mpe") { s.rt.mode = OutputMode::Mpe; s.rt.sendTimbre = true; }
        else if (a == "--mono") { s.rt.mode = OutputMode::Mono; }
        else if (a == "--glide") s.rt.legato = LegatoMode::Glide;
        else if (a == "--bend") s.rt.monoBendRange = std::stoi(next());
        else if (a == "--dyn-cc") { const int cc = std::stoi(next()); s.rt.sendDynamics = cc > 0; s.rt.dynamicsCC = cc; }
        else if (a == "--transpose") s.rt.transpose = std::stoi(next());
        else if (a == "--gate") s.rt.gateDb = std::stof(next());
        else if (a == "--sens") s.rt.onsetSensitivity = std::stof(next());
        else if (a == "--strict") s.rt.strictness = std::stof(next());
        else if (a == "--a4") s.rt.a4Hz = std::stof(next());
        else if (a == "--auto-tune") s.rt.autoTune = next() == "1";
        else if (a == "--lookahead") s.lookaheadMs = std::stof(next());
        else if (a == "--live") s.live = true;
        else if (a == "--seconds") seconds = std::stod(next());
        else if (a == "--record-dir") recordDir = next();
        else if (a == "--auto-level") autoLevel = 1;
        else if (a == "--no-auto-level") autoLevel = 0;
        else if (a == "--wait-listener") waitListener = true;
        else if (a == "--test-stall") stallAt = std::stod(next());  // demo only: freeze input at SEC
        else if (a == "--start-delay") startDelay = std::stod(next());
        else { std::fprintf(stderr, "unknown option %s\n", a.c_str()); usage(); return 1; }
    }

    SeqOut seq;
    if (!seq.open("Voice2Midi")) { std::fputs("error: cannot open ALSA sequencer\n", stderr); return 2; }

    std::unique_ptr<AudioSource> src;
    if (demo) src = std::make_unique<DemoSource>(48000.0f, stallAt);
    else if (!wav.empty()) src = std::make_unique<WavSource>(wav);
    else src = std::make_unique<AlsaSource>(device, 48000, 128);
    if (!src->open()) { std::fprintf(stderr, "error: %s\n", src->error().c_str()); return 2; }

    Voice2Midi engine;
    engine.prepare(src->sampleRate(), s);
    SeqSink sink;
    sink.out = &seq;

    std::signal(SIGINT, onSignal);
    std::signal(SIGTERM, onSignal);

    const double latMs = engine.latencySamples() / engine.sampleRate() * 1000.0;
    std::printf("Voice2Midi live  |  MIDI port %d:%d \"Voice2Midi\"  |  input: %s\n", seq.client(), seq.port(), src->description().c_str());
    std::printf("mode %s, bend ±%d, dynamics %s, engine delay %.0f ms%s  (Ctrl+C to stop)\n",
                (std::string(s.rt.mode == OutputMode::Mpe ? "MPE" : "Mono") + (s.rt.legato == LegatoMode::Glide ? " glide" : " retrigger")).c_str(),
                s.rt.mode == OutputMode::Mpe ? s.rt.mpeBendRange : s.rt.monoBendRange,
                !s.rt.sendDynamics ? "off"
                : s.rt.mode == OutputMode::Mpe || s.rt.dynamicsCC == kDynamicsChannelPressure ? "channel pressure"
                : ("CC" + std::to_string(s.rt.dynamicsCC)).c_str(),
                latMs, (autoLevel == 1 || (autoLevel == -1 && !demo && wav.empty())) ? ", auto level" : "");
    std::fflush(stdout);

    if (waitListener) {
        std::printf("waiting for a synth to connect to \"Voice2Midi\"...\n");
        std::fflush(stdout);
        while (!gQuit && seq.subscribers() == 0) {
            if (!to.empty()) seq.connectTo(to);
            std::this_thread::sleep_for(std::chrono::milliseconds(250));
        }
        std::string names;
        seq.subscribers(&names);
        std::printf("[MIDI listeners: %s]\n", names.c_str());
        std::fflush(stdout);
        for (double w = 0; !gQuit && w < startDelay; w += 0.1) std::this_thread::sleep_for(std::chrono::milliseconds(100));
        if (gQuit) return 0;
    }

    // The engine runs on the capture thread (single consumer); MIDI goes out immediately.
    using Clock = std::chrono::steady_clock;
    std::atomic<Clock::rep> lastAudio{Clock::now().time_since_epoch().count()};
    std::atomic<bool> resetEngine{false};
    // Optional session recording (buffers preallocated: 15 min of audio, 1.5M MIDI messages).
    std::vector<float> recIn;
    std::vector<MidiRec> recMidi;
    if (!recordDir.empty()) {
        recIn.reserve(static_cast<std::size_t>(src->sampleRate() * 900));
        recMidi.reserve(1500000);
        sink.log = &recMidi;
    }
    const bool useAutoLevel = autoLevel == 1 || (autoLevel == -1 && !demo && wav.empty());
    AutoLevel level;
    level.prepare(src->sampleRate(), 16384);
    std::atomic<float> shownGain{0}, shownGate{s.rt.gateDb};
    RuntimeSettings liveRt = s.rt;
    std::int64_t processed = 0;
    std::atomic<std::int64_t> t0MonoNs{0};  // steady-clock time of input sample 0
    src->start([&](const float* x, std::size_t n) {
        const auto arrival = Clock::now();
        if (processed == 0)
            t0MonoNs = std::chrono::duration_cast<std::chrono::nanoseconds>(arrival.time_since_epoch()).count() -
                       static_cast<std::int64_t>(static_cast<double>(n) / src->sampleRate() * 1e9);
        if (resetEngine.exchange(false)) engine.reset();  // after a stall: start clean
        sink.blockStart = processed;
        const float* in = x;
        if (useAutoLevel) {
            for (std::size_t off = 0; off < n;) {  // chunk to the preallocated buffer size
                const std::size_t m = std::min<std::size_t>(n - off, 16384);
                in = level.process(x + off, m);
                if (std::fabs(level.gateDb() - liveRt.gateDb) > 1.0f) {
                    liveRt.gateDb = level.gateDb();
                    engine.setRuntime(liveRt);
                }
                sink.blockStart = processed + static_cast<std::int64_t>(off);
                engine.process(in, static_cast<int>(m), sink);
                if (!recordDir.empty() && recIn.size() + m <= recIn.capacity()) recIn.insert(recIn.end(), in, in + m);
                off += m;
            }
            shownGain.store(level.gainDb(), std::memory_order_relaxed);
            shownGate.store(liveRt.gateDb, std::memory_order_relaxed);
        } else {
            engine.process(x, static_cast<int>(n), sink);
            if (!recordDir.empty() && recIn.size() + n <= recIn.capacity()) recIn.insert(recIn.end(), x, x + n);
        }
        processed += static_cast<std::int64_t>(n);
        lastAudio.store(arrival.time_since_epoch().count(), std::memory_order_relaxed);
    });
    bool stalled = false;
    unsigned stalls = 0;
    unsigned long reportedErrors = 0;

    NoteNamer namer;
    namer.a4Hz = s.rt.a4Hz;
    const auto t0 = std::chrono::steady_clock::now();
    auto lastConnect = t0 - std::chrono::seconds(10);
    std::string lastSubs = "-";
    bool tty = isatty(fileno(stdout));
    while (!gQuit && !src->finished()) {
        const auto now = std::chrono::steady_clock::now();
        if (!to.empty() && now - lastConnect > std::chrono::milliseconds(500)) {
            lastConnect = now;
            if (seq.connectTo(to) > 0) std::printf("\n[connected to \"%s\"]\n", to.c_str());
        }
        std::string subs;
        const int nsubs = seq.subscribers(&subs);
        if (subs != lastSubs) {
            std::printf("%s[MIDI listeners: %s]\n", tty ? "\r\033[2K" : "", nsubs ? subs.c_str() : "none yet - start a synth or use aconnect");
            lastSubs = subs;
        }
        // Watchdog: if audio stops arriving, release the sounding note so nothing hangs.
        const auto silentFor = now - Clock::time_point(Clock::duration(lastAudio.load(std::memory_order_relaxed)));
        if (!stalled && silentFor > std::chrono::milliseconds(500)) {
            stalled = true;
            ++stalls;
            if (const int note = engine.currentNote(); note >= 0) {
                const std::uint8_t off[3] = {static_cast<std::uint8_t>(0x80 | (s.rt.mode == OutputMode::Mono ? s.rt.monoChannel - 1 : 0)),
                                             static_cast<std::uint8_t>(note), 0};
                seq.send(off, 3);
            }
            resetEngine = true;
            std::printf("%s[warning] no audio from the input for %.1f s%s%s - released the current note\n", tty ? "\r\033[2K" : "",
                        std::chrono::duration<double>(silentFor).count(), src->alive() ? "" : " (capture thread stopped)",
                        src->lastErrorText().empty() ? "" : (", last error: " + src->lastErrorText()).c_str());
        } else if (stalled && silentFor < std::chrono::milliseconds(100)) {
            stalled = false;
            std::printf("%s[info] audio input resumed\n", tty ? "\r\033[2K" : "");
        }
        if (src->errors() != reportedErrors) {
            reportedErrors = src->errors();
            std::printf("%s[info] input read error recovered (%lu so far, last: %s)\n", tty ? "\r\033[2K" : "", reportedErrors,
                        src->lastErrorText().c_str());
        }
        if (tty) {
            const int note = engine.currentNote();
            const float m = engine.currentMidi();
            const float lvl = engine.currentLevelDb();
            char bar[21];
            const int fill = std::clamp(static_cast<int>((lvl + 70.0f) / 70.0f * 20.0f), 0, 20);
            for (int i = 0; i < 20; ++i) bar[i] = i < fill ? '#' : '.';
            bar[20] = 0;
            char gain[48] = "";
            if (useAutoLevel)
                std::snprintf(gain, sizeof gain, "  gain %+3.0f gate %3.0f", static_cast<double>(shownGain.load()),
                              static_cast<double>(shownGate.load()));
            std::printf("\r\033[2K  out %-4s  in %7.1f Hz  [%s] %5.1f dB%s  notes %lu",
                        note >= 0 ? namer.name(note).c_str() : "--", m > 0 ? namer.midiToFrequency(m) : 0.0, bar, lvl, gain,
                        sink.notes.load());
            std::fflush(stdout);
        }
        if (seconds > 0 && std::chrono::duration<double>(now - t0).count() > seconds) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    src->stop();
    // Release anything still sounding (explicit Note Off: some synths ignore CC123).
    if (const int note = engine.currentNote(); note >= 0) {
        const std::uint8_t off[3] = {static_cast<std::uint8_t>(0x80 | (s.rt.mode == OutputMode::Mono ? s.rt.monoChannel - 1 : 0)),
                                     static_cast<std::uint8_t>(note), 0};
        seq.send(off, 3);
        if (!recordDir.empty()) recMidi.push_back(MidiRec{processed, {off[0], off[1], off[2]}, 3});
    }
    for (int ch = 0; ch < 16; ++ch) {
        const std::uint8_t allOff[3] = {static_cast<std::uint8_t>(0xB0 | ch), 123, 0};
        seq.send(allOff, 3);
    }
    std::printf("\nsummary: notes %lu, MIDI messages %lu, listeners: %s\n", sink.notes.load(), seq.sent(), lastSubs.empty() ? "none" : lastSubs.c_str());

    if (!recordDir.empty()) {
        const int sr = static_cast<int>(src->sampleRate());
        const bool okWav = writeWavFloat(recordDir + "/input.wav", recIn, sr);
        FILE* m = std::fopen((recordDir + "/midi.csv").c_str(), "w");
        if (m) {
            std::fprintf(m, "t_samples,b0,b1,b2\n");
            for (const auto& r : recMidi) std::fprintf(m, "%lld,%d,%d,%d\n", static_cast<long long>(r.t), r.b[0], r.b[1], r.b[2]);
            std::fclose(m);
        }
        FILE* j = std::fopen((recordDir + "/session.json").c_str(), "w");
        if (j) {
            std::fprintf(j,
                         "{\n  \"sample_rate\": %d,\n  \"latency_samples\": %d,\n  \"t0_mono_ns\": %lld,\n  \"input_samples\": %lld,\n"
                         "  \"midi_messages\": %zu,\n  \"input_errors\": %lu,\n  \"stalls\": %u,\n  \"mode\": \"%s\",\n"
                         "  \"legato\": \"%s\",\n  \"bend_range\": %d,\n  \"gate_db\": %.1f,\n  \"a4\": %.2f,\n  \"auto_level\": %s,\n  \"gain_db\": %.1f\n}\n",
                         sr, engine.latencySamples(), static_cast<long long>(t0MonoNs.load()), static_cast<long long>(processed),
                         recMidi.size(), src->errors(), stalls, s.rt.mode == OutputMode::Mpe ? "mpe" : "mono",
                         s.rt.legato == LegatoMode::Glide ? "glide" : "retrigger",
                         s.rt.mode == OutputMode::Mpe ? s.rt.mpeBendRange : s.rt.monoBendRange,
                         useAutoLevel ? liveRt.gateDb : s.rt.gateDb, s.rt.a4Hz, useAutoLevel ? "true" : "false",
                         useAutoLevel ? level.gainDb() : 0.0f);
            std::fclose(j);
        }
        std::printf("recorded session to %s (%s)\n", recordDir.c_str(), okWav && m && j ? "ok" : "WRITE ERROR");
    }
    return 0;
}
