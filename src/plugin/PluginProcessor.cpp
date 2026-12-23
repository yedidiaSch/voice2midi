#include "PluginProcessor.h"

#include "PluginEditor.h"

namespace {
const juce::StringArray kDynamicsChoices{"CC11 Expression", "CC2 Breath", "CC7 Volume", "CC1 Modulation", "Channel Pressure"};
constexpr int kDynamicsCC[] = {11, 2, 7, 1, tone::kDynamicsChannelPressure};

struct BufferSink : tone::MidiSink {
    juce::MidiBuffer* out = nullptr;
    int base = 0;
    void add(const std::uint8_t* bytes, int size, int offset) override { out->addEvent(bytes, size, base + offset); }
};

float pf(const juce::AudioProcessorValueTreeState& s, const char* id) { return s.getRawParameterValue(id)->load(); }
}  // namespace

Voice2MidiProcessor::Voice2MidiProcessor()
    : AudioProcessor(BusesProperties()
                         .withInput("Input", juce::AudioChannelSet::stereo(), true)
                         .withOutput("Output", juce::AudioChannelSet::stereo(), true)),
      apvts_(*this, nullptr, "Voice2Midi", createLayout()) {
    // Standalone: the input is usually a mic next to speakers, so don't echo it.
    if (wrapperType == wrapperType_Standalone)
        if (auto* p = apvts_.getParameter("monitor")) p->setValueNotifyingHost(0.0f);
    startTimerHz(20);
}

Voice2MidiProcessor::~Voice2MidiProcessor() { stopTimer(); }

juce::AudioProcessorValueTreeState::ParameterLayout Voice2MidiProcessor::createLayout() {
    using namespace juce;
    AudioProcessorValueTreeState::ParameterLayout l;
    StringArray presets;
    for (const auto& p : tone::kPresets) presets.add(p.name);
    auto ms = AudioParameterFloatAttributes().withLabel("ms");
    auto db = AudioParameterFloatAttributes().withLabel("dB");

    l.add(std::make_unique<AudioParameterChoice>(ParameterID{"preset", 1}, "Instrument", presets, 0));
    l.add(std::make_unique<AudioParameterChoice>(ParameterID{"mode", 1}, "Output Mode", StringArray{"MPE", "Mono"}, 0));
    l.add(std::make_unique<AudioParameterChoice>(ParameterID{"legato", 1}, "Legato", StringArray{"Retrigger", "Glide"}, 0));
    l.add(std::make_unique<AudioParameterFloat>(ParameterID{"a4", 1}, "A4 Reference", NormalisableRange<float>(415.f, 466.f, 0.1f), 440.f,
                                                AudioParameterFloatAttributes().withLabel("Hz")));
    l.add(std::make_unique<AudioParameterInt>(ParameterID{"transpose", 1}, "Transpose", -36, 36, 0));
    l.add(std::make_unique<AudioParameterFloat>(ParameterID{"gate", 1}, "Gate", NormalisableRange<float>(-80.f, -20.f, 0.5f), -50.f, db));
    l.add(std::make_unique<AudioParameterFloat>(ParameterID{"sens", 1}, "Onset Sensitivity", NormalisableRange<float>(0.f, 1.f, 0.01f), 0.5f));
    l.add(std::make_unique<AudioParameterFloat>(ParameterID{"minNote", 1}, "Min Note Length", NormalisableRange<float>(20.f, 200.f, 1.f), 60.f, ms));
    l.add(std::make_unique<AudioParameterFloat>(ParameterID{"strict", 1}, "Note Strictness", NormalisableRange<float>(0.f, 1.f, 0.01f), 0.5f));
    l.add(std::make_unique<AudioParameterFloat>(ParameterID{"gap", 1}, "Gap Bridging", NormalisableRange<float>(10.f, 200.f, 1.f), 40.f, ms));
    l.add(std::make_unique<AudioParameterFloat>(ParameterID{"velMin", 1}, "Velocity Floor", NormalisableRange<float>(-70.f, -10.f, 0.5f), -40.f, db));
    l.add(std::make_unique<AudioParameterFloat>(ParameterID{"velMax", 1}, "Velocity Ceiling", NormalisableRange<float>(-40.f, 0.f, 0.5f), -6.f, db));
    l.add(std::make_unique<AudioParameterFloat>(ParameterID{"velCurve", 1}, "Velocity Curve", NormalisableRange<float>(0.3f, 3.f, 0.01f, 0.5f), 1.f));
    l.add(std::make_unique<AudioParameterFloat>(ParameterID{"dynMin", 1}, "Dynamics Floor", NormalisableRange<float>(-80.f, -20.f, 0.5f), -50.f, db));
    l.add(std::make_unique<AudioParameterFloat>(ParameterID{"dynMax", 1}, "Dynamics Ceiling", NormalisableRange<float>(-40.f, 0.f, 0.5f), -6.f, db));
    l.add(std::make_unique<AudioParameterChoice>(ParameterID{"dynDest", 1}, "Mono Dynamics To", kDynamicsChoices, 0));
    l.add(std::make_unique<AudioParameterInt>(ParameterID{"mpeBend", 1}, "MPE Bend Range", 1, 96, 48));
    l.add(std::make_unique<AudioParameterInt>(ParameterID{"monoBend", 1}, "Mono Bend Range", 1, 24, 2));
    l.add(std::make_unique<AudioParameterInt>(ParameterID{"monoCh", 1}, "Mono Channel", 1, 16, 1));
    l.add(std::make_unique<AudioParameterBool>(ParameterID{"sendBend", 1}, "Send Pitch Bend", true));
    l.add(std::make_unique<AudioParameterBool>(ParameterID{"sendDyn", 1}, "Send Dynamics", true));
    l.add(std::make_unique<AudioParameterBool>(ParameterID{"sendTimbre", 1}, "Send Timbre (CC74)", true));
    l.add(std::make_unique<AudioParameterFloat>(ParameterID{"lookahead", 1}, "Lookahead", NormalisableRange<float>(40.f, 200.f, 1.f), 80.f, ms));
    l.add(std::make_unique<AudioParameterBool>(ParameterID{"monitor", 1}, "Pass Audio Through", true));
    // Added after 0.1.0 (version hint 2). Sessions saved without it load the default, Studio.
    l.add(std::make_unique<AudioParameterChoice>(ParameterID{"live", 2}, "Timing Mode", StringArray{"Studio", "Live"}, 0));
    return l;
}

