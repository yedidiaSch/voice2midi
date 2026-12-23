#include "PluginEditor.h"

#include "ui/factory_presets.hpp"

using namespace v2m_ui;

Voice2MidiEditor::Voice2MidiEditor(Voice2MidiProcessor& p)
    : AudioProcessorEditor(p),
      proc_(p),
      strictnessLink_(p.params(), "strict", strictness_),
      gate_(p.params(), "gate"),
      dynamicsPage_(p.params(), {"velMin", "velMax", "velCurve", "sendTimbre", "dynMin", "dynMax", "dynDest", "sendDyn"}),
      notesPage_(p.params(), {"legato", "sens", "minNote", "gap", "sendBend"}),
      midiPage_(p.params(), {"mode", "mpeBend", "monoBend", "monoCh", "transpose"}),
      setupPage_(p.params(), {"preset", "a4", "lookahead", "monitor"}) {
    look_.setColour(juce::Slider::rotarySliderFillColourId, kNote);
    look_.setColour(juce::Slider::thumbColourId, kAccent);
    look_.setColour(juce::Slider::trackColourId, kAccent.withAlpha(0.6f));
    // The selected tab is told apart by its text colour; the default shading is faint.
    look_.setColour(juce::TabbedButtonBar::frontTextColourId, kAccent);
    look_.setColour(juce::TabbedButtonBar::tabTextColourId, kText.withAlpha(0.75f));
    setLookAndFeel(&look_);

    for (int i = 0; i < kNumFactoryPresets; ++i) presetBox_.addItem(kFactoryPresets[i].name, i + 1);
    presetBox_.setTextWhenNothingSelected("Custom");
    presetBox_.setTitle("Factory preset");
    presetBox_.onChange = [this] { applyFactoryPreset(proc_.params(), presetBox_.getSelectedId() - 1); };
    presetBox_.setSelectedId(matchingFactoryPreset(p.params()) + 1, juce::dontSendNotification);

    for (auto* b : {&studioButton_, &liveButton_}) {
        b->setRadioGroupId(1);
        b->setClickingTogglesState(true);
        b->setColour(juce::TextButton::buttonColourId, kPanel);
        b->setColour(juce::TextButton::buttonOnColourId, kAccent);
        b->setColour(juce::TextButton::textColourOffId, kText);
        b->setColour(juce::TextButton::textColourOnId, kBg);
        addAndMakeVisible(*b);
    }
    studioButton_.setConnectedEdges(juce::Button::ConnectedOnRight);
    liveButton_.setConnectedEdges(juce::Button::ConnectedOnLeft);
    studioButton_.setTooltip("Looks ahead for the best note decisions; adds latency");
    liveButton_.setTooltip("Lowest latency for playing live");
    modeLink_ = std::make_unique<juce::ParameterAttachment>(*p.params().getParameter("live"),
                                                            [this](float v) { showMode(v > 0.5f); });
    // onClick fires for both buttons of the pair; only the one now on writes.
    studioButton_.onClick = [this] {
        if (studioButton_.getToggleState()) modeLink_->setValueAsCompleteGesture(0.0f);
    };
    liveButton_.onClick = [this] {
        if (liveButton_.getToggleState()) modeLink_->setValueAsCompleteGesture(1.0f);
    };
    modeLink_->sendInitialUpdate();

    strictness_.setTextBoxStyle(juce::Slider::TextBoxBelow, false, 70, 22);
    strictness_.setTitle("Note Strictness");

    gate_.setLabelWidth(40);

    tabs_.addTab("Dynamics", kPanel, &dynamicsPage_, false);
    tabs_.addTab("Notes", kPanel, &notesPage_, false);
    tabs_.addTab("MIDI Output", kPanel, &midiPage_, false);
    tabs_.addTab("Setup", kPanel, &setupPage_, false);
    tabs_.setOutline(0);

    for (juce::Component* c : {static_cast<juce::Component*>(&presetBox_), static_cast<juce::Component*>(&pitch_),
                               static_cast<juce::Component*>(&strictness_), static_cast<juce::Component*>(&meter_),
                               static_cast<juce::Component*>(&gate_), static_cast<juce::Component*>(&trace_),
                               static_cast<juce::Component*>(&tabs_)})
        addAndMakeVisible(c);

    // Discard frames queued while no editor was open.
    while (proc_.engine().trace().pop(scratch_.data(), scratch_.size()) == scratch_.size()) {}

    setResizable(true, true);
    setResizeLimits(720, 620, 1600, 1400);
    setSize(860, 700);
    timerCallback();
    startTimerHz(60);
}

Voice2MidiEditor::~Voice2MidiEditor() {
    stopTimer();
    setLookAndFeel(nullptr);
}

