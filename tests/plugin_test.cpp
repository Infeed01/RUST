// Test del plugin completo senza DAW: preset, stato, ponte web, mono/stereo, trasporto.
#include "../Source/PluginProcessor.h"
#include "../Source/UiBridge.h"
#include <cstdio>

static int fails = 0;
static void check (bool ok, const char* what) { std::printf ("%s %s\n", ok ? "OK  " : "FAIL", what); if (! ok) ++fails; }
static float v (RustProcessor& p, const char* id) { return p.apvts.getRawParameterValue (id)->load(); }
static void setP (RustProcessor& p, const char* id, float val) { auto* par = p.apvts.getParameter (id); par->setValueNotifyingHost (par->convertTo0to1 (val)); }

struct Head : juce::AudioPlayHead
{
    double ppq = 0; bool playing = true;
    juce::Optional<PositionInfo> getPosition() const override
    { PositionInfo i; i.setBpm (140.0); i.setIsPlaying (playing); i.setPpqPosition (ppq); return i; }
};

static double renderDiff (RustProcessor& p, int channels, bool playing = true)
{
    const double sr = 48000; const int B = 480, N = B * 200, beat = (int) (sr * 60 / 140);
    Head head; head.playing = playing; p.setPlayHead (&head);
    p.setPlayConfigDetails (channels, channels, sr, B);
    p.prepareToPlay (sr, B);
    juce::AudioBuffer<float> buf (channels, B); juce::MidiBuffer m;
    double ph = 0, worst = 0;
    for (int s = 0; s < N; s += B)
    {
        head.ppq = s * 140.0 / 60.0 / sr;
        std::vector<float> in ((size_t) B);
        for (int i = 0; i < B; ++i)
        {
            const int k = (s + i) % beat; const double t = k / sr;
            ph += 2 * juce::MathConstants<double>::pi * (48 + 260 * std::exp (-t * 45)) / sr;
            in[(size_t) i] = (float) (0.8 * std::sin (ph) * std::exp (-t * 8));
            for (int c = 0; c < channels; ++c) buf.setSample (c, i, in[(size_t) i]);
        }
        p.processBlock (buf, m);
        for (int i = 0; i < B; ++i)
        {
            if (! std::isfinite (buf.getSample (0, i))) return 1e9;
            worst = std::max (worst, (double) std::abs (buf.getSample (0, i) - in[(size_t) i]));
        }
    }
    p.setPlayHead (nullptr);
    return worst;
}

