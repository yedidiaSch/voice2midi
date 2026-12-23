#pragma once
// Editor building blocks. All message-thread only.
#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_gui_basics/juce_gui_basics.h>

#include <cmath>
#include <initializer_list>
#include <memory>
#include <vector>

#include "core/note.hpp"
#include "engine/voice_to_midi.hpp"

namespace v2m_ui {

inline const juce::Colour kBg{0xff15171c}, kPanel{0xff1e2128}, kAccent{0xff4fc3f7}, kNote{0xffffb74d}, kText{0xffe8eaed},
    kGood{0xff81c784}, kIdle{0xff616161};

inline void drawPanel(juce::Graphics& g, juce::Rectangle<int> r, const juce::String& title) {
    g.setColour(kPanel);
    g.fillRoundedRectangle(r.toFloat(), 8.0f);
    g.setColour(kText.withAlpha(0.65f));
    g.setFont(juce::FontOptions(12.0f, juce::Font::bold));
    g.drawText(title, r.reduced(12, 8).removeFromTop(14), juce::Justification::centredLeft);
}

// Output note (what the MIDI says) and the sung pitch with its cents offset.
class PitchDisplay : public juce::Component {
public:
    void update(int note, float liveMidi, float a4Hz, const juce::String& footer) {
        note_ = note;
        liveMidi_ = liveMidi;
        namer_.a4Hz = a4Hz;
        footer_ = footer;
        repaint();
    }

    void paint(juce::Graphics& g) override {
        drawPanel(g, getLocalBounds(), "OUTPUT NOTE");
        auto b = getLocalBounds().reduced(12, 8);
        b.removeFromTop(16);

        g.setColour(note_ >= 0 ? kNote : kText.withAlpha(0.2f));
        g.setFont(juce::FontOptions(72.0f, juce::Font::bold));
        g.drawText(note_ >= 0 ? juce::String(namer_.name(note_)) : juce::String("--"), b.removeFromTop(86),
                   juce::Justification::centred);

        const bool voiced = liveMidi_ > 0;
        const int nearest = voiced ? static_cast<int>(std::lround(liveMidi_)) : 0;
        const float cents = voiced ? (liveMidi_ - static_cast<float>(nearest)) * 100.0f : 0.0f;
        g.setColour(kText.withAlpha(voiced ? 1.0f : 0.4f));
        g.setFont(juce::FontOptions(15.0f));
        const int whole = juce::roundToInt(cents);  // String(float, 0) keeps every decimal
        g.drawText(voiced ? "sung " + juce::String(namer_.name(nearest)) + " " + (whole >= 0 ? "+" : "") + juce::String(whole) +
                                " c   " + juce::String(namer_.midiToFrequency(liveMidi_), 1) + " Hz"
                          : juce::String("no pitch"),
                   b.removeFromTop(22), juce::Justification::centred);

        // Cents scale, -50 .. +50 around the nearest semitone.
        const auto scale = b.removeFromTop(24).reduced(10, 4).toFloat();
        g.setColour(kText.withAlpha(0.2f));
        g.fillRect(scale.getX(), scale.getCentreY() - 1.0f, scale.getWidth(), 2.0f);
        g.fillRect(scale.getCentreX() - 1.0f, scale.getY(), 2.0f, scale.getHeight());
        if (voiced) {
            const float x = scale.getCentreX() + cents / 100.0f * scale.getWidth();
            g.setColour(kAccent);
            g.fillEllipse(x - 5.0f, scale.getCentreY() - 5.0f, 10.0f, 10.0f);
        }

        g.setColour(kText.withAlpha(0.65f));
        g.setFont(juce::FontOptions(12.0f));
        g.drawText(footer_, b, juce::Justification::centredBottom);
    }

private:
    tone::NoteNamer namer_;
    juce::String footer_;
    int note_ = -1;
    float liveMidi_ = 0;
};

// Input level on a -80..0 dB scale with the gate threshold marked.
class LevelMeter : public juce::Component {
public:
    void update(float levelDb, float gateDb) {
        level_ = levelDb;
        gate_ = gateDb;
        repaint();
    }

