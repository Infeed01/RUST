#include "PluginProcessor.h"
#if ! RUST_NO_WEBVIEW
 #include "WebEditor.h"
#endif

using namespace juce;

static const int kAgeBars[] = { 4, 8, 16, 32, 64 };
static const float kSubHz[] = { 0.0f, 60.0f, 90.0f, 120.0f };
// moduli della catena, nello stesso ordine di rust::Mod
static const char* const kModIds[] = { "ox", "co", "cr", "hollow", "fold", "bite", "rattle" };
static const char* const kModNames[] = { "Oxidation", "Corrosion", "Crumble", "Hollow", "Fold", "Bite", "Rattle" };
static const char* const kModShort[] = { "OX", "CO", "CR", "HO", "FO", "BI", "RA" };
static juce::String orderText (int idx)
{
    const auto o = rust::indexToOrder (idx);
    juce::StringArray s;
    for (int m : o) s.add (kModShort[m]);
    return s.joinIntoString (">");
}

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
    p.push_back (std::make_unique<C> (ParameterID { "subLock", 1 }, "Sub Lock", StringArray { "Off", "60 Hz", "90 Hz", "120 Hz" }, 2));
    p.push_back (std::make_unique<F> (ParameterID { "track", 3 }, "Pitch Track", NormalisableRange<float> (0.0f, 100.0f, 0.1f), 60.0f, pct));
    p.push_back (std::make_unique<F> (ParameterID { "spread", 3 }, "Spread", NormalisableRange<float> (0.0f, 100.0f, 0.1f), 30.0f, pct));
    p.push_back (std::make_unique<F> (ParameterID { "punch", 3 }, "Punch", NormalisableRange<float> (0.0f, 100.0f, 0.1f), 0.0f, pct));
    p.push_back (std::make_unique<F> (ParameterID { "room", 3 }, "Room", NormalisableRange<float> (0.0f, 100.0f, 0.1f), 0.0f, pct));
    p.push_back (std::make_unique<C> (ParameterID { "roomType", 4 }, "Room Type", StringArray { "Metal", "Tank", "Pipe", "Container", "Warehouse" }, 0));
    p.push_back (std::make_unique<F> (ParameterID { "roomWidth", 5 }, "Room Width", NormalisableRange<float> (0.0f, 200.0f, 0.1f), 100.0f, pct));
    p.push_back (std::make_unique<F> (ParameterID { "roomPitch", 5 }, "Room Pitch", NormalisableRange<float> (-12.0f, 12.0f, 0.01f), 0.0f,
        A().withLabel ("st").withStringFromValueFunction ([] (float v, int) { return (v > 0.005f ? "+" : "") + String (v, 1) + " st"; })));
    for (int m = 0; m < rust::kMods; ++m)
    {
        p.push_back (std::make_unique<AudioParameterBool> (ParameterID { String ("on_") + kModIds[m], 1 }, String (kModNames[m]) + " On", m < 3));
        p.push_back (std::make_unique<F> (ParameterID { String ("amt_") + kModIds[m], 1 }, String (kModNames[m]) + " Amount", NormalisableRange<float> (0.0f, 100.0f, 0.1f), 100.0f, pct));
    }
    p.push_back (std::make_unique<AudioParameterInt> (ParameterID { "order", 2 }, "Chain Order", 0, rust::kNumOrders - 1, rust::classicOrderIndex(),
        AudioParameterIntAttributes().withStringFromValueFunction ([] (int v, int) { return orderText (v); })
                                     .withValueFromStringFunction ([] (const String& t)
                                     {
                                         // accetta "OX>HO>FO>..." oppure il numero
                                         auto parts = StringArray::fromTokens (t.toUpperCase(), "> ,-", "");
                                         parts.removeEmptyStrings();
                                         if (parts.size() == rust::kMods)
                                         {
                                             std::array<int, rust::kMods> o {}; bool used[rust::kMods] {};
                                             for (int i = 0; i < rust::kMods; ++i)
                                             {
                                                 int m = -1;
                                                 for (int k = 0; k < rust::kMods; ++k) if (parts[i] == kModShort[k]) m = k;
                                                 if (m < 0 || used[m]) return rust::classicOrderIndex();
                                                 used[m] = true; o[(size_t) i] = m;
                                             }
                                             return rust::orderToIndex (o);
                                         }
                                         return jlimit (0, rust::kNumOrders - 1, t.getIntValue());
                                     })));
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
    pSub = apvts.getRawParameterValue ("subLock");
    pOrder = apvts.getRawParameterValue ("order");
    pTrack = apvts.getRawParameterValue ("track"); pSpread = apvts.getRawParameterValue ("spread");
    pPunch = apvts.getRawParameterValue ("punch"); pRoom = apvts.getRawParameterValue ("room"); pRoomType = apvts.getRawParameterValue ("roomType");
    pRoomWidth = apvts.getRawParameterValue ("roomWidth"); pRoomPitch = apvts.getRawParameterValue ("roomPitch");
    for (int m = 0; m < rust::kMods; ++m)
    {
        pOn[(size_t) m] = apvts.getRawParameterValue (String ("on_") + kModIds[m]);
        pAmt[(size_t) m] = apvts.getRawParameterValue (String ("amt_") + kModIds[m]);
    }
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
    p.subLockHz = kSubHz[jlimit (0, 3, (int) pSub->load())];
    for (int m = 0; m < rust::kMods; ++m) { p.on[(size_t) m] = pOn[(size_t) m]->load() > 0.5f; p.amt[(size_t) m] = pAmt[(size_t) m]->load() * 0.01f; }
    p.track = pTrack->load() * 0.01f; p.spread = pSpread->load() * 0.01f;
    p.punch = pPunch->load() * 0.01f; p.room = pRoom->load() * 0.01f; p.roomType = (int) pRoomType->load(); p.roomWidth = pRoomWidth->load() * 0.01f; p.roomPitch = pRoomPitch->load();
    p.order = rust::indexToOrder ((int) std::lround (pOrder->load()));
    p.mix = pMix->load() * 0.01f;
    p.outDb = pOut->load();
    engine.setParams (p);
    engine.process (buffer.getArrayOfWritePointers(), buffer.getNumChannels(), buffer.getNumSamples());
}

