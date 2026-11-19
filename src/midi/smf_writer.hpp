#pragma once
// Minimal Standard MIDI File (format 0) writer for offline rendering.
#include <string>
#include <vector>

#include "midi/midi_event.hpp"

namespace tone {

// Events must be sorted by time (samples). Writes 120 BPM, 960 PPQ.
bool writeSmf(const std::string& path, const std::vector<MidiEvent>& events, double sampleRate, std::string* error = nullptr);

}  // namespace tone
