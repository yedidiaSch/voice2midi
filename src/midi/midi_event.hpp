#pragma once
// Raw MIDI 1.0 channel/system message with an absolute sample timestamp, and a
// fixed-capacity FIFO of them (no allocation after construction).
#include <cstdint>
#include <vector>

namespace tone {

struct MidiEvent {
    std::int64_t time = 0;
    std::uint8_t bytes[3] = {0, 0, 0};
    std::uint8_t size = 0;
};

class MidiEventQueue {
public:
    explicit MidiEventQueue(std::size_t capacity = 8192) : buf_(capacity) {}
    bool push(const MidiEvent& e) {
        if (count_ == buf_.size()) { ++dropped_; return false; }
        buf_[(head_ + count_) % buf_.size()] = e;
        ++count_;
        return true;
    }
    bool empty() const { return count_ == 0; }
    const MidiEvent& front() const { return buf_[head_]; }
    void pop() { head_ = (head_ + 1) % buf_.size(); --count_; }
    void clear() { head_ = count_ = 0; }
    unsigned long dropped() const { return dropped_; }

private:
    std::vector<MidiEvent> buf_;
    std::size_t head_ = 0, count_ = 0;
    unsigned long dropped_ = 0;
};

// Destination for process(): offset is relative to the start of the block.
class MidiSink {
public:
    virtual ~MidiSink() = default;
    virtual void add(const std::uint8_t* bytes, int size, int sampleOffset) = 0;
};

}  // namespace tone
