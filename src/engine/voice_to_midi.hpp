#pragma once
// Facade: audio in -> MIDI out with fixed, reported latency.
// prepare() allocates; everything else is real-time safe.
#include <atomic>
#include <cstdint>

#include "core/ring_buffer.hpp"
#include "dsp/feature_analyzer.hpp"
#include "engine/live_analyzer.hpp"
#include "engine/settings.hpp"
#include "midi/expression_mapper.hpp"
#include "midi/live_segmenter.hpp"
#include "midi/midi_event.hpp"
#include "midi/note_segmenter.hpp"

namespace tone {

// One analysis frame for the UI pitch trace (not delayed by the lookahead).
struct TracePoint {
    float midi = 0;     // NaN-free: <= 0 means unvoiced
    float levelDb = -120;
    std::int16_t note = -1;  // sounding output note (delayed by lookahead), -1 none
};

class Voice2Midi {
public:
    Voice2Midi();

    void prepare(double sampleRate, const Settings& s);  // allocates
    void reset();                                       // clears state, resends setup
    void setRuntime(const RuntimeSettings& rt);         // RT safe

    int latencySamples() const { return latency_; }
    double sampleRate() const { return sr_; }
    const Settings& settings() const { return settings_; }

    void process(const float* in, int n, MidiSink& sink);

    // UI access (any thread).
    float currentMidi() const { return curMidi_.load(std::memory_order_relaxed); }
    float currentLevelDb() const { return curLevel_.load(std::memory_order_relaxed); }
    int currentNote() const { return curNote_.load(std::memory_order_relaxed); }
    SpscRingBuffer<TracePoint>& trace() { return trace_; }
    unsigned long droppedEvents() const { return queue_.dropped(); }

private:
    void handleEvents(const ExprEvent* ev, int n);
    template <class Analyzer, class Segmenter>
    void analyse(Analyzer& analyzer, Segmenter& segmenter, const float* in, int n);

    double sr_ = 48000;
    Settings settings_;
    RuntimeSettings pendingRt_;
    bool rtDirty_ = false, needSetup_ = true;
    int latency_ = 0;
    std::int64_t inputPos_ = 0;

    FeatureAnalyzer analyzer_;
    NoteSegmenter segmenter_;
    LiveAnalyzer liveAnalyzer_;   // used instead of the two above when settings_.live
    LiveSegmenter liveSegmenter_;
    ExpressionMapper mapper_;
    MidiEventQueue queue_;
    SpscRingBuffer<TracePoint> trace_;

    std::atomic<float> curMidi_{0}, curLevel_{-120};
    std::atomic<int> curNote_{-1};
};

}  // namespace tone
