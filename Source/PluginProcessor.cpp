#include "PluginProcessor.h"
#include "PluginEditor.h"

ShamanUmbraProcessor::ShamanUmbraProcessor()
    : AudioProcessor(BusesProperties()
        .withInput("Input", juce::AudioChannelSet::stereo(), true)
        .withOutput("Output", juce::AudioChannelSet::stereo(), true)) {
    // Musical Trance Pad Breathe default pattern (never harsh 0-100 square chops)
    const float def16[16] = { 0.25f, 0.85f, 1.0f, 0.65f, 0.25f, 0.90f, 0.75f, 0.45f,
                              0.25f, 0.85f, 1.0f, 0.65f, 0.25f, 0.95f, 0.80f, 0.50f };
    for (int i = 0; i < 64; ++i)
        params.steps[(size_t)i] = def16[i % 16];
}

void ShamanUmbraProcessor::prepareToPlay(double sampleRate, int) {
    sr = sampleRate > 0.0 ? sampleRate : 44100.0;
    svfLpL = svfBpL = svfLpR = svfBpR = 0.0;
    gateEnv = 1.0;
    panEnv = 0.0;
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
    next.smoothMs = juce::jlimit(4.0, 90.0, (double)v.getProperty("smooth", 18.0));
    next.fltDepth = juce::jlimit(0.0, 1.0, (double)v.getProperty("fltDepth", 35.0) * 0.01);
    next.cutoffHz = juce::jlimit(220.0, 14000.0, (double)v.getProperty("cut", 5200.0));
    next.reso     = juce::jlimit(0.0, 0.80, (double)v.getProperty("reso", 28.0) * 0.01);
    next.panWidth = juce::jlimit(0.0, 1.0, (double)v.getProperty("pan", 35.0) * 0.01);
    next.swing    = juce::jlimit(0.0, 0.65, (double)v.getProperty("swing", 0.0) * 0.01);
    next.mix      = juce::jlimit(0.0, 1.0, (double)v.getProperty("mix", 80.0) * 0.01);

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
    // Asymmetric click-free smoothing: slightly faster attack, velvety release for Pads!
    const double smAtk = 1.0 - std::exp(-1.0 / (pr.smoothMs * 0.00085 * sr));
    const double smRel = 1.0 - std::exp(-1.0 / (pr.smoothMs * 0.00145 * sr));
    const double panSm = 1.0 - std::exp(-1.0 / (0.022 * sr)); // 22ms click-free stereo bounce!
    const double q = juce::jlimit(0.22, 1.0, 1.0 - pr.reso * 0.78);
    const double resComp = 1.0 / (1.0 + pr.reso * 0.45);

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
        double sm = (tgt > gateEnv) ? smAtk : smRel;
        gateEnv += sm * (tgt - gateEnv);

        // Smooth SVF filter that stays 100% transparent when fltDepth == 0
        double cutHz = juce::jlimit(160.0, sr * 0.40, 180.0 + (pr.cutoffHz - 180.0) * (0.18 + 0.82 * gateEnv));
        double f = 2.0 * std::sin(3.14159265358979 * cutHz / sr);

        double hpL = inL - svfLpL - q * svfBpL;
        svfBpL = juce::jlimit(-2.0, 2.0, svfBpL + f * hpL);
        svfLpL = juce::jlimit(-2.0, 2.0, svfLpL + f * svfBpL);

        double hpR = inR - svfLpR - q * svfBpR;
        svfBpR = juce::jlimit(-2.0, 2.0, svfBpR + f * hpR);
        svfLpR = juce::jlimit(-2.0, 2.0, svfLpR + f * svfBpR);

        double sigL = inL * (1.0 - pr.fltDepth) + (svfLpL * resComp) * pr.fltDepth;
        double sigR = inR * (1.0 - pr.fltDepth) + (svfLpR * resComp) * pr.fltDepth;

        // Smoothed stereo pan bounce (zero clicks!)
        double panTgt = (stepIdx % 2 == 0) ? 1.0 : -1.0;
        panEnv += panSm * (panTgt - panEnv);
        double panL = 1.0 - pr.panWidth * 0.42 * std::max(0.0, -panEnv);
        double panR = 1.0 - pr.panWidth * 0.42 * std::max(0.0,  panEnv);

        double wetL = sigL * gateEnv * panL;
        double wetR = sigR * gateEnv * panR;

        L[i] = (float)juce::jlimit(-1.0, 1.0, inL * (1.0 - pr.mix) + wetL * pr.mix);
        R[i] = (float)juce::jlimit(-1.0, 1.0, inR * (1.0 - pr.mix) + wetR * pr.mix);
    }
    curStepAtomic.store(lastStep);
}

juce::AudioProcessorEditor* ShamanUmbraProcessor::createEditor() { return new ShamanUmbraEditor(*this); }
juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter() { return new ShamanUmbraProcessor(); }