tone::Settings Voice2MidiProcessor::structuralFromParams() const {
    tone::Settings s;
    const int p = juce::jlimit(0, static_cast<int>(std::size(tone::kPresets)) - 1, static_cast<int>(pf(apvts_, "preset")));
    s.minHz = tone::kPresets[p].minHz;
    s.maxHz = tone::kPresets[p].maxHz;
    s.lookaheadMs = pf(apvts_, "lookahead");
    s.live = pf(apvts_, "live") > 0.5f;
    s.rt = runtimeFromParams();
    return s;
}

tone::RuntimeSettings Voice2MidiProcessor::runtimeFromParams() const {
    tone::RuntimeSettings r;
    r.a4Hz = pf(apvts_, "a4");
    r.transpose = static_cast<int>(pf(apvts_, "transpose"));
    r.gateDb = pf(apvts_, "gate");
    r.onsetSensitivity = pf(apvts_, "sens");
    r.minNoteMs = pf(apvts_, "minNote");
    r.gapMs = pf(apvts_, "gap");
    r.strictness = pf(apvts_, "strict");
    r.velMinDb = pf(apvts_, "velMin");
    r.velMaxDb = pf(apvts_, "velMax");
    r.velCurve = pf(apvts_, "velCurve");
    r.dynMinDb = pf(apvts_, "dynMin");
    r.dynMaxDb = pf(apvts_, "dynMax");
    r.mode = pf(apvts_, "mode") < 0.5f ? tone::OutputMode::Mpe : tone::OutputMode::Mono;
    r.legato = pf(apvts_, "legato") < 0.5f ? tone::LegatoMode::Retrigger : tone::LegatoMode::Glide;
    r.mpeBendRange = static_cast<int>(pf(apvts_, "mpeBend"));
    r.monoBendRange = static_cast<int>(pf(apvts_, "monoBend"));
    r.monoChannel = static_cast<int>(pf(apvts_, "monoCh"));
    r.dynamicsCC = kDynamicsCC[juce::jlimit(0, 4, static_cast<int>(pf(apvts_, "dynDest")))];
    r.sendBend = pf(apvts_, "sendBend") > 0.5f;
    r.sendDynamics = pf(apvts_, "sendDyn") > 0.5f;
    r.sendTimbre = pf(apvts_, "sendTimbre") > 0.5f;
    return r;
}

void Voice2MidiProcessor::reconfigure() {
    const auto s = structuralFromParams();
    engine_.prepare(sampleRate_, s);
    lastRt_ = s.rt;
    lastPreset_ = static_cast<int>(pf(apvts_, "preset"));
    lastLookahead_ = s.lookaheadMs;
    lastLive_ = s.live;
    const int L = engine_.latencySamples();
    delay_.setSize(getTotalNumOutputChannels(), L + 1);
    delay_.clear();
    delayPos_ = 0;
    setLatencySamples(L);
}

void Voice2MidiProcessor::prepareToPlay(double sampleRate, int samplesPerBlock) {
    sampleRate_ = sampleRate;
    maxBlock_ = samplesPerBlock;
    mono_.setSize(1, samplesPerBlock);
    reconfigure();
}

