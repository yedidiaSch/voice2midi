#pragma once
// Factory presets for the plugin: playing-style settings only. Routing and
// calibration (mode, channel, bend ranges, gate, tuning, transpose, instrument,
// monitoring) belong to the user's setup and are never touched.
#include <juce_audio_processors/juce_audio_processors.h>

#include <cmath>
#include <iterator>

namespace v2m_ui {

inline constexpr const char* kPresetParamIds[] = {"strict",   "legato",   "sens",    "minNote",   "gap",
                                                  "velCurve", "sendBend", "sendDyn", "sendTimbre"};
inline constexpr std::size_t kNumPresetParams = std::size(kPresetParamIds);

struct FactoryPreset {
    const char* name;
    float values[kNumPresetParams];  // plain values, in kPresetParamIds order
};

inline constexpr FactoryPreset kFactoryPresets[] = {
    //                 strict legato sens  minNote gap  curve bend dyn  timbre
    {"Default", {0.50f, 0, 0.50f, 60, 40, 1.0f, 1, 1, 1}},
    {"Expressive", {0.20f, 0, 0.45f, 70, 60, 1.0f, 1, 1, 1}},
    {"Glide / Slides", {0.50f, 1, 0.40f, 60, 60, 1.0f, 1, 1, 1}},
    {"Tight Notes", {0.85f, 0, 0.60f, 60, 40, 1.0f, 1, 1, 1}},
    {"Soft Singer", {0.50f, 0, 0.50f, 60, 60, 0.6f, 1, 1, 1}},
    {"Keys (no pitch bend)", {0.85f, 0, 0.60f, 70, 40, 1.0f, 0, 1, 0}},
};
inline constexpr int kNumFactoryPresets = static_cast<int>(std::size(kFactoryPresets));

// Message thread only.
inline void applyFactoryPreset(juce::AudioProcessorValueTreeState& state, int index) {
    if (index < 0 || index >= kNumFactoryPresets) return;
    for (std::size_t i = 0; i < kNumPresetParams; ++i)
        if (auto* p = state.getParameter(kPresetParamIds[i])) {
            p->beginChangeGesture();
            p->setValueNotifyingHost(p->convertTo0to1(kFactoryPresets[index].values[i]));
            p->endChangeGesture();
        }
}

// The preset the current values correspond to, or -1 ("Custom").
inline int matchingFactoryPreset(const juce::AudioProcessorValueTreeState& state) {
    for (int n = 0; n < kNumFactoryPresets; ++n) {
        bool same = true;
        for (std::size_t i = 0; i < kNumPresetParams && same; ++i) {
            const float v = state.getRawParameterValue(kPresetParamIds[i])->load();
            same = std::abs(v - kFactoryPresets[n].values[i]) < 0.006f;
        }
        if (same) return n;
    }
    return -1;
}

}  // namespace v2m_ui
