// Copyright (C) 2026 Dusk Audio - GNU GPL v3.0 or later (see repository LICENSE).
//
// SpectrumAnalysis.hpp - the complete analysis the JUCE adapter runs today, as
// one single-threaded object for the runtime's worker (GH #184, migration plan
// step 2).
//
// The orchestration moves out of Source/PluginProcessor.cpp unchanged, call for
// call, so the analysers keep their calibration:
//   prepare()       prepareToPlay: every analyser prepared, then the eight
//                   analysis controls applied in the adapter's order (the
//                   descriptor's Off peak-hold default included).
//   release()       releaseResources: the five analysers reset.
//   applyControl()  parameterChanged: the control-to-analyser mapping.
//   processBlock()  processBlock's analysis feed under flush-to-zero. Channel
//                   routing feeds only the FFT; loudness, K-System, true peak,
//                   correlation and the output peak/RMS meter read the input.
//   resetIntegratedLoudness(), resetTruePeakHold(): the adapter's reset calls.
// Then the editor's 30 Hz timer: one processFFT() per tick, tick k due once
// k/30 s of stream time has passed, each frame taken on its tick, without
// flush-to-zero (the editor's thread never set it). That is the model the
// step-1 capture test freezes (tests/test_core_capture.cpp).
//
// The output peak/RMS meter was adapter code; it moves here verbatim with its
// lifecycle: neither prepare nor release resets its RMS accumulators or its
// last readings, because the adapter never did.
//
// Differences from the adapter, both outside its contract: a block of zero
// frames is ignored (the adapter's processBlock would still step the
// correlation display smoothing and read the output peak as -100 dB; the house
// rule is an early return), and a block longer than the one prepare() declared
// is analysed whole instead of overrunning the adapter's routing buffers.
#pragma once

#include "ChannelRouter.h"
#include "CorrelationMeter.h"
#include "FFTProcessor.h"
#include "KSystemMeter.h"
#include "LUFSMeter.h"
#include "SpectrumSnapshot.hpp"
#include "TruePeakDetector.h"

#include <cstdint>
#include <vector>

namespace duskaudio::spectrum
{
class SpectrumAnalysis
{
public:
    SpectrumAnalysis();

    // prepareToPlay(sampleRate, maxBlockSize) with `controls` as the stored
    // control values.
    void prepare(double sampleRate, int maxBlockSize, const ControlValues& controls);

    // releaseResources()
    void release();

    // parameterChanged(id, value). displayMin and displayMax reach only the
    // editor, so they change nothing here.
    void applyControl(unsigned id, float value);

    // The analysis feed of one host block, then the display ticks now due.
    void processBlock(const float* left, const float* right, int numFrames);

    // Stream frames the analysis never received: advances the display clock
    // (the editor's timer kept time) without analysing anything.
    void skip(std::int64_t numFrames);

    void resetIntegratedLoudness();   // resetIntegratedLoudness(): LUFSMeter::resetIntegrated
    void resetTruePeakHold();         // resetPeakHold(): TruePeakDetector::resetPeakHold

    // Writes every analysis reading into `out` (identity and continuity fields
    // are the runtime's).
    void read(AnalyzerSnapshot& out) const;

    std::int64_t clock() const noexcept { return clock_; }          // stream frames since prepare/release
    std::int64_t fftFrames() const noexcept { return fftFrames_; }  // spectrum frames since prepare/release
    int fftSize() const noexcept { return fftSize_; }
    double sampleRate() const noexcept { return sampleRate_; }

private:
    void runDueTicks();

    FFTProcessor fft;
    LUFSMeter lufs;
    KSystemMeter kSystem;
    TruePeakDetector truePeak;
    CorrelationMeter correlation;
    ChannelRouter router;

    // Routing buffers (the adapter's routedL/routedR).
    std::vector<float> routedL;
    std::vector<float> routedR;

    // Output levels and RMS (the adapter's members, same initial values).
    float outputLevelL = -100.0f;
    float outputLevelR = -100.0f;
    float rmsLevel = -100.0f;
    float rmsAccumL = 0.0f;
    float rmsAccumR = 0.0f;
    float rmsDecay = 0.999f;

    // The editor timer's clock.
    double sampleRate_ = 44100.0;
    std::int64_t clock_ = 0;
    std::int64_t ticks_ = 0;
    std::int64_t fftFrames_ = 0;
    int fftSize_ = 4096;
};
} // namespace duskaudio::spectrum
