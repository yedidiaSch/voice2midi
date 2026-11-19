#pragma once
#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_gui_basics/juce_gui_basics.h>

#include <vector>

#include "PluginProcessor.h"
#include "core/note.hpp"

// Scrolling pitch trace: raw pitch line + output note bars (last ~6 s).
class PitchTrace : public juce::Component {
public:
    void push(const tone::TracePoint& p);
    void paint(juce::Graphics& g) override;

private:
    std::vector<tone::TracePoint> hist_ = std::vector<tone::TracePoint>(2250);  // 6 s at 375 frames/s
    std::size_t head_ = 0;
    float centre_ = 64.0f;
};

class Voice2MidiEditor : public juce::AudioProcessorEditor, private juce::Timer {
public:
    explicit Voice2MidiEditor(Voice2MidiProcessor&);
    ~Voice2MidiEditor() override;
    void paint(juce::Graphics&) override;
    void resized() override;

private:
    void timerCallback() override;

    Voice2MidiProcessor& proc_;
    tone::NoteNamer namer_;
    PitchTrace trace_;
    juce::GenericAudioProcessorEditor params_;
    std::vector<tone::TracePoint> scratch_ = std::vector<tone::TracePoint>(4096);
    int note_ = -1;
    float liveMidi_ = 0, level_ = -120;
};
