#pragma once
// Frequency <-> MIDI <-> note-name mapping.
#include <string>

namespace tone {

enum class Spelling { Common, Sharps, Flats };

struct NoteInfo {
    int midi = 0;        // nearest concert MIDI note (A4 = 69)
    float exactMidi = 0; // fractional MIDI value
    float cents = 0;     // deviation from nearest note, [-50, 50)
};

class NoteNamer {
public:
    float a4Hz = 440.0f;
    Spelling spelling = Spelling::Common;
    int transpose = 0;   // semitones added for display (Bb instrument = +2)

    float frequencyToMidi(float hz) const;
    float midiToFrequency(float midi) const;
    NoteInfo fromFrequency(float hz) const;

    // Name of a concert MIDI note as shown to the user, e.g. "Bb4"
    // (transposition applied).
    std::string name(int concertMidi, bool withOctave = true) const;
    std::string pitchClassName(int concertMidi) const;
    int octave(int concertMidi) const;
};

bool parseSpelling(const std::string& s, Spelling& out);
// "concert"/"C" -> 0, "Bb" -> 2, "Eb" -> 9, "F" -> 7
bool parseInstrument(const std::string& s, int& transposeOut);

}  // namespace tone
