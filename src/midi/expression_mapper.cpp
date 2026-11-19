#include "midi/expression_mapper.hpp"

#include <algorithm>
#include <cmath>

namespace tone {

void ExpressionMapper::reset() {
    ch_ = {};
    activeChannel_ = -1;
    lastMember_ = 15;
}

void ExpressionMapper::send(MidiEventQueue& q, std::int64_t t, std::uint8_t a, std::uint8_t b, std::uint8_t c, int size) {
    MidiEvent e;
    e.time = t;
    e.bytes[0] = a;
    e.bytes[1] = b;
    e.bytes[2] = c;
    e.size = static_cast<std::uint8_t>(size);
    q.push(e);
}

void ExpressionMapper::rpn(MidiEventQueue& q, std::int64_t t, int ch, int param, int msb, int lsb) {
    const auto st = static_cast<std::uint8_t>(0xB0 | ch);
    send(q, t, st, 101, 0);
    send(q, t, st, 100, static_cast<std::uint8_t>(param));
    send(q, t, st, 6, static_cast<std::uint8_t>(msb));
    send(q, t, st, 38, static_cast<std::uint8_t>(lsb));
    send(q, t, st, 101, 127);  // RPN null
    send(q, t, st, 100, 127);
}

void ExpressionMapper::sendSetup(std::int64_t t, MidiEventQueue& q) {
    if (rt_.mode == OutputMode::Mpe) {
        rpn(q, t, 0, 6, 15, 0);                       // MCM: lower zone, 15 member channels
        rpn(q, t, 0, 0, 2, 0);                        // master channel bend range ±2
        for (int c = 1; c < 16; ++c) rpn(q, t, c, 0, std::clamp(rt_.mpeBendRange, 1, 96), 0);
    } else {
        rpn(q, t, std::clamp(rt_.monoChannel, 1, 16) - 1, 0, std::clamp(rt_.monoBendRange, 1, 96), 0);
    }
}

int ExpressionMapper::allocateChannel() {
    if (rt_.mode == OutputMode::Mono) return std::clamp(rt_.monoChannel, 1, 16) - 1;
    // Round-robin over member channels, preferring free ones.
    for (int i = 0; i < 15; ++i) {
        lastMember_ = lastMember_ % 15 + 1;  // 1..15
        if (ch_[static_cast<std::size_t>(lastMember_)].note < 0) return lastMember_;
    }
    lastMember_ = lastMember_ % 15 + 1;
    return lastMember_;
}

void ExpressionMapper::sendBend(MidiEventQueue& q, std::int64_t t, int ch, float semis, bool force) {
    if (!rt_.sendBend) return;
    const int v = std::clamp(static_cast<int>(std::lround(8192.0f + semis / static_cast<float>(bendRange()) * 8192.0f)), 0, 16383);
    auto& s = ch_[static_cast<std::size_t>(ch)];
    if (!force && s.bend >= 0 && std::abs(v - s.bend) < 2) return;
    s.bend = v;
    send(q, t, static_cast<std::uint8_t>(0xE0 | ch), static_cast<std::uint8_t>(v & 0x7F), static_cast<std::uint8_t>(v >> 7));
}

void ExpressionMapper::sendPressure(MidiEventQueue& q, std::int64_t t, int ch, float v01, bool force) {
    if (!rt_.sendDynamics) return;
    const int v = std::clamp(static_cast<int>(std::lround(v01 * 127.0f)), 0, 127);
    auto& s = ch_[static_cast<std::size_t>(ch)];
    if (!force && s.pressure == v) return;
    s.pressure = v;
    const bool chanPressure = rt_.mode == OutputMode::Mpe || rt_.dynamicsCC == kDynamicsChannelPressure;
    if (chanPressure) send(q, t, static_cast<std::uint8_t>(0xD0 | ch), static_cast<std::uint8_t>(v), 0, 2);
    else send(q, t, static_cast<std::uint8_t>(0xB0 | ch), static_cast<std::uint8_t>(std::clamp(rt_.dynamicsCC, 0, 119)), static_cast<std::uint8_t>(v));
}

void ExpressionMapper::sendTimbre(MidiEventQueue& q, std::int64_t t, int ch, float v01, bool force) {
    if (!rt_.sendTimbre) return;
    const int v = std::clamp(static_cast<int>(std::lround(v01 * 127.0f)), 0, 127);
    auto& s = ch_[static_cast<std::size_t>(ch)];
    if (!force && s.timbre == v) return;
    s.timbre = v;
    send(q, t, static_cast<std::uint8_t>(0xB0 | ch), 74, static_cast<std::uint8_t>(v));
}

void ExpressionMapper::map(const ExprEvent& e, MidiEventQueue& q) {
    switch (e.type) {
        case ExprEvent::Type::NoteOn: {
            const int note = std::clamp(e.note, 0, 127);
            const int ch = allocateChannel();
            auto& s = ch_[static_cast<std::size_t>(ch)];
            if (s.note >= 0 && rt_.mode == OutputMode::Mpe) {  // stolen channel: end its note
                send(q, e.time, static_cast<std::uint8_t>(0x80 | ch), static_cast<std::uint8_t>(s.note), 0);
                s.note = -1;
            }
            // MPE: initial expression before the note-on.
            sendBend(q, e.time, ch, e.bend, true);
            sendTimbre(q, e.time, ch, e.timbre, true);
            sendPressure(q, e.time, ch, e.pressure, true);
            const int vel = std::clamp(static_cast<int>(std::lround(1.0f + e.velocity * 126.0f)), 1, 127);
            send(q, e.time, static_cast<std::uint8_t>(0x90 | ch), static_cast<std::uint8_t>(note), static_cast<std::uint8_t>(vel));
            // Mono legato: the previous note is released by the NoteOff that follows.
            s.note = note;
            activeChannel_ = ch;
            break;
        }
        case ExprEvent::Type::NoteOff: {
            const int note = std::clamp(e.note, 0, 127);
            for (int ch = 0; ch < 16; ++ch) {
                auto& s = ch_[static_cast<std::size_t>(ch)];
                if (rt_.mode == OutputMode::Mpe ? s.note == note : (ch == std::clamp(rt_.monoChannel, 1, 16) - 1)) {
                    send(q, e.time, static_cast<std::uint8_t>(0x80 | ch), static_cast<std::uint8_t>(note), 64);
                    if (s.note == note) {
                        s.note = -1;
                        if (activeChannel_ == ch) activeChannel_ = -1;
                    }
                    break;
                }
            }
            break;
        }
        case ExprEvent::Type::Bend:
            if (activeChannel_ >= 0) sendBend(q, e.time, activeChannel_, e.bend, false);
            break;
        case ExprEvent::Type::Pressure:
            if (activeChannel_ >= 0) sendPressure(q, e.time, activeChannel_, e.pressure, false);
            break;
        case ExprEvent::Type::Timbre:
            if (activeChannel_ >= 0) sendTimbre(q, e.time, activeChannel_, e.timbre, false);
            break;
    }
}

void ExpressionMapper::allNotesOff(std::int64_t t, MidiEventQueue& q) {
    for (int ch = 0; ch < 16; ++ch) {
        auto& s = ch_[static_cast<std::size_t>(ch)];
        if (s.note >= 0) send(q, t, static_cast<std::uint8_t>(0x80 | ch), static_cast<std::uint8_t>(s.note), 0);
        s = ChannelState{};
    }
    activeChannel_ = -1;
}

}  // namespace tone