void Voice2MidiEditor::showMode(bool live) {
    live_ = live;
    (live ? liveButton_ : studioButton_).setToggleState(true, juce::dontSendNotification);
    setupPage_.setRowEnabled("lookahead", !live);
    repaint(0, 0, getWidth(), 44);
}

float Voice2MidiEditor::value(const char* id) const { return proc_.params().getRawParameterValue(id)->load(); }

void Voice2MidiEditor::timerCallback() {
    auto& eng = proc_.engine();
    const std::size_t n = eng.trace().pop(scratch_.data(), scratch_.size());
    for (std::size_t i = 0; i < n; ++i) trace_.push(scratch_[i]);

    const float gate = value("gate");
    const double latencyMs = eng.latencySamples() / eng.sampleRate() * 1000.0;
    // Live reports 0 ms to the host, but notes still take a moment to be recognised.
    pitch_.update(eng.currentNote(), eng.currentMidi(), value("a4"),
                  live_ ? juce::String("no audio delay added") : "latency " + juce::String(latencyMs, 1) + " ms");

    // Grey out the settings the selected output mode does not use.
    const bool mono = value("mode") > 0.5f;
    midiPage_.setRowEnabled("mpeBend", !mono);
    for (const char* id : {"monoBend", "monoCh"}) midiPage_.setRowEnabled(id, mono);
    dynamicsPage_.setRowEnabled("dynDest", mono);
    meter_.update(eng.currentLevelDb(), gate);
    trace_.update(gate, static_cast<int>(value("transpose")));

    // Follow host automation, restored state and manual edits.
    if (!presetBox_.isPopupActive()) {
        const int id = matchingFactoryPreset(proc_.params()) + 1;
        if (id != presetBox_.getSelectedId()) presetBox_.setSelectedId(id, juce::dontSendNotification);
    }

    // Strictness only acts on Retrigger legato.
    const bool glide = value("legato") > 0.5f;
    if (glide != glide_) {
        glide_ = glide;
        strictness_.setAlpha(glide ? 0.35f : 1.0f);
        repaint(knobPanel_);
    }
}

void Voice2MidiEditor::paint(juce::Graphics& g) {
    g.fillAll(kBg);

    g.setColour(kText);
    g.setFont(juce::FontOptions(20.0f, juce::Font::bold));
    g.drawText("Voice2Midi", getLocalBounds().removeFromTop(44).reduced(14, 0), juce::Justification::centredLeft);

    g.setFont(juce::FontOptions(13.0f));
    g.setColour(kText.withAlpha(0.7f));
    g.drawText(live_ ? "Low latency for playing" : "Looks ahead: best notes",
               juce::Rectangle<int>(140, 0, studioButton_.getX() - 150, 44), juce::Justification::centredRight);

    drawPanel(g, knobPanel_, "NOTE STRICTNESS");
    auto ends = knobPanel_.reduced(12, 8);
    auto hint = ends.removeFromBottom(14);
    auto row = ends.removeFromBottom(18);
    g.setFont(juce::FontOptions(13.0f));
    g.setColour(kText.withAlpha(0.8f));
    g.drawText("Expressive", row, juce::Justification::centredLeft);
    g.drawText("Strict", row, juce::Justification::centredRight);
    g.setFont(juce::FontOptions(12.0f));
    g.setColour(glide_ ? kNote : kText.withAlpha(0.65f));
    g.drawText(glide_ ? "No effect with Glide legato" : "How readily pitch movement starts a new note", hint,
               juce::Justification::centred);

    drawPanel(g, inputPanel_, "INPUT");
}

void Voice2MidiEditor::resized() {
    auto b = getLocalBounds();
    auto header = b.removeFromTop(44).reduced(12, 9);
    presetBox_.setBounds(header.removeFromRight(220));
    header.removeFromRight(16);
    liveButton_.setBounds(header.removeFromRight(76));
    studioButton_.setBounds(header.removeFromRight(76));
    tabs_.setBounds(b.removeFromBottom(176).reduced(10, 6));

    auto main = b.removeFromTop(236).reduced(10, 4);
    const int side = (main.getWidth() - 16) * 32 / 100;
    pitch_.setBounds(main.removeFromLeft(side));
    inputPanel_ = main.removeFromRight(side);
    knobPanel_ = main.reduced(8, 0);

    auto knob = knobPanel_.reduced(12, 8);
    knob.removeFromTop(16);
    knob.removeFromBottom(32);  // end labels and hint, painted above
    strictness_.setBounds(knob);

    auto input = inputPanel_.reduced(12, 8);
    input.removeFromTop(36);
    meter_.setBounds(input.removeFromTop(64));
    input.removeFromTop(24);
    gate_.setBounds(input.removeFromTop(30));

    trace_.setBounds(b.reduced(10, 4));
}
