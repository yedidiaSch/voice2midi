#include "engine/voice_to_midi.hpp"

#include <algorithm>
#include <cmath>
#include <iterator>

namespace tone {

Voice2Midi::Voice2Midi() : queue_(8192), trace_(4096) {}

void Voice2Midi::prepare(double sampleRate, const Settings& s) {
    sr_ = sampleRate;
    settings_ = s;
    AnalyzerConfig ac;
    ac.sampleRate = sampleRate;
    ac.minHz = s.minHz;
    ac.maxHz = s.maxHz;
    analyzer_.prepare(ac);
    segmenter_.prepare(sampleRate, analyzer_.hop(), s.lookaheadMs);
    latency_ = analyzer_.delay() + segmenter_.lookaheadFrames() * analyzer_.hop();
    if (s.live) {
        liveAnalyzer_.prepare(ac);
        liveSegmenter_.prepare(sampleRate, liveAnalyzer_.hop(), s.lookaheadMs);
        latency_ = 0;  // live events happen when they are decided; nothing to compensate
    }
    pendingRt_ = s.rt;
    segmenter_.setRuntime(s.rt);
    liveSegmenter_.setRuntime(s.rt);
    mapper_.setRuntime(s.rt);
    reset();
}

void Voice2Midi::reset() {
    analyzer_.reset();
    segmenter_.reset();
    if (settings_.live) {
        liveAnalyzer_.reset();
        liveSegmenter_.reset();
    }
    // Notes still sounding (prepare() or reset() mid-note) get their note-off at
    // the start of the next block.
    queue_.clear();
    mapper_.allNotesOff(0, queue_);
    mapper_.reset();
    inputPos_ = 0;
    needSetup_ = true;
    curNote_ = -1;
}

void Voice2Midi::setRuntime(const RuntimeSettings& rt) {
    pendingRt_ = rt;
    rtDirty_ = true;
}

void Voice2Midi::handleEvents(const ExprEvent* ev, int n) {
    for (int i = 0; i < n; ++i) {
        ExprEvent e = ev[i];
        e.time += latency_;  // centre time -> output time (== current input position)
        mapper_.map(e, queue_);
    }
}

template <class Analyzer, class Segmenter>
void Voice2Midi::analyse(Analyzer& analyzer, Segmenter& segmenter, const float* in, int n) {
    ExprEvent events[Segmenter::kMaxEventsPerFrame];
    FeatureFrame frame;
    float clean[256];
    int i = 0;
    while (i < n) {
        const int m = std::min({n - i, analyzer.samplesUntilHop(), static_cast<int>(std::size(clean))});
        // NaN, Inf or absurdly large samples would stay in the DC blocker for good.
        for (int j = 0; j < m; ++j) clean[j] = std::fabs(in[i + j]) <= 1e6f ? in[i + j] : 0.0f;
        const bool ready = analyzer.push(clean, m, frame);
        i += m;
        inputPos_ += m;
        if (!ready) continue;

        const int k = segmenter.push(frame, events);
        handleEvents(events, k);

        const float midi = frame.voiced && frame.f0 > 0 ? 69.0f + 12.0f * std::log2(frame.f0 / pendingRt_.a4Hz) : 0.0f;
        curMidi_.store(midi, std::memory_order_relaxed);
        curLevel_.store(frame.levelDb, std::memory_order_relaxed);
        curNote_.store(segmenter.soundingNote(), std::memory_order_relaxed);
        // Trace is aligned with the MIDI decisions (delayed by the lookahead).
        const FeatureFrame* d = segmenter.decidedFrame();
        if (!d) continue;
        TracePoint tp;
        tp.midi = d->voiced && d->f0 > 0 ? 69.0f + 12.0f * std::log2(d->f0 / pendingRt_.a4Hz) : 0.0f;
        tp.levelDb = d->levelDb;
        tp.note = static_cast<std::int16_t>(segmenter.soundingNote());
        trace_.push(&tp, 1);  // drops silently if the UI is not reading
    }
}

void Voice2Midi::process(const float* in, int n, MidiSink& sink) {
    const std::int64_t blockStart = inputPos_;

    if (rtDirty_) {
        rtDirty_ = false;
        const RuntimeSettings& old = mapper_.runtime();
        const bool structural = old.mode != pendingRt_.mode || old.monoChannel != pendingRt_.monoChannel ||
                                old.mpeBendRange != pendingRt_.mpeBendRange || old.monoBendRange != pendingRt_.monoBendRange ||
                                old.transpose != pendingRt_.transpose;
        if (structural) {  // end the current note under the old mapping
            ExprEvent off[1];
            const int k = settings_.live ? liveSegmenter_.forceNoteOff(off) : segmenter_.forceNoteOff(off);
            for (int i = 0; i < k; ++i) off[i].time = blockStart - latency_;
            handleEvents(off, k);
            mapper_.allNotesOff(blockStart, queue_);
            needSetup_ = true;
        }
        segmenter_.setRuntime(pendingRt_);
        liveSegmenter_.setRuntime(pendingRt_);
        mapper_.setRuntime(pendingRt_);
    }
    if (needSetup_) {
        needSetup_ = false;
        mapper_.sendSetup(blockStart, queue_);
    }

    if (settings_.live) analyse(liveAnalyzer_, liveSegmenter_, in, n);
    else analyse(analyzer_, segmenter_, in, n);

    const std::int64_t blockEnd = blockStart + n;
    while (!queue_.empty() && queue_.front().time < blockEnd) {
        const MidiEvent& e = queue_.front();
        const int offset = static_cast<int>(std::clamp<std::int64_t>(e.time - blockStart, 0, n > 0 ? n - 1 : 0));
        sink.add(e.bytes, e.size, offset);
        queue_.pop();
    }
}

}  // namespace tone
