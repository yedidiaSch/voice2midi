#include "PluginEditor.h"

#include <cmath>

namespace {
const juce::Colour kBg{0xff15171c}, kPanel{0xff1e2128}, kAccent{0xff4fc3f7}, kNote{0xffffb74d}, kText{0xffe8eaed};
}

// ---------------- PitchTrace ----------------
void PitchTrace::push(const tone::TracePoint& p) {
    hist_[head_] = p;
    head_ = (head_ + 1) % hist_.size();
    if (p.midi > 0) centre_ += 0.002f * (p.midi - centre_);  // slowly follow the singer
}

void PitchTrace::paint(juce::Graphics& g) {
    const auto b = getLocalBounds().toFloat();
    g.setColour(kPanel);
    g.fillRoundedRectangle(b, 6.0f);
    const float span = 30.0f;  // semitones visible
    const float lo = std::round(centre_) - span / 2;
    auto yOf = [&](float midi) { return b.getBottom() - (midi - lo) / span * b.getHeight(); };

    // Semitone grid, C lines brighter.
    for (int m = static_cast<int>(lo); m <= static_cast<int>(lo + span); ++m) {
        g.setColour(juce::Colours::white.withAlpha(m % 12 == 0 ? 0.18f : 0.05f));
        g.drawHorizontalLine(static_cast<int>(yOf(static_cast<float>(m))), b.getX(), b.getRight());
        if (m % 12 == 0) {
            g.setColour(juce::Colours::white.withAlpha(0.4f));
            g.setFont(11.0f);
            g.drawText("C" + juce::String(m / 12 - 1), static_cast<int>(b.getX()) + 4, static_cast<int>(yOf(static_cast<float>(m))) - 13, 30, 12,
                       juce::Justification::left);
        }
    }

    const std::size_t N = hist_.size();
    const float dx = b.getWidth() / static_cast<float>(N);
    // Note bars.
    g.setColour(kNote.withAlpha(0.55f));
    for (std::size_t i = 0; i < N; ++i) {
        const auto& p = hist_[(head_ + i) % N];
        if (p.note < 0) continue;
        g.fillRect(b.getX() + static_cast<float>(i) * dx, yOf(p.note + 0.4f), dx + 0.5f, yOf(p.note - 0.4f) - yOf(p.note + 0.4f));
    }
    // Raw pitch line.
    g.setColour(kAccent);
    juce::Path path;
    bool drawing = false;
    for (std::size_t i = 0; i < N; ++i) {
        const auto& p = hist_[(head_ + i) % N];
        const float x = b.getX() + static_cast<float>(i) * dx;
        if (p.midi <= 0 || p.levelDb < -60) { drawing = false; continue; }
        if (!drawing) path.startNewSubPath(x, yOf(p.midi));
        else path.lineTo(x, yOf(p.midi));
        drawing = true;
    }
    g.strokePath(path, juce::PathStrokeType(1.6f));
}

// ---------------- Editor ----------------
Voice2MidiEditor::Voice2MidiEditor(Voice2MidiProcessor& p) : AudioProcessorEditor(p), proc_(p), params_(p) {
    addAndMakeVisible(trace_);
    addAndMakeVisible(params_);
    setResizable(true, true);
    setResizeLimits(640, 520, 1600, 1400);
    setSize(820, 720);
    startTimerHz(60);
}

Voice2MidiEditor::~Voice2MidiEditor() { stopTimer(); }

void Voice2MidiEditor::timerCallback() {
    auto& eng = proc_.engine();
    const std::size_t n = eng.trace().pop(scratch_.data(), scratch_.size());
    for (std::size_t i = 0; i < n; ++i) trace_.push(scratch_[i]);
    note_ = eng.currentNote();
    liveMidi_ = eng.currentMidi();
    level_ = eng.currentLevelDb();
    namer_.a4Hz = proc_.params().getRawParameterValue("a4")->load();
    trace_.repaint();
    repaint(getLocalBounds().removeFromTop(110));
}

void Voice2MidiEditor::paint(juce::Graphics& g) {
    g.fillAll(kBg);
    auto top = getLocalBounds().removeFromTop(110).reduced(14, 10);

    // Output note (what the MIDI says).
    g.setColour(note_ >= 0 ? kNote : kText.withAlpha(0.25f));
    g.setFont(juce::FontOptions(64.0f, juce::Font::bold));
    g.drawText(note_ >= 0 ? juce::String(namer_.name(note_)) : juce::String("--"), top.removeFromLeft(190), juce::Justification::centredLeft);

    // Live pitch + cents.
    auto info = top.removeFromLeft(260);
    g.setColour(kText);
    g.setFont(juce::FontOptions(18.0f));
    if (liveMidi_ > 0) {
        const float hz = namer_.midiToFrequency(liveMidi_);
        const int nearest = static_cast<int>(std::lround(liveMidi_));
        const float cents = (liveMidi_ - static_cast<float>(nearest)) * 100.0f;
        g.drawText(juce::String(hz, 1) + " Hz   " + juce::String(namer_.name(nearest)) + " " + (cents >= 0 ? "+" : "") +
                       juce::String(cents, 0) + "c",
                   info.removeFromTop(info.getHeight() / 2), juce::Justification::bottomLeft);
    } else {
        g.drawText("no pitch", info.removeFromTop(info.getHeight() / 2), juce::Justification::bottomLeft);
    }
    g.setColour(kText.withAlpha(0.6f));
    g.setFont(juce::FontOptions(13.0f));
    const double sr = proc_.engine().sampleRate();
    g.drawText("latency " + juce::String(proc_.engine().latencySamples() / sr * 1000.0, 1) + " ms (host-compensated)", info,
               juce::Justification::topLeft);

    // Level meter.
    auto meter = top.reduced(8, 30);
    g.setColour(kPanel);
    g.fillRoundedRectangle(meter.toFloat(), 4.0f);
    const float gate = proc_.params().getRawParameterValue("gate")->load();
    const float frac = juce::jlimit(0.0f, 1.0f, (level_ + 80.0f) / 80.0f);
    g.setColour(level_ > gate ? juce::Colour(0xff81c784) : juce::Colour(0xff616161));
    g.fillRoundedRectangle(meter.withWidth(static_cast<int>(meter.getWidth() * frac)).toFloat(), 4.0f);
    const int gx = meter.getX() + static_cast<int>(meter.getWidth() * juce::jlimit(0.0f, 1.0f, (gate + 80.0f) / 80.0f));
    g.setColour(juce::Colours::white.withAlpha(0.7f));
    g.drawVerticalLine(gx, static_cast<float>(meter.getY() - 4), static_cast<float>(meter.getBottom() + 4));
    g.setFont(juce::FontOptions(11.0f));
    g.drawText("input " + juce::String(level_, 1) + " dB  | gate", meter.translated(0, -18).withHeight(14), juce::Justification::left);
}

void Voice2MidiEditor::resized() {
    auto b = getLocalBounds();
    b.removeFromTop(110);
    trace_.setBounds(b.removeFromTop(static_cast<int>(b.getHeight() * 0.42f)).reduced(12, 4));
    params_.setBounds(b.reduced(8));
}
