#pragma once
#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_gui_basics/juce_gui_basics.h>

#include <vector>

#include "PluginProcessor.h"
#include "ui/plugin_widgets.hpp"

class Voice2MidiEditor : public juce::AudioProcessorEditor, private juce::Timer {
public:
    explicit Voice2MidiEditor(Voice2MidiProcessor&);
    ~Voice2MidiEditor() override;
    void paint(juce::Graphics&) override;
    void resized() override;

private:
    void timerCallback() override;
    float value(const char* id) const;

    Voice2MidiProcessor& proc_;
    juce::LookAndFeel_V4 look_;  // declared before the widgets that use it

    juce::ComboBox presetBox_;
    juce::TextButton studioButton_{"Studio"}, liveButton_{"Live"};
    std::unique_ptr<juce::ParameterAttachment> modeLink_;  // destroyed before the buttons
    juce::TooltipWindow tooltips_{this, 600};              // without one, tooltips never show

    v2m_ui::PitchDisplay pitch_;
    juce::Slider strictness_{juce::Slider::RotaryHorizontalVerticalDrag, juce::Slider::TextBoxBelow};
    juce::AudioProcessorValueTreeState::SliderAttachment strictnessLink_;
    v2m_ui::LevelMeter meter_;
    v2m_ui::ParamRow gate_;
    v2m_ui::PitchTrace trace_;

    v2m_ui::SettingsPage dynamicsPage_, notesPage_, midiPage_, setupPage_;
    juce::TabbedComponent tabs_{juce::TabbedButtonBar::TabsAtTop};

    juce::Rectangle<int> knobPanel_, inputPanel_;
    bool glide_ = false, live_ = false;
    void showMode(bool live);
    std::vector<tone::TracePoint> scratch_ = std::vector<tone::TracePoint>(4096);
};
