#pragma once
// Abstract expression events -> MIDI 1.0 bytes, in MPE (lower zone) or Mono mode.
#include <array>
#include <cstdint>

#include "engine/settings.hpp"
#include "midi/expr_event.hpp"
#include "midi/midi_event.hpp"

namespace tone {

class ExpressionMapper {
public:
    void reset();
    void setRuntime(const RuntimeSettings& rt) { rt_ = rt; }
    const RuntimeSettings& runtime() const { return rt_; }

    void sendSetup(std::int64_t time, MidiEventQueue& q);  // MCM / bend-range RPNs
    void map(const ExprEvent& e, MidiEventQueue& q);
    void allNotesOff(std::int64_t time, MidiEventQueue& q);

private:
    struct ChannelState {
        int note = -1;
        int bend = -1, pressure = -1, timbre = -1;  // last sent values
    };

    int bendRange() const { return rt_.mode == OutputMode::Mpe ? rt_.mpeBendRange : rt_.monoBendRange; }
    int allocateChannel();  // 0-based
    void send(MidiEventQueue& q, std::int64_t t, std::uint8_t a, std::uint8_t b, std::uint8_t c, int size = 3);
    void sendBend(MidiEventQueue& q, std::int64_t t, int ch, float semis, bool force);
    void sendPressure(MidiEventQueue& q, std::int64_t t, int ch, float v, bool force);
    void sendTimbre(MidiEventQueue& q, std::int64_t t, int ch, float v, bool force);
    void rpn(MidiEventQueue& q, std::int64_t t, int ch, int param, int msb, int lsb);

    RuntimeSettings rt_;
    std::array<ChannelState, 16> ch_{};
    int activeChannel_ = -1;   // channel of the note that receives expression
    int lastMember_ = 15;      // MPE round-robin cursor (0-based, members 1..15)
};

}  // namespace tone
