#include "PluginProcessor.h"
#if ! RUST_NO_WEBVIEW
 #include "WebEditor.h"
#endif

using namespace juce;

static const int kAgeBars[] = { 4, 8, 16, 32, 64 };

AudioProcessorValueTreeState::ParameterLayout RustProcessor::createLayout()
{
    using F = AudioParameterFloat;
    using A = AudioParameterFloatAttributes;
    using C = AudioParameterChoice;
    std::vector<std::unique_ptr<RangedAudioParameter>> p;
    auto pct = A().withLabel ("%").withStringFromValueFunction ([] (float v, int) { return String ((int) std::round (v)) + " %"; });
    auto db = A().withLabel ("dB").withStringFromValueFunction ([] (float v, int) { return (v > 0.05f ? "+" : "") + String (v, 1) + " dB"; });
    p.push_back (std::make_unique<F> (ParameterID { "rust", 1 }, "Rust", NormalisableRange<float> (0.0f, 100.0f, 0.1f), 45.0f, pct));
    p.push_back (std::make_unique<F> (ParameterID { "age", 1 }, "Age", NormalisableRange<float> (0.0f, 100.0f, 0.1f), 0.0f, pct));
    p.push_back (std::make_unique<C> (ParameterID { "ageBars", 1 }, "Age Length", StringArray { "4 Bars", "8 Bars", "16 Bars", "32 Bars", "64 Bars" }, 2));
    p.push_back (std::make_unique<C> (ParameterID { "key", 1 }, "Key", StringArray { "C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B" }, 5));
    p.push_back (std::make_unique<F> (ParameterID { "mix", 1 }, "Mix", NormalisableRange<float> (0.0f, 100.0f, 0.1f), 100.0f, pct));
    p.push_back (std::make_unique<F> (ParameterID { "output", 1 }, "Output", NormalisableRange<float> (-24.0f, 12.0f, 0.1f), 0.0f, db));
    return { p.begin(), p.end() };
}

RustProcessor::RustProcessor()
    : AudioProcessor (BusesProperties().withInput ("Input", AudioChannelSet::stereo(), true)
                                       .withOutput ("Output", AudioChannelSet::stereo(), true)),
      apvts (*this, nullptr, "RUST", createLayout())
{
    pRust = apvts.getRawParameterValue ("rust"); pAge = apvts.getRawParameterValue ("age"); pAgeBars = apvts.getRawParameterValue ("ageBars");
    pKey = apvts.getRawParameterValue ("key");   pMix = apvts.getRawParameterValue ("mix"); pOut = apvts.getRawParameterValue ("output");
}

bool RustProcessor::isBusesLayoutSupported (const BusesLayout& l) const
{
    const auto out = l.getMainOutputChannelSet();
    if (out != AudioChannelSet::mono() && out != AudioChannelSet::stereo()) return false;
    return l.getMainInputChannelSet() == out;
}

void RustProcessor::prepareToPlay (double sampleRate, int)
{
    engine.prepare (sampleRate, jmax (1, getTotalNumOutputChannels()));
    setLatencySamples (0);
}

void RustProcessor::processBlock (AudioBuffer<float>& buffer, MidiBuffer&)
{
    ScopedNoDenormals noDenormals;
    for (int c = getTotalNumInputChannels(); c < getTotalNumOutputChannels(); ++c) buffer.clear (c, 0, buffer.getNumSamples());
    bool ppqValid = false;
    double ppq = 0.0;
    if (auto* ph = getPlayHead())
        if (auto pos = ph->getPosition())
        {
            if (auto bpm = pos->getBpm()) lastBpm = *bpm;
            if (auto q = pos->getPpqPosition(); q && pos->getIsPlaying()) { ppqValid = true; ppq = *q; }
        }
    bpmForUi.store (lastBpm);
    rust::Params p;
    p.rust = pRust->load() * 0.01f;
    p.age = pAge->load() * 0.01f;
    p.ageBars = kAgeBars[jlimit (0, 4, (int) pAgeBars->load())];
    p.bpm = (float) lastBpm;
    p.ppqValid = ppqValid;
    p.ppqAtBlock = ppq;
    p.keyHz = (float) (130.8128 * std::pow (2.0, (int) pKey->load() / 12.0));   // ottava 3 (F = 174.6 Hz), come BOUNCE
    p.mix = pMix->load() * 0.01f;
    p.outDb = pOut->load();
    engine.setParams (p);
    engine.process (buffer.getArrayOfWritePointers(), buffer.getNumChannels(), buffer.getNumSamples());
}

void RustProcessor::getStateInformation (MemoryBlock& destData)
{
    auto state = apvts.copyState();
    state.setProperty ("stateVersion", 1, nullptr);
    state.setProperty ("preset", presetIndex.load(), nullptr);
    if (auto xml = state.createXml()) copyXmlToBinary (*xml, destData);
}

void RustProcessor::setStateInformation (const void* data, int sizeInBytes)
{
    auto xml = getXmlFromBinary (data, sizeInBytes);
    if (xml == nullptr || ! xml->hasTagName (apvts.state.getType())) return;
    auto tree = ValueTree::fromXml (*xml);
    for (auto* prm : getParameters())
        if (auto* r = dynamic_cast<RangedAudioParameter*> (prm))
        {
            bool found = false;
            for (const auto& child : tree)
                if (child.hasType ("PARAM") && child.getProperty ("id").toString() == r->paramID) { found = true; break; }
            if (! found)
            {
                ValueTree pv ("PARAM");
                pv.setProperty ("id", r->paramID, nullptr);
                pv.setProperty ("value", r->convertFrom0to1 (r->getDefaultValue()), nullptr);
                tree.appendChild (pv, nullptr);
            }
        }
    presetIndex.store (jlimit (0, numPresets() - 1, (int) tree.getProperty ("preset", 0)));
    apvts.replaceState (tree);
}

AudioProcessorEditor* RustProcessor::createEditor()
{
   #if RUST_NO_WEBVIEW
    return new GenericAudioProcessorEditor (*this);
   #else
    return new WebEditor (*this);
   #endif
}

const std::vector<RustProcessor::Preset>& RustProcessor::factoryPresets()
{
    using V = std::vector<std::pair<String, float>>;
    auto pr = [] (float rust, float age, float bars, float mix) { return V { { "rust", rust }, { "age", age }, { "ageBars", bars }, { "mix", mix }, { "output", 0 } }; };
    static const std::vector<Preset> presets {
        { "INFEED Rust",   pr (45, 0, 2, 100) },
        { "Light Oxide",   pr (20, 0, 2, 100) },
        { "Corroded",      pr (58, 0, 2, 100) },
        { "Crumbling",     pr (88, 0, 2, 100) },
        { "Rust Build 16", pr (8, 100, 2, 100) },
        { "Rust Build 32", pr (15, 90, 3, 100) },
        { "Parallel Rust", pr (75, 0, 2, 45) },
        { "Clean",         pr (0, 0, 2, 100) } };
    return presets;
}

void RustProcessor::applyPreset (int index)
{
    const auto& all = factoryPresets();
    if (index < 0 || index >= (int) all.size()) return;
    presetIndex.store (index);
    for (const auto& [id, value] : all[(size_t) index].values)
        if (auto* par = apvts.getParameter (id))
        {
            par->beginChangeGesture();
            par->setValueNotifyingHost (par->convertTo0to1 (value));
            par->endChangeGesture();
        }
}

AudioProcessor* JUCE_CALLTYPE createPluginFilter() { return new RustProcessor(); }
