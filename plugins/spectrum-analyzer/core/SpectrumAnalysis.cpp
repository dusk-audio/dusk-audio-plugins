// Copyright (C) 2026 Dusk Audio - GNU GPL v3.0 or later (see repository LICENSE).
//
// The JUCE adapter's analysis orchestration (Source/PluginProcessor.cpp), moved
// into the core for the runtime's worker; see SpectrumAnalysis.hpp.

#include "SpectrumAnalysis.hpp"

#include "../../shared-daf/dsp/DuskDenormals.hpp"

#include <algorithm>
#include <cmath>

namespace duskaudio::spectrum
{
namespace
{
// juce::Decibels::gainToDecibels(gain, -100) for float, as the adapter calls it:
// log10(gain) * 20 clamped to the floor, non-positive gain straight to the floor.
float gainToDecibels(float gain, float minusInfinityDb)
{
    return gain > 0.0f ? std::max(minusInfinityDb, std::log10(gain) * 20.0f) : minusInfinityDb;
}

// The eight controls the adapter listens to, in the order its prepareToPlay
// re-applies them. displayMin and displayMax have no listener.
constexpr unsigned kAnalysisControls[] = {
    PARAM_CHANNEL_MODE, PARAM_FFT_RESOLUTION, PARAM_SMOOTHING, PARAM_SLOPE,
    PARAM_DECAY_RATE, PARAM_PEAK_HOLD, PARAM_PEAK_HOLD_TIME, PARAM_K_SYSTEM_TYPE,
};
} // namespace

SpectrumAnalysis::SpectrumAnalysis()
{
    // Unprepared state: traces at the floor, the descriptor's defaults applied
    // (so peak hold starts Off rather than FFTProcessor's own On).
    fft.reset();
    for (const unsigned id : kAnalysisControls)
        applyControl(id, parameterSpecs[id].defaultValue);
}

void SpectrumAnalysis::prepare(double sampleRate, int maxBlockSize, const ControlValues& controls)
{
    sampleRate_ = sampleRate;

    fft.prepare(sampleRate, maxBlockSize);
    lufs.prepare(sampleRate, 2);
    kSystem.prepare(sampleRate);
    truePeak.prepare(sampleRate, 2);
    correlation.prepare(sampleRate);

    routedL.resize(static_cast<std::size_t>(std::max(maxBlockSize, 1)));
    routedR.resize(static_cast<std::size_t>(std::max(maxBlockSize, 1)));

    // RMS decay coefficient (for 300ms integration at sample rate)
    const float integrationTimeSec = 0.3f;
    const float samplesForIntegration = static_cast<float>(sampleRate) * integrationTimeSec;
    rmsDecay = 1.0f - (1.0f / samplesForIntegration);

    for (const unsigned id : kAnalysisControls)
        applyControl(id, controls[id]);

    clock_ = 0;
    ticks_ = 0;
    fftFrames_ = 0;
}

void SpectrumAnalysis::release()
{
    fft.reset();
    lufs.reset();
    kSystem.reset();
    truePeak.reset();
    correlation.reset();

    clock_ = 0;
    ticks_ = 0;
    fftFrames_ = 0;
}

void SpectrumAnalysis::applyControl(unsigned id, float value)
{
    switch (id)
    {
        case PARAM_CHANNEL_MODE:
            router.setMode(static_cast<ChannelRouter::Mode>(static_cast<int>(value)));
            break;
        case PARAM_FFT_RESOLUTION:
            switch (static_cast<int>(value))
            {
                case 0:  fft.setResolution(FFTProcessor::Resolution::Low);    fftSize_ = 2048; break;
                case 1:  fft.setResolution(FFTProcessor::Resolution::Medium); fftSize_ = 4096; break;
                case 2:  fft.setResolution(FFTProcessor::Resolution::High);   fftSize_ = 8192; break;
                default: fft.setResolution(FFTProcessor::Resolution::Medium); fftSize_ = 4096; break;
            }
            break;
        case PARAM_SMOOTHING:      fft.setSmoothing(value); break;
        case PARAM_SLOPE:          fft.setSlope(value); break;
        case PARAM_DECAY_RATE:     fft.setDecayRate(value); break;
        case PARAM_PEAK_HOLD:      fft.setPeakHoldEnabled(value > 0.5f); break;
        case PARAM_PEAK_HOLD_TIME: fft.setPeakHoldTime(value); break;
        case PARAM_K_SYSTEM_TYPE:
            kSystem.setType(static_cast<KSystemMeter::Type>(static_cast<int>(value)));
            break;
        default:
            break;   // displayMin, displayMax: editor only
    }
}

void SpectrumAnalysis::processBlock(const float* left, const float* right, int numFrames)
{
    if (numFrames <= 0)
        return;
    if (routedL.size() < static_cast<std::size_t>(numFrames))
    {
        routedL.resize(static_cast<std::size_t>(numFrames));
        routedR.resize(static_cast<std::size_t>(numFrames));
    }

    {
        const duskaudio::ScopedFlushDenormals noDenormals;

        // Apply channel routing; push to FFT processor
        router.process(left, right, routedL.data(), routedR.data(), numFrames);
        fft.pushSamples(routedL.data(), routedR.data(), numFrames);

        // Every meter reads the original stereo input
        lufs.process(left, right, numFrames);
        kSystem.process(left, right, numFrames);
        const float* channels[2] = { left, right };
        truePeak.process(channels, numFrames);
        correlation.process(left, right, numFrames);

        // Calculate output levels and RMS
        float peakL = 0.0f, peakR = 0.0f;
        for (int i = 0; i < numFrames; ++i)
        {
            const float absL = std::abs(left[i]);
            const float absR = std::abs(right[i]);

            peakL = std::max(peakL, absL);
            peakR = std::max(peakR, absR);

            // RMS accumulation
            rmsAccumL = rmsAccumL * rmsDecay + (left[i] * left[i]) * (1.0f - rmsDecay);
            rmsAccumR = rmsAccumR * rmsDecay + (right[i] * right[i]) * (1.0f - rmsDecay);
        }

        outputLevelL = gainToDecibels(peakL, -100.0f);
        outputLevelR = gainToDecibels(peakR, -100.0f);

        const float rmsLinear = std::sqrt((rmsAccumL + rmsAccumR) * 0.5f);
        rmsLevel = gainToDecibels(rmsLinear, -100.0f);
    }

    clock_ += numFrames;
    runDueTicks();
}

void SpectrumAnalysis::skip(std::int64_t numFrames)
{
    if (numFrames <= 0)
        return;
    clock_ += numFrames;
    runDueTicks();
}

void SpectrumAnalysis::runDueTicks()
{
    // Tick k is due once k/30 s of stream time has passed: (k + 1) * rate <= clock * 30,
    // exact for integral rates (the step-1 model's integer test).
    const auto due = [this](std::int64_t tick) {
        return static_cast<double>(tick) * sampleRate_ <= static_cast<double>(clock_) * 30.0;
    };
    while (due(ticks_ + 1))
    {
        ++ticks_;
        fft.processFFT();
        if (!fft.isDataReady())
        {
            // processFFT() changes nothing until N more samples arrive, so
            // every tick left in this burst would also come up empty.
            while (due(ticks_ + 1))
                ++ticks_;
            break;
        }
        ++fftFrames_;
        fft.clearDataReady();
    }
}

void SpectrumAnalysis::resetIntegratedLoudness()
{
    lufs.resetIntegrated();
}

void SpectrumAnalysis::resetTruePeakHold()
{
    truePeak.resetPeakHold();
}

void SpectrumAnalysis::read(AnalyzerSnapshot& out) const
{
    out.fftFrames = fftFrames_;
    out.fftSize = fftSize_;

    out.momentary = lufs.getMomentaryLUFS();
    out.shortTerm = lufs.getShortTermLUFS();
    out.integrated = lufs.getIntegratedLUFS();
    out.loudnessRange = lufs.getLoudnessRange();

    out.kLevelL = kSystem.getKLevelL();
    out.kLevelR = kSystem.getKLevelR();
    out.kLevelMono = kSystem.getKLevelMono();
    out.kPeakHoldL = kSystem.getPeakHoldL();
    out.kPeakHoldR = kSystem.getPeakHoldR();

    out.truePeakL = truePeak.getTruePeakDB(0);
    out.truePeakR = truePeak.getTruePeakDB(1);
    out.clipped = truePeak.hasClipped();

    out.correlation = correlation.getSmoothedCorrelation();
    out.correlationRaw = correlation.getCorrelation();

    out.outputLevelL = outputLevelL;
    out.outputLevelR = outputLevelR;
    out.rmsLevel = rmsLevel;

    out.display = fft.getMagnitudes();
    out.peakHold = fft.getPeakHold();
}
} // namespace duskaudio::spectrum
