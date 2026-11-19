#include "core/note.hpp"

#include <array>
#include <cmath>

namespace tone {
namespace {
constexpr std::array<const char*, 12> kCommon = {"C", "C#", "D", "Eb", "E", "F", "F#", "G", "Ab", "A", "Bb", "B"};
constexpr std::array<const char*, 12> kSharps = {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};
constexpr std::array<const char*, 12> kFlats  = {"C", "Db", "D", "Eb", "E", "F", "Gb", "G", "Ab", "A", "Bb", "B"};

int floorDiv(int a, int b) { return (a >= 0) ? a / b : -((-a + b - 1) / b); }
int positiveMod(int a, int b) { return ((a % b) + b) % b; }
}  // namespace

float NoteNamer::frequencyToMidi(float hz) const { return 69.0f + 12.0f * std::log2(hz / a4Hz); }

float NoteNamer::midiToFrequency(float midi) const { return a4Hz * std::exp2((midi - 69.0f) / 12.0f); }

NoteInfo NoteNamer::fromFrequency(float hz) const {
    NoteInfo n;
    n.exactMidi = frequencyToMidi(hz);
    n.midi = static_cast<int>(std::lround(n.exactMidi));
    n.cents = (n.exactMidi - static_cast<float>(n.midi)) * 100.0f;
    return n;
}

std::string NoteNamer::pitchClassName(int concertMidi) const {
    const int pc = positiveMod(concertMidi + transpose, 12);
    switch (spelling) {
        case Spelling::Sharps: return kSharps[pc];
        case Spelling::Flats: return kFlats[pc];
        default: return kCommon[pc];
    }
}

int NoteNamer::octave(int concertMidi) const { return floorDiv(concertMidi + transpose, 12) - 1; }

std::string NoteNamer::name(int concertMidi, bool withOctave) const {
    std::string s = pitchClassName(concertMidi);
    if (withOctave) s += std::to_string(octave(concertMidi));
    return s;
}

bool parseSpelling(const std::string& s, Spelling& out) {
    if (s == "common") out = Spelling::Common;
    else if (s == "sharps") out = Spelling::Sharps;
    else if (s == "flats") out = Spelling::Flats;
    else return false;
    return true;
}

bool parseInstrument(const std::string& s, int& t) {
    if (s == "concert" || s == "C") t = 0;
    else if (s == "Bb") t = 2;
    else if (s == "Eb") t = 9;
    else if (s == "F") t = 7;
    else return false;
    return true;
}

}  // namespace tone