    void paint(juce::Graphics& g) override {
        auto b = getLocalBounds();
        auto text = b.removeFromTop(22);
        const bool open = level_ > gate_;
        g.setFont(juce::FontOptions(15.0f));
        g.setColour(kText);
        g.drawText(juce::String(juce::jmax(level_, -80.0f), 1) + " dB", text, juce::Justification::centredLeft);
        g.setColour(open ? kGood : kText.withAlpha(0.4f));
        g.drawText(open ? "above gate" : "below gate", text, juce::Justification::centredRight);

        const auto bar = b.reduced(0, 5).toFloat();
        g.setColour(kBg);
        g.fillRoundedRectangle(bar, 4.0f);
        g.setColour(open ? kGood : kIdle);
        g.fillRoundedRectangle(bar.withWidth(bar.getWidth() * frac(level_)), 4.0f);
        g.setColour(juce::Colours::white.withAlpha(0.85f));
        g.fillRect(bar.getX() + bar.getWidth() * frac(gate_) - 1.0f, bar.getY() - 4.0f, 2.0f, bar.getHeight() + 8.0f);
    }

private:
    static float frac(float db) { return juce::jlimit(0.0f, 1.0f, (db + 80.0f) / 80.0f); }
    float level_ = -120, gate_ = -50;
};

// Scrolling trace of the last few seconds: sung pitch, output notes, loudness.
class PitchTrace : public juce::Component {
public:
    void push(const tone::TracePoint& p) {
        hist_[head_] = p;
        head_ = (head_ + 1) % hist_.size();
        if (p.midi > 0) centre_ += 0.002f * (p.midi - centre_);  // slowly follow the singer
    }

    void update(float gateDb, int transpose) {
        gate_ = gateDb;
        transpose_ = transpose;
        repaint();
    }

    void paint(juce::Graphics& g) override {
        const auto b = getLocalBounds().toFloat();
        g.setColour(kPanel);
        g.fillRoundedRectangle(b, 8.0f);
        const float span = 30.0f;  // semitones visible
        const float lo = std::round(centre_) - span / 2;
        auto yOf = [&](float midi) { return b.getBottom() - (midi - lo) / span * b.getHeight(); };

        const std::size_t N = hist_.size();
        const float dx = b.getWidth() / static_cast<float>(N);
        auto at = [&](std::size_t i) -> const tone::TracePoint& { return hist_[(head_ + i) % N]; };

        // Loudness envelope along the bottom.
        juce::Path env;
        env.startNewSubPath(b.getX(), b.getBottom());
        for (std::size_t i = 0; i < N; i += 4) {
            const float level = juce::jlimit(0.0f, 1.0f, (at(i).levelDb + 80.0f) / 80.0f);
            env.lineTo(b.getX() + static_cast<float>(i) * dx, b.getBottom() - level * b.getHeight() * 0.35f);
        }
        env.lineTo(b.getRight(), b.getBottom());
        env.closeSubPath();
        g.setColour(kGood.withAlpha(0.12f));
        g.fillPath(env);

        // Semitone grid, C lines brighter.
        g.setFont(juce::FontOptions(11.0f));
        for (int m = static_cast<int>(lo); m <= static_cast<int>(lo + span); ++m) {
            const float y = yOf(static_cast<float>(m));
            g.setColour(juce::Colours::white.withAlpha(m % 12 == 0 ? 0.18f : 0.05f));
            g.drawHorizontalLine(static_cast<int>(y), b.getX(), b.getRight());
            if (m % 12 == 0) {
                g.setColour(juce::Colours::white.withAlpha(0.65f));
                g.drawText("C" + juce::String(m / 12 - 1), static_cast<int>(b.getX()) + 4, static_cast<int>(y) - 13, 30, 12,
                           juce::Justification::left);
            }
        }

        // Note bars, drawn at sung pitch (undo the output transpose).
        g.setColour(kNote.withAlpha(0.55f));
        for (std::size_t i = 0; i < N; ++i) {
            const auto& p = at(i);
            if (p.note < 0) continue;
            const float n = static_cast<float>(p.note - transpose_);
            g.fillRect(b.getX() + static_cast<float>(i) * dx, yOf(n + 0.4f), dx + 0.5f, yOf(n - 0.4f) - yOf(n + 0.4f));
        }

        // Sung pitch line.
        juce::Path path;
        bool drawing = false;
        for (std::size_t i = 0; i < N; ++i) {
            const auto& p = at(i);
            const float x = b.getX() + static_cast<float>(i) * dx;
            if (p.midi <= 0 || p.levelDb < gate_) { drawing = false; continue; }
            if (!drawing) path.startNewSubPath(x, yOf(p.midi));
            else path.lineTo(x, yOf(p.midi));
            drawing = true;
        }
        g.setColour(kAccent);
        g.strokePath(path, juce::PathStrokeType(1.6f));
    }

private:
    std::vector<tone::TracePoint> hist_ = std::vector<tone::TracePoint>(2250);  // 6 s at 375 frames/s
    std::size_t head_ = 0;
    float centre_ = 64.0f, gate_ = -50.0f;
    int transpose_ = 0;
};

// A labelled control bound to one parameter; the widget follows the parameter type.
class ParamRow : public juce::Component {
public:
    ParamRow(juce::AudioProcessorValueTreeState& state, const juce::String& id) {
        auto* p = state.getParameter(id);
        jassert(p != nullptr);
        if (p == nullptr) return;
        label_.setText(p->getName(64), juce::dontSendNotification);
        addAndMakeVisible(label_);

        if (auto* choice = dynamic_cast<juce::AudioParameterChoice*>(p)) {
            auto box = std::make_unique<juce::ComboBox>();
            box->addItemList(choice->choices, 1);
            box->setTitle(p->getName(64));
            addAndMakeVisible(*box);
            comboLink_ = std::make_unique<juce::AudioProcessorValueTreeState::ComboBoxAttachment>(state, id, *box);
            control_ = std::move(box);
        } else if (dynamic_cast<juce::AudioParameterBool*>(p) != nullptr) {
            auto button = std::make_unique<juce::ToggleButton>();
            button->setTitle(p->getName(64));
            addAndMakeVisible(*button);
            buttonLink_ = std::make_unique<juce::AudioProcessorValueTreeState::ButtonAttachment>(state, id, *button);
            control_ = std::move(button);
        } else {
            auto slider = std::make_unique<juce::Slider>(juce::Slider::LinearHorizontal, juce::Slider::TextBoxRight);
            slider->setTextBoxStyle(juce::Slider::TextBoxRight, false, 72, 20);
            slider->setTitle(p->getName(64));
            if (p->getLabel().isNotEmpty()) slider->setTextValueSuffix(" " + p->getLabel());
            addAndMakeVisible(*slider);
            sliderLink_ = std::make_unique<juce::AudioProcessorValueTreeState::SliderAttachment>(state, id, *slider);
            control_ = std::move(slider);
        }
    }