void Voice2MidiProcessor::timerCallback() {
    if (sampleRate_ <= 0) return;
    const bool live = pf(apvts_, "live") > 0.5f;
    // Live ignores Lookahead, so editing it there must not cut the sounding note.
    const bool lookaheadChanged = !live && std::abs(pf(apvts_, "lookahead") - lastLookahead_) > 0.5f;
    if (static_cast<int>(pf(apvts_, "preset")) == lastPreset_ && live == lastLive_ && !lookaheadChanged) return;
    suspendProcessing(true);  // waits for the audio callback to finish
    reconfigure();
    suspendProcessing(false);
}

bool Voice2MidiProcessor::isBusesLayoutSupported(const BusesLayout& layouts) const {
    const auto in = layouts.getMainInputChannelSet(), out = layouts.getMainOutputChannelSet();
    const bool okIn = in == juce::AudioChannelSet::mono() || in == juce::AudioChannelSet::stereo();
    const bool okOut = out == juce::AudioChannelSet::mono() || out == juce::AudioChannelSet::stereo();
    return okIn && okOut;
}

void Voice2MidiProcessor::processBlock(juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi) {
    juce::ScopedNoDenormals noDenormals;
    midi.clear();
    bypassed_ = false;

    const auto rt = runtimeFromParams();
    if (!(rt == lastRt_)) {
        lastRt_ = rt;
        engine_.setRuntime(rt);
    }

    const int numIn = getTotalNumInputChannels(), numOut = getTotalNumOutputChannels();
    const int n = buffer.getNumSamples();
    BufferSink sink;
    sink.out = &midi;

    // Process in chunks no larger than the prepared block (hosts may exceed it).
    for (int start = 0; start < n; start += maxBlock_) {
        const int len = std::min(maxBlock_, n - start);
        float* m = mono_.getWritePointer(0);
        if (numIn == 0) juce::FloatVectorOperations::clear(m, len);
        else {
            juce::FloatVectorOperations::copy(m, buffer.getReadPointer(0, start), len);
            for (int c = 1; c < numIn; ++c) juce::FloatVectorOperations::add(m, buffer.getReadPointer(c, start), len);
            if (numIn > 1) juce::FloatVectorOperations::multiply(m, 1.0f / static_cast<float>(numIn), len);
        }
        sink.base = start;
        engine_.process(m, len, sink);
    }

    passThrough(buffer, pf(apvts_, "monitor") > 0.5f);
}

void Voice2MidiProcessor::processBlockBypassed(juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi) {
    juce::ScopedNoDenormals noDenormals;
    midi.clear();
    if (!bypassed_) {
        bypassed_ = true;
        engine_.reset();  // queues the note-offs; real-time safe
    }
    BufferSink sink;
    sink.out = &midi;
    const int n = buffer.getNumSamples();
    for (int start = 0; start < n; start += maxBlock_) {
        const int len = std::min(maxBlock_, n - start);
        mono_.clear(0, 0, len);  // silence: nothing new starts
        sink.base = start;
        engine_.process(mono_.getReadPointer(0), len, sink);
    }
    passThrough(buffer, true);
}

// Audio pass-through, delayed by the reported latency so it stays aligned.
void Voice2MidiProcessor::passThrough(juce::AudioBuffer<float>& buffer, bool audible) {
    const int numIn = getTotalNumInputChannels(), numOut = getTotalNumOutputChannels();
    const int n = buffer.getNumSamples();
    const int dlen = delay_.getNumSamples();
    // Descending order: an output fed from a lower input channel reads it
    // before that channel is overwritten in place.
    for (int c = numOut - 1; c >= 0; --c) {
        float* io = buffer.getWritePointer(c);
        const float* src = buffer.getReadPointer(std::min(c, std::max(0, numIn - 1)));
        float* d = delay_.getWritePointer(c);
        int pos = delayPos_;
        for (int i = 0; i < n; ++i) {
            const float x = numIn > 0 ? src[i] : 0.0f;
            d[pos] = x;  // write first: a ring of L+1 then delays by exactly L, also L = 0
            if (++pos == dlen) pos = 0;
            const float y = d[pos];
            io[i] = audible ? y : 0.0f;
        }
    }
    delayPos_ = dlen > 0 ? (delayPos_ + n) % dlen : 0;
}

juce::AudioProcessorEditor* Voice2MidiProcessor::createEditor() { return new Voice2MidiEditor(*this); }

void Voice2MidiProcessor::getStateInformation(juce::MemoryBlock& destData) {
    if (auto xml = apvts_.copyState().createXml()) copyXmlToBinary(*xml, destData);
}

void Voice2MidiProcessor::setStateInformation(const void* data, int sizeInBytes) {
    if (auto xml = getXmlFromBinary(data, sizeInBytes))
        if (xml->hasTagName(apvts_.state.getType())) apvts_.replaceState(juce::ValueTree::fromXml(*xml));
}

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter() { return new Voice2MidiProcessor(); }
