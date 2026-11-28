#pragma once
#include <juce_audio_processors/juce_audio_processors.h>
#include <atomic>
#include <array>
#include <mutex>
#include <cmath>

struct UmbraParams {
    int bars = 2;          // 1, 2, or 4 bars (16, 32, 64 steps)
    int spb = 16;          // 16 or 12 (triplets) or 32
    double smoothMs = 6.0;
    double fltDepth = 0.65;
    double cutoffHz = 2400.0;
    double reso = 0.65;
    double panWidth = 0.45;
    double swing = 0.0;
    double mix = 1.0;
    std::array<float, 64> steps{};
};

class ShamanUmbraProcessor : public juce::AudioProcessor {
public:
    ShamanUmbraProcessor();
    ~ShamanUmbraProcessor() override = default;

    void prepareToPlay(double sampleRate, int samplesPerBlock) override;
    void releaseResources() override;
    bool isBusesLayoutSupported(const BusesLayout& layouts) const override;
    void processBlock(juce::AudioBuffer<float>&, juce::MidiBuffer&) override;

    juce::AudioProcessorEditor* createEditor() override;
    bool hasEditor() const override { return true; }
    const juce::String getName() const override { return JucePlugin_Name; }
    bool acceptsMidi() const override { return false; }
    bool producesMidi() const override { return false; }
    bool isMidiEffect() const override { return false; }
    double getTailLengthSeconds() const override { return 0.0; }
    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram(int) override {}
    const juce::String getProgramName(int) override { return {}; }
    void changeProgramName(int, const juce::String&) override {}
    void getStateInformation(juce::MemoryBlock&) override {}
    void setStateInformation(const void*, int) override {}

    void setParamsFromJson(const juce::String& jsonStr);
    int getCurrentStep() const { return curStepAtomic.load(); }

private:
    std::mutex paramMutex;
    UmbraParams params;
    std::atomic<int> curStepAtomic{0};

    double sr = 44100.0;
    double freeRunBeat = 0.0;
    double gateEnv = 1.0;
    double svfLpL = 0.0, svfBpL = 0.0, svfLpR = 0.0, svfBpR = 0.0;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(ShamanUmbraProcessor)
};
