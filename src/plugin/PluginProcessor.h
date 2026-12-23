#pragma once
#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_events/juce_events.h>

#include "engine/voice_to_midi.hpp"

class Voice2MidiProcessor : public juce::AudioProcessor, private juce::Timer {
public:
    Voice2MidiProcessor();
    ~Voice2MidiProcessor() override;

    void prepareToPlay(double sampleRate, int samplesPerBlock) override;
    void releaseResources() override {}
    bool isBusesLayoutSupported(const BusesLayout& layouts) const override;
    void processBlock(juce::AudioBuffer<float>&, juce::MidiBuffer&) override;
    using AudioProcessor::processBlock;
    // Bypass ends the sounding notes and passes the audio with the reported latency.
    void processBlockBypassed(juce::AudioBuffer<float>&, juce::MidiBuffer&) override;
    using AudioProcessor::processBlockBypassed;

    juce::AudioProcessorEditor* createEditor() override;
    bool hasEditor() const override { return true; }

    const juce::String getName() const override { return "Voice2Midi"; }
    bool acceptsMidi() const override { return false; }
    bool producesMidi() const override { return true; }
    bool isMidiEffect() const override { return false; }
    double getTailLengthSeconds() const override { return 0.0; }

    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram(int) override {}
    const juce::String getProgramName(int) override { return {}; }
    void changeProgramName(int, const juce::String&) override {}

    void getStateInformation(juce::MemoryBlock& destData) override;
    void setStateInformation(const void* data, int sizeInBytes) override;

    juce::AudioProcessorValueTreeState& params() { return apvts_; }
    tone::Voice2Midi& engine() { return engine_; }

private:
    static juce::AudioProcessorValueTreeState::ParameterLayout createLayout();
    tone::Settings structuralFromParams() const;
    tone::RuntimeSettings runtimeFromParams() const;
    // Message thread: re-prepares after a latency-changing edit. Polled, because
    // posting a message from processBlock is not real-time safe.
    void timerCallback() override;
    void reconfigure();
    void passThrough(juce::AudioBuffer<float>&, bool audible);

    juce::AudioProcessorValueTreeState apvts_;
    tone::Voice2Midi engine_;
    tone::RuntimeSettings lastRt_;
    int lastPreset_ = -1;
    float lastLookahead_ = -1;
    bool lastLive_ = false;
    bool bypassed_ = false;
    double sampleRate_ = 0;
    int maxBlock_ = 0;

    juce::AudioBuffer<float> mono_;
    juce::AudioBuffer<float> delay_;  // audio pass-through delayed by the latency
    int delayPos_ = 0;
};