int main()
{
    juce::ScopedJuceInitialiser_GUI init;
    {
        RustProcessor p;
        check (std::abs (v (p, "rust") - 45) < 0.01f && p.getPresetIndex() == 0, "si apre su INFEED Rust (45%)");
        check (renderDiff (p, 2) > 0.05, "la ruggine cambia il suono");
        setP (p, "rust", 0);
        check (renderDiff (p, 2) == 0.0, "Rust 0: il suono passa identico");
        check ((int) v (p, "subLock") == 2 && v (p, "on_ox") > 0.5f && v (p, "on_fold") < 0.5f, "Sub Lock 90 Hz e solo i tre stadi accesi di default");
    }
    {
        RustProcessor p;
        for (int i = 0; i < RustProcessor::numPresets(); ++i)
        {
            p.applyPreset (i);
            check (renderDiff (p, 2) < 3.0, ("preset " + RustProcessor::presetName (i) + ": suona senza esplodere").toRawUTF8());
        }
    }
    {
        RustProcessor a; a.applyPreset (3); setP (a, "age", 42); setP (a, "key", 9); setP (a, "on_bite", 1); setP (a, "amt_bite", 33);
        juce::MemoryBlock mb; a.getStateInformation (mb);
        RustProcessor b; b.setStateInformation (mb.getData(), (int) mb.getSize());
        check (std::abs (v (b, "age") - 42) < 0.2f && (int) v (b, "key") == 9 && std::abs (v (b, "rust") - 88) < 0.2f && v (b, "on_bite") > 0.5f && std::abs (v (b, "amt_bite") - 33) < 0.2f && b.getPresetIndex() == 3, "salvataggio e ricarica del progetto");
    }
    {
        RustProcessor p;
        check (renderDiff (p, 1) > 0.05, "funziona in mono");
        check (renderDiff (p, 2, false) > 0.05, "funziona a trasporto fermo");
    }
    {
        RustProcessor p; UiBridge br (p);
        const auto init = br.makeInit();
        check (init["params"].size() == (int) p.getParameters().size() && init["presets"].size() == RustProcessor::numPresets(), "ponte web: init");
        renderDiff (p, 2);
        const auto tick = br.makeTick();
        check (tick["so"].size() == rust::Engine::kSnapBins && (double) tick["rust"] > 0.4, "ponte web: tick con l'ultimo colpo e la ruggine");
        auto* o = new juce::DynamicObject(); o->setProperty ("t", "set"); o->setProperty ("id", "rust"); o->setProperty ("n", 0.5);
        br.handle (juce::var (o));
        check (std::abs (v (p, "rust") - 50) < 0.1f, "ponte web: set di un parametro");
        auto* o2 = new juce::DynamicObject(); o2->setProperty ("t", "set"); o2->setProperty ("id", "rust"); o2->setProperty ("n", "boom");
        br.handle (juce::var (o2));
        check (std::abs (v (p, "rust") - 50) < 0.1f, "ponte web: messaggio malformato ignorato");
        auto* o3 = new juce::DynamicObject(); o3->setProperty ("t", "preset"); o3->setProperty ("i", 3);
        br.handle (juce::var (o3));
        check (p.getPresetIndex() == 3 && std::abs (v (p, "rust") - 88) < 0.2f, "ponte web: cambio preset");
    }
    {
        RustProcessor p;
        auto* par = p.apvts.getParameter ("order");
        check ((int) v (p, "order") == rust::classicOrderIndex() && par->getCurrentValueAsText() == "OX>HO>FO>BI>CO>RA>CR", "ordine della catena: Classic di default");
        check ((int) std::lround (par->convertFrom0to1 (par->getValueForText ("CR>RA>CO>BI>FO>HO>OX"))) == rust::orderToIndex ({ 2, 6, 1, 5, 4, 3, 0 }), "ordine: si scrive anche a lettere");
        setP (p, "rust", 90); for (auto id : { "on_hollow", "on_fold", "on_bite", "on_rattle" }) setP (p, id, 1);
        const double dClassic = renderDiff (p, 2);
        juce::MemoryBlock before; p.getStateInformation (before);
        setP (p, "order", (float) rust::orderToIndex ({ 2, 6, 1, 5, 4, 3, 0 }));
        const double dRev = renderDiff (p, 2);
        check (std::isfinite (dRev) && dRev < 3.0 && std::abs (dRev - dClassic) > 1e-4, "ordine Reverse: suona diverso e non esplode");
        juce::MemoryBlock mb; p.getStateInformation (mb);
        RustProcessor b; b.setStateInformation (mb.getData(), (int) mb.getSize());
        check ((int) v (b, "order") == rust::orderToIndex ({ 2, 6, 1, 5, 4, 3, 0 }), "ordine: salvato e ricaricato col progetto");
        // un progetto salvato prima dell'ordine (senza il parametro) si apre con Classic
        auto xml = juce::AudioProcessor::getXmlFromBinary (before.getData(), (int) before.getSize());
        for (auto* c = xml->getFirstChildElement(); c != nullptr; c = c->getNextElement())
            if (c->getStringAttribute ("id") == "order") { xml->removeChildElement (c, true); break; }
        juce::MemoryBlock old; juce::AudioProcessor::copyXmlToBinary (*xml, old);
        RustProcessor c; setP (c, "order", 17); c.setStateInformation (old.getData(), (int) old.getSize());
        check ((int) v (c, "order") == rust::classicOrderIndex(), "progetti vecchi: l'ordine torna Classic");
        // un progetto della 0.1/0.2 (stateVersion 1, senza i parametri nuovi): Track e Spread a 0, Punch e Room spenti
        auto x2 = juce::AudioProcessor::getXmlFromBinary (before.getData(), (int) before.getSize());
        x2->setAttribute ("stateVersion", 1);
        for (auto id : { "track", "spread", "punch", "room" })
            for (auto* c = x2->getFirstChildElement(); c != nullptr; c = c->getNextElement())
                if (c->getStringAttribute ("id") == id) { x2->removeChildElement (c, true); break; }
        juce::MemoryBlock mb2; juce::AudioProcessor::copyXmlToBinary (*x2, mb2);
        RustProcessor d; d.setStateInformation (mb2.getData(), (int) mb2.getSize());
        check (v (d, "track") < 0.01f && v (d, "spread") < 0.01f && v (d, "punch") < 0.01f && v (d, "room") < 0.01f, "progetti della 0.1/0.2: lastra e tubo restano fermi e non scordati");
        RustProcessor fresh;
        check (std::abs (v (fresh, "track") - 60) < 0.01f && std::abs (v (fresh, "spread") - 30) < 0.01f, "plugin nuovo: Track 60% e Spread 30%");
    }
    std::printf (fails == 0 ? "TUTTO OK\n" : "%d TEST FALLITI\n", fails);
    return fails == 0 ? 0 : 1;
}
