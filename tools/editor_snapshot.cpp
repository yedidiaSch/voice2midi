// Usage: editor_snapshot <output-folder>
// Creates the processor and editor off screen (no display, no audio device),
// sings a short synthetic phrase into them and writes PNGs of the editor at its
// default and minimum size with every tab, in Studio and Live mode. Also checks
// the Studio/Live parameter; exits non-zero if a check fails.
#include <cmath>
#include <iostream>

#include "plugin/PluginEditor.h"
#include "plugin/PluginProcessor.h"

namespace {

constexpr double kRate = 48000.0;
constexpr int kBlock = 512;
int failures = 0;

void check(bool ok, const juce::String& what) {
    std::cout << (ok ? "ok   " : "FAIL ") << what << std::endl;
    if (!ok) ++failures;
}

void pump() { juce::MessageManager::getInstance()->runDispatchLoopUntil(200); }

void setParam(Voice2MidiProcessor& p, const char* id, float plain) {
    auto* param = p.params().getParameter(id);
    param->setValueNotifyingHost(param->convertTo0to1(plain));
}

// Four notes with harmonics, vibrato and a swell, ending while the last one
// still sounds so the live readouts have something to show. Returns note-ons.
int sing(Voice2MidiProcessor& p) {
    struct Note { double midi, seconds, level; };
    const Note phrase[] = {{57, 0.8, 0.12}, {0, 0.2, 0}, {60, 0.7, 0.25}, {64, 0.9, 0.5},
                           {0, 0.25, 0},    {62, 1.4, 0.3}};
    juce::AudioBuffer<float> buffer(2, kBlock);
    juce::MidiBuffer midi;
    int fill = 0, noteOns = 0, sent = 0;
    double phase = 0;
    for (const auto& n : phrase) {
        const int length = static_cast<int>(n.seconds * kRate);
        for (int i = 0; i < length; ++i) {
            const double t = i / kRate;
            float x = 0;
            if (n.midi > 0) {
                const double depth = 0.35 * juce::jlimit(0.0, 1.0, (t - 0.2) * 3.0);  // semitones
                const double m = n.midi + depth * std::sin(juce::MathConstants<double>::twoPi * 5.5 * t);
                phase += juce::MathConstants<double>::twoPi * 440.0 * std::pow(2.0, (m - 69.0) / 12.0) / kRate;
                const double env = std::min({1.0, t / 0.04, (n.seconds - t) / 0.04}) *
                                   (0.6 + 0.4 * std::sin(juce::MathConstants<double>::pi * t / n.seconds));
                x = static_cast<float>(n.level * env * (std::sin(phase) + 0.4 * std::sin(2 * phase) + 0.2 * std::sin(3 * phase)) / 1.6);
            }
            buffer.setSample(0, fill, x);
            buffer.setSample(1, fill, x);
            if (++fill == kBlock) {
                p.processBlock(buffer, midi);
                for (const auto meta : midi)
                    if (meta.getMessage().isNoteOn()) {
                        ++noteOns;
                        const auto at = static_cast<double>(sent + meta.samplePosition - p.getLatencySamples()) / kRate;
                        std::cout << "     note-on " << meta.getMessage().getNoteNumber() << " at " << at << " s" << std::endl;
                    }
                sent += kBlock;
                fill = 0;
            }
        }
    }
    return noteOns;
}

// Feeds an impulse with monitoring on and returns how many samples later it comes out.
int passThroughDelay(Voice2MidiProcessor& p) {
    juce::AudioBuffer<float> buffer(2, kBlock);
    juce::MidiBuffer midi;
    p.prepareToPlay(kRate, kBlock);
    for (int block = 0; block < 100; ++block) {
        buffer.clear();
        if (block == 0) buffer.setSample(0, 0, 1.0f), buffer.setSample(1, 0, 1.0f);
        p.processBlock(buffer, midi);
        for (int i = 0; i < kBlock; ++i)
            if (buffer.getSample(0, i) > 0.5f) return block * kBlock + i;
    }
    return -1;
}

void checkProcessor() {
    Voice2MidiProcessor p;
    p.prepareToPlay(kRate, kBlock);
    auto* live = p.params().getParameter("live");
    check(live != nullptr && live->isAutomatable(), "'live' parameter exists and is automatable");
    if (live == nullptr) return;
    check(live->getValue() < 0.5f, "default is Studio");

    const int studio = p.getLatencySamples();
    check(studio > 0, "Studio reports latency: " + juce::String(studio) + " samples");
    setParam(p, "live", 1);
    pump();
    check(p.getLatencySamples() == 0 && p.engine().settings().live, "Live reports latency: " + juce::String(p.getLatencySamples()));

    juce::MemoryBlock liveState;
    p.getStateInformation(liveState);
    setParam(p, "live", 0);
    pump();
    check(p.getLatencySamples() == studio, "back to Studio restores latency");
    p.setStateInformation(liveState.getData(), static_cast<int>(liveState.getSize()));
    pump();
    check(live->getValue() > 0.5f && p.getLatencySamples() == 0, "a saved Live session loads as Live");

    // An old session has no 'live' entry. Load one while the plugin is in Live.
    auto old = p.params().copyState();
    old.removeChild(old.getChildWithProperty("id", "live"), nullptr);
    juce::MemoryBlock oldState;
    juce::AudioProcessor::copyXmlToBinary(*old.createXml(), oldState);
    check(!old.getChildWithProperty("id", "live").isValid(), "test state has no 'live' entry");
    p.setStateInformation(oldState.getData(), static_cast<int>(oldState.getSize()));
    pump();
    check(live->getValue() < 0.5f && p.getLatencySamples() == studio, "an old session loads as Studio");

    for (int mode = 0; mode < 2; ++mode) {
        setParam(p, "live", static_cast<float>(mode));
        pump();
        const int delay = passThroughDelay(p);
        check(delay == p.getLatencySamples(), juce::String(mode ? "Live" : "Studio") + " pass-through delay " +
                                                  juce::String(delay) + " equals reported latency");
        p.prepareToPlay(kRate, kBlock);
        const int notes = sing(p);
        check(notes > 0, juce::String(mode ? "Live" : "Studio") + " note-ons for the 4-note phrase: " + juce::String(notes));
    }
}

// Interrupts a held note by switching mode or bypassing; nothing may stay on.
void checkNoStuckNotes(int startMode, bool bypass) {
    Voice2MidiProcessor p;
    setParam(p, "live", static_cast<float>(startMode));
    p.prepareToPlay(kRate, kBlock);
    juce::AudioBuffer<float> buffer(2, kBlock);
    juce::MidiBuffer midi;
    int sounding[16][128] = {};
    int ons = 0, sample = 0;
    auto run = [&](int blocks, bool sung, bool bypassed) {
        for (int b = 0; b < blocks; ++b) {
            for (int i = 0; i < kBlock; ++i, ++sample) {
                const auto ph = juce::MathConstants<double>::twoPi * 220.0 * sample / kRate;
                const float x = sung ? static_cast<float>(0.3 * std::sin(ph) + 0.1 * std::sin(2 * ph)) : 0.0f;
                buffer.setSample(0, i, x);
                buffer.setSample(1, i, x);
            }
            if (bypassed) p.processBlockBypassed(buffer, midi);
            else p.processBlock(buffer, midi);
            for (const auto meta : midi) {
                const auto m = meta.getMessage();
                if (m.isNoteOn()) ++ons, sounding[m.getChannel() - 1][m.getNoteNumber()] = 1;
                if (m.isNoteOff()) sounding[m.getChannel() - 1][m.getNoteNumber()] = 0;
            }
        }
    };
    auto held = [&] {
        int n = 0;
        for (auto& ch : sounding)
            for (int s : ch) n += s;
        return n;
    };
    const juce::String what = juce::String(startMode ? "Live" : "Studio") + (bypass ? " bypass" : " mode switch") + " mid-note";
    run(100, true, false);
    check(held() == 1, what + ": a note is sounding first");
    if (bypass) {
        run(2, true, true);
        check(held() == 0, what + " ends the note (note-ons " + juce::String(ons) + ")");
        run(100, true, false);
        check(held() == 1, what + ": notes resume afterwards");
    } else {
        setParam(p, "live", static_cast<float>(1 - startMode));
        pump();
        run(2, false, false);
        check(held() == 0, what + " ends the note (note-ons " + juce::String(ons) + ")");
    }
}

void save(juce::Component& c, const juce::File& file) {
    const auto image = c.createComponentSnapshot(c.getLocalBounds());
    file.deleteFile();
    juce::FileOutputStream out(file);
    check(out.openedOk() && juce::PNGImageFormat().writeImageToStream(image, out), "wrote " + file.getFileName());
}

void snapshots(const juce::File& folder) {
    for (int mode = 0; mode < 2; ++mode) {
        Voice2MidiProcessor p;
        setParam(p, "live", static_cast<float>(mode));
        p.prepareToPlay(kRate, kBlock);
        std::unique_ptr<juce::AudioProcessorEditor> editor(p.createEditor());
        sing(p);
        pump();  // lets the editor's timer read the engine

        juce::TabbedComponent* tabs = nullptr;
        for (auto* child : editor->getChildren())
            if (auto* t = dynamic_cast<juce::TabbedComponent*>(child)) tabs = t;
        check(tabs != nullptr, "editor has tabs");
        if (tabs == nullptr) return;

        auto* limits = editor->getConstrainer();
        const juce::Point<int> sizes[] = {{editor->getWidth(), editor->getHeight()},
                                          {limits->getMinimumWidth(), limits->getMinimumHeight()}};
        const char* sizeNames[] = {"default", "min"};
        for (int s = 0; s < 2; ++s) {
            editor->setSize(sizes[s].x, sizes[s].y);
            for (int i = 0; i < tabs->getNumTabs(); ++i) {
                tabs->setCurrentTabIndex(i);
                save(*editor, folder.getChildFile(juce::String(mode ? "live" : "studio") + "_" + sizeNames[s] + "_" +
                                                  tabs->getTabNames()[i].replaceCharacter(' ', '_') + ".png"));
            }
        }
    }
}

}  // namespace

int main(int argc, char** argv) {
    if (argc != 2) {
        std::cerr << "usage: editor_snapshot <output-folder>" << std::endl;
        return 2;
    }
    const juce::ScopedJuceInitialiser_GUI gui;
    const auto folder = juce::File::getCurrentWorkingDirectory().getChildFile(juce::String::fromUTF8(argv[1]));
    if (!folder.createDirectory()) {
        std::cerr << "cannot create " << folder.getFullPathName() << std::endl;
        return 2;
    }
    checkProcessor();
    for (int mode = 0; mode < 2; ++mode)
        for (bool bypass : {false, true}) checkNoStuckNotes(mode, bypass);
    snapshots(folder);
    std::cout << failures << " failure(s)" << std::endl;
    return failures == 0 ? 0 : 1;
}
