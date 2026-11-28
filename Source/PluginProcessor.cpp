#include "PluginProcessor.h"
#include "PluginEditor.h"

ShamanUmbraProcessor::ShamanUmbraProcessor()
    : AudioProcessor(BusesProperties()
        .withInput("Input", juce::AudioChannelSet::stereo(), true)
        .withOutput("Output", juce::AudioChannelSet::stereo(), true)) {
    for (int i = 0; i < 64; ++i)
        params.steps[(size_t)i] = (i % 4 == 0) ? 1.0f : ((i % 2 == 1) ? 0.55f : 0.0f);
}

void ShamanUmbraProcessor::prepareToPlay(double sampleRate, int) {
    sr = sampleRate > 0.0 ? sampleRate : 44100.0;
    svfLpL = svfBpL = svfLpR = svfBpR = 0.0;
    gateEnv = 1.0;
}

void ShamanUmbraProcessor::releaseResources() {}

bool ShamanUmbraProcessor::isBusesLayoutSupported(const BusesLayout& layouts) const {
    return layouts.getMainOutputChannelSet() == juce::AudioChannelSet::stereo();
}

void ShamanUmbraProcessor::setParamsFromJson(const juce::String& jsonStr) {
    auto v = juce::JSON::parse(jsonStr);
    if (!v.isObject()) return;

    UmbraParams next;
    next.bars     = juce::jlimit(1, 4, (int)v.getProperty("bars", 2));
    next.spb      = juce::jlimit(8, 32, (int)v.getProperty("spb", 16));
    next.smoothMs = juce::jlimit(1.0, 40.0, (double)v.getProperty("smooth", 6.0));
    next.fltDepth = juce::jlimit(0.0, 1.0, (double)v.getProperty("fltDepth", 65.0) * 0.01);
    next.cutoffHz = juce::jlimit(150.0, 12000.0, (double)v.getProperty("cut", 2400.0));
    next.reso     = juce::jlimit(0.0, 0.94, (double)v.getProperty("reso", 65.0) * 0.01);
    next.panWidth = juce::jlimit(0.0, 1.0, (double)v.getProperty("pan", 45.0) * 0.01);
    next.swing    = juce::jlimit(0.0, 0.65, (double)v.getProperty("swing", 0.0) * 0.01);
    next.mix      = juce::jlimit(0.0, 1.0, (double)v.getProperty("mix", 100.0) * 0.01);

    if (auto* arr = v.getProperty("steps", {}).getArray()) {
        for (int i = 0; i < juce::jmin(64, arr->size()); ++i)
            next.steps[(size_t)i] = juce::jlimit(0.0f, 1.0f, (float)(*arr)[i]);
    }

    std::lock_guard<std::mutex> lock(paramMutex);
    params = std::move(next);
}

void ShamanUmbraProcessor::processBlock(juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) {
    const int n = buffer.getNumSamples();
    if (buffer.getNumChannels() < 2) return;
    auto* L = buffer.getWritePointer(0);
    auto* R = buffer.getWritePointer(1);

    UmbraParams pr;
    {
        std::lock_guard<std::mutex> lock(paramMutex);
        pr = params;
    }

    double bpm = 142.0;
    bool dawPlaying = false;
    double ppqStart = freeRunBeat;
    if (auto* ph = getPlayHead()) {
        if (auto pos = ph->getPosition()) {
            if (pos->getBpm().hasValue() && *pos->getBpm() > 20.0) bpm = *pos->getBpm();
            dawPlaying = pos->getIsPlaying();
            if (dawPlaying && pos->getPpqPosition().hasValue()) ppqStart = *pos->getPpqPosition();
        }
    }

    const double bps = bpm / 60.0;
    const double stepsPerBeat = (double)pr.spb / 4.0;
    const int totalSteps = juce::jlimit(1, 64, pr.bars * pr.spb);
    const double sm = 1.0 - std::exp(-1.0 / (pr.smoothMs * 0.001 * sr));
    const double q = juce::jlimit(0.06, 1.0, 1.0 - pr.reso * 0.92);

    int lastStep = 0;
    for (int i = 0; i < n; ++i) {
        double inL = L[i], inR = R[i];
        double curPpq = dawPlaying ? (ppqStart + i * bps / sr) : freeRunBeat;
        if (!dawPlaying) freeRunBeat += bps / sr;

        double rawStep = std::abs(curPpq) * stepsPerBeat;
        int stepIdx = ((int)std::floor(rawStep)) % totalSteps;
        double stepFrac = rawStep - std::floor(rawStep);
        if ((stepIdx % 2 == 1) && stepFrac < pr.swing * 0.35) {
            stepIdx = (stepIdx - 1 + totalSteps) % totalSteps;
        }
        lastStep = stepIdx;

        double tgt = (double)pr.steps[(size_t)(stepIdx % 64)];
        gateEnv += sm * (tgt - gateEnv);

        // Step-modulated resonant lowpass filter
        double cutHz = juce::jlimit(100.0, sr * 0.42, pr.cutoffHz * (0.25 + 0.75 * gateEnv * pr.fltDepth + (1.0 - pr.fltDepth) * 0.75));
        double f = 2.0 * std::sin(3.14159265358979 * cutHz / sr);

        double hpL = inL - svfLpL - q * svfBpL;
        svfBpL = juce::jlimit(-4.0, 4.0, svfBpL + f * hpL);
        svfLpL = juce::jlimit(-4.0, 4.0, svfLpL + f * svfBpL);

        double hpR = inR - svfLpR - q * svfBpR;
        svfBpR = juce::jlimit(-4.0, 4.0, svfBpR + f * hpR);
        svfLpR = juce::jlimit(-4.0, 4.0, svfLpR + f * svfBpR);

        // Alternating stereo pan bounce per step
        double panDir = (stepIdx % 2 == 0) ? 1.0 : -1.0;
        double panL = 1.0 - pr.panWidth * 0.45 * (panDir < 0 ? 1.0 : 0.0);
        double panR = 1.0 - pr.panWidth * 0.45 * (panDir > 0 ? 1.0 : 0.0);

        double wetL = svfLpL * gateEnv * panL;
        double wetR = svfLpR * gateEnv * panR;

        L[i] = (float)(inL * (1.0 - pr.mix) + wetL * pr.mix);
        R[i] = (float)(inR * (1.0 - pr.mix) + wetR * pr.mix);
    }
    curStepAtomic.store(lastStep);
}

juce::AudioProcessorEditor* ShamanUmbraProcessor::createEditor() { return new ShamanUmbraEditor(*this); }
juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter() { return new ShamanUmbraProcessor(); }
