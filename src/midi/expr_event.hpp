#pragma once
#include <cstdint>

namespace tone {

// Abstract musical events produced by the segmenter (no MIDI channels yet).
struct ExprEvent {
    enum class Type : std::uint8_t { NoteOn, NoteOff, Bend, Pressure, Timbre };
    std::int64_t time = 0;
    Type type = Type::Bend;
    int note = 0;          // output MIDI note (NoteOn/NoteOff)
    float velocity = 0;    // 0..1 (NoteOn)
    float bend = 0;        // semitones relative to the sounding note
    float pressure = 0;    // 0..1
    float timbre = 0;      // 0..1
};

}  // namespace tone