    void setLabelWidth(int w) { labelWidth_ = w; }

    void resized() override {
        auto b = getLocalBounds();
        label_.setBounds(b.removeFromLeft(labelWidth_));
        if (control_ != nullptr) control_->setBounds(b.reduced(0, 2));
    }

private:
    juce::Label label_;
    std::unique_ptr<juce::Component> control_;  // declared before the attachments: destroyed after them
    std::unique_ptr<juce::AudioProcessorValueTreeState::SliderAttachment> sliderLink_;
    std::unique_ptr<juce::AudioProcessorValueTreeState::ComboBoxAttachment> comboLink_;
    std::unique_ptr<juce::AudioProcessorValueTreeState::ButtonAttachment> buttonLink_;
    int labelWidth_ = 130;
};

// One tab of secondary settings, laid out in two columns.
class SettingsPage : public juce::Component {
public:
    SettingsPage(juce::AudioProcessorValueTreeState& state, std::initializer_list<const char*> ids) {
        for (const char* id : ids) {
            addAndMakeVisible(rows_.add(new ParamRow(state, id)));
            rows_.getLast()->setComponentID(id);
        }
    }

    // Greys out a setting that has no effect at the moment.
    void setRowEnabled(const juce::String& id, bool enabled) {
        for (auto* row : rows_)
            if (row->getComponentID() == id) {
                row->setEnabled(enabled);
                row->setAlpha(enabled ? 1.0f : 0.35f);
            }
    }

    void resized() override {
        const auto b = getLocalBounds().reduced(14, 8);
        const int perColumn = (rows_.size() + 1) / 2, width = (b.getWidth() - 24) / 2;
        for (int i = 0; i < rows_.size(); ++i)
            rows_[i]->setBounds(b.getX() + (i / perColumn) * (width + 24), b.getY() + (i % perColumn) * 30, width, 28);
    }

private:
    juce::OwnedArray<ParamRow> rows_;
};

}  // namespace v2m_ui
