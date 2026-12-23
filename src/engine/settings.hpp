#pragma once
#include <cstdint>

namespace tone {

enum class OutputMode : std::uint8_t { Mpe, Mono };
enum class LegatoMode : std::uint8_t { Retrigger, Glide };

// Mono-mode dynamics destination. ChannelPressure sends 0xD0, others are CC numbers.
constexpr int kDynamicsChannelPressure = -1;

// Parameters that can change on any audio block (real-time safe to apply).
struct RuntimeSettings {
    float a4Hz = 440.0f;
    int transpose = 0;              // semitones added to output notes

    float gateDb = -50.0f;          // below = silence
    float onsetSensitivity = 0.5f;  // 0..1, higher = more re-articulations
    float minNoteMs = 60.0f;
    float gapMs = 40.0f;            // unvoiced gaps shorter than this are bridged
    // Retrigger legato: how readily a pitch movement inside a held note becomes a
    // new note. 0 = loose (vibrato, drift and slides stay one note, carried by pitch
    // bend), 1 = strict (a new note on every clear semitone step).
    float strictness = 0.5f;
    // Automatic tuning reference: learn how far the singer sits from the a4Hz grid
    // and choose note numbers relative to that. Pitch bend is unaffected, so note +
    // bend is still the pitch that was sung.
    bool autoTune = false;

    float velMinDb = -40.0f, velMaxDb = -6.0f, velCurve = 1.0f;
    float dynMinDb = -50.0f, dynMaxDb = -6.0f;

    OutputMode mode = OutputMode::Mpe;
    LegatoMode legato = LegatoMode::Retrigger;
    int mpeBendRange = 48;
    int monoBendRange = 2;
    int monoChannel = 1;            // 1..16
    int dynamicsCC = 11;            // mono mode; kDynamicsChannelPressure for 0xD0

    bool sendBend = true, sendDynamics = true, sendTimbre = true;

    bool operator==(const RuntimeSettings&) const = default;
};

// Parameters that change buffer sizes / latency (require prepare()).
struct Settings {
    float minHz = 70.0f;
    float maxHz = 1500.0f;
    float lookaheadMs = 80.0f;
    // Low-latency Live segmenter: notes open within tens of ms, no lookahead,
    // no added latency (lookaheadMs is ignored). Default is the Studio segmenter.
    bool live = false;
    RuntimeSettings rt;
};

struct InstrumentPreset {
    const char* name;
    float minHz, maxHz;
};

inline constexpr InstrumentPreset kPresets[] = {
    {"Voice", 70.0f, 1500.0f},
    {"Clarinet (Bb)", 130.0f, 2000.0f},
    {"Sax / Low voice", 55.0f, 1200.0f},
    {"Flute / High", 240.0f, 2500.0f},
    {"Wide", 40.0f, 2000.0f},
};

}  // namespace tone