void RustProcessor::getStateInformation (MemoryBlock& destData)
{
    auto state = apvts.copyState();
    state.setProperty ("stateVersion", 3, nullptr);
    state.setProperty ("preset", presetIndex.load(), nullptr);
    if (auto xml = state.createXml()) copyXmlToBinary (*xml, destData);
}

void RustProcessor::setStateInformation (const void* data, int sizeInBytes)
{
    auto xml = getXmlFromBinary (data, sizeInBytes);
    if (xml == nullptr || ! xml->hasTagName (apvts.state.getType())) return;
    auto tree = ValueTree::fromXml (*xml);
    const int ver = (int) tree.getProperty ("stateVersion", 1);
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
                float val = r->convertFrom0to1 (r->getDefaultValue());
                // progetti salvati prima della 0.3: lastra e tubo restano fermi sulla Key e non scordati, come allora
                if (ver < 3 && (r->paramID == "track" || r->paramID == "spread")) val = 0.0f;
                pv.setProperty ("value", val, nullptr);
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
    // mods: 7 lettere, una per modulo nell'ordine Ox Co Cr Hollow Fold Bite Rattle (1 = acceso)
    // order: 7 lettere, l'ordine della catena (O=Ox C=Co R=Crumble H=Hollow F=Fold B=Bite T=Rattle)
    auto ord = [] (const char* o)
    {
        const char* key = "OCRHFBT";
        std::array<int, rust::kMods> a {};
        for (int i = 0; i < rust::kMods; ++i) for (int m = 0; m < rust::kMods; ++m) if (o[i] == key[m]) a[(size_t) i] = m;
        return (float) rust::orderToIndex (a);
    };
    auto with = [] (V v, std::initializer_list<std::pair<const char*, float>> over)
    {
        for (auto& [id, val] : over) for (auto& kv : v) if (kv.first == id) kv.second = val;
        return v;
    };
    auto pr = [ord] (float rust, float age, float bars, float mix, const char* mods, float sub = 2, const char* order = "OHFBCTR")
    {
        V v { { "rust", rust }, { "age", age }, { "ageBars", bars }, { "mix", mix }, { "output", 0 }, { "subLock", sub }, { "order", ord (order) },
             { "track", 60 }, { "spread", 30 }, { "punch", 0 }, { "room", 0 }, { "roomType", 0 }, { "roomWidth", 100 }, { "roomPitch", 0 } };
        for (int m = 0; m < rust::kMods; ++m)
        {
            v.push_back ({ String ("on_") + kModIds[m], mods[m] == '1' ? 1.0f : 0.0f });
            v.push_back ({ String ("amt_") + kModIds[m], 100.0f });
        }
        return v;
    };
    static const std::vector<Preset> presets {
        { "INFEED Rust",   pr (45, 0, 2, 100, "1110000") },
        { "Light Oxide",   pr (20, 0, 2, 100, "1110000") },
        { "Corroded",      pr (58, 0, 2, 100, "1110000") },
        { "Crumbling",     pr (88, 0, 2, 100, "1110000") },
        { "Full Chain",    pr (62, 0, 2, 100, "1111111") },
        { "Hollow Pipe",   pr (50, 0, 2, 100, "1101000") },
        { "Folded Steel",  pr (55, 0, 2, 100, "1100100") },
        { "Rattle & Bite", pr (60, 0, 2, 100, "0100011") },
        { "Rust Build 16", pr (8, 100, 2, 100, "1110000") },
        { "Rust Build 32", pr (15, 90, 3, 100, "1111100") },
        { "Parallel Rust", pr (75, 0, 2, 45, "1110000") },
        { "Full Range",    pr (70, 0, 2, 100, "1110000", 0) },
        { "Clean",         pr (0, 0, 2, 100, "1110000") },
        // dalla 0.2: cambiano l'ordine della catena (in fondo, così i progetti vecchi tengono il nome giusto del preset)
        { "Reverse Rust",  pr (62, 0, 2, 100, "1111111", 2, "RTCBFHO") },
        { "Crumble First", pr (70, 0, 2, 100, "1110110", 2, "RCOBFHT") },
        { "Bite Into Fold",pr (58, 0, 2, 100, "1100110", 2, "BFOCHTR") },
        { "Pipe Grinder",  pr (55, 0, 2, 100, "1101101", 2, "CTHOFBR") },
        // dalla 0.3: Punch, Room, Pitch Track, Spread
        { "Rust Room",     with (pr (55, 0, 2, 100, "1111000"), { { "room", 45 }, { "spread", 55 } }) },
        { "Punch Keeper",  with (pr (88, 0, 2, 100, "1110110"), { { "punch", 75 } }) },
        { "Bent Bell",     with (pr (40, 0, 2, 100, "1101000"), { { "track", 100 }, { "spread", 80 }, { "room", 20 } }) },
        // dalla 0.4: tipi di Room
        { "Steel Tank",    with (pr (50, 0, 2, 100, "1110000"), { { "room", 40 }, { "roomType", 1 } }) },
        { "Pipe Echo",     with (pr (45, 0, 2, 100, "1101000"), { { "room", 45 }, { "roomType", 2 }, { "track", 80 } }) },
        { "Container",     with (pr (60, 0, 2, 100, "1110100"), { { "room", 50 }, { "roomType", 3 } }) },
        { "Warehouse",     with (pr (55, 0, 2, 100, "1110000"), { { "room", 35 }, { "roomType", 4 }, { "punch", 40 } }) } };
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
