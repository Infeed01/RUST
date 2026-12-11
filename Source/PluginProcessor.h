#pragma once
#include <juce_audio_processors/juce_audio_processors.h>
#include "RustEngine.h"

class RustProcessor : public juce::AudioProcessor
{
public:
    RustProcessor();
    ~RustProcessor() override = default;

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override {}
    bool isBusesLayoutSupported (const BusesLayout& layouts) const override;
    void processBlock (juce::AudioBuffer<float>&, juce::MidiBuffer&) override;
    using AudioProcessor::processBlock;

    juce::AudioProcessorEditor* createEditor() override;
    bool hasEditor() const override { return true; }

    const juce::String getName() const override { return JucePlugin_Name; }
    bool acceptsMidi() const override { return false; }
    bool producesMidi() const override { return false; }
    bool isMidiEffect() const override { return false; }
    double getTailLengthSeconds() const override { return 1.5; }   // la lamiera e la Room risuonano ancora un po'

    struct Preset { juce::String name; std::vector<std::pair<juce::String, float>> values; };
    static const std::vector<Preset>& factoryPresets();
    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram (int) override {}
    const juce::String getProgramName (int) override { return "RUST"; }
    void changeProgramName (int, const juce::String&) override {}
    void applyPreset (int index);
    int getPresetIndex() const { return presetIndex.load(); }
    static int numPresets() { return (int) factoryPresets().size(); }
    static juce::String presetName (int i) { return juce::isPositiveAndBelow (i, numPresets()) ? factoryPresets()[(size_t) i].name : juce::String(); }

    void getStateInformation (juce::MemoryBlock& destData) override;
    void setStateInformation (const void* data, int sizeInBytes) override;

    static juce::AudioProcessorValueTreeState::ParameterLayout createLayout();

    double getBpm() const { return bpmForUi.load(); }
    const rust::Engine& getEngine() const { return engine; }

    juce::AudioProcessorValueTreeState apvts;

private:
    std::atomic<float>* pRust = nullptr; std::atomic<float>* pAge = nullptr; std::atomic<float>* pAgeBars = nullptr;
    std::atomic<float>* pKey = nullptr;  std::atomic<float>* pMix = nullptr; std::atomic<float>* pOut = nullptr;
    std::atomic<float>* pSub = nullptr; std::atomic<float>* pOrder = nullptr;
    std::atomic<float>* pTrack = nullptr; std::atomic<float>* pSpread = nullptr; std::atomic<float>* pPunch = nullptr; std::atomic<float>* pRoom = nullptr; std::atomic<float>* pRoomType = nullptr; std::atomic<float>* pRoomWidth = nullptr; std::atomic<float>* pRoomPitch = nullptr;
    std::array<std::atomic<float>*, rust::kMods> pOn {}, pAmt {};
    rust::Engine engine;
    double lastBpm = 140.0;
    std::atomic<int> presetIndex { 0 };
    std::atomic<double> bpmForUi { 140.0 };

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (RustProcessor)
};
