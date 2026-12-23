// Copyright (C) 2026 Dusk Audio , GNU GPL v3.0 or later (see repository LICENSE).
// Framework-free compressor mode math.  The detector/gain-cell equations in
// this file are direct C++17 transcriptions of multicomp.cpp; JUCE containers,
// Decibels, jlimit and IIR filters are replaced by small local helpers/shared DSP.
#pragma once
#include "MultiCompBusControls.hpp"
#include "MultiCompBusLaw.hpp"
#include "MultiCompVcaLaw.hpp"
#include "MultiCompStudioVcaLaw.hpp"
#include "MultiCompParams.hpp"
#include "MultiCompOptoShelf.hpp"
#include "MultiCompOptoCell.hpp"
#include "MultiCompOptoBandwidth.hpp"
#include "MultiCompOptoOutputCurve.hpp"
#include "MultiCompOptoOutputStage.hpp"
#include "MultiCompOptoStageOversampler.hpp"
#include "MultiCompOptoStructuralHarmonics.hpp"
#include "MultiCompFetMeasuredAll.hpp"
#include "MultiCompFetStage.hpp"
#include "MultiCompHelpers.hpp"
#include "../../shared-daf/dsp/DuskFastMath.hpp"
#include "../../shared-daf/dsp/DuskCrossover.hpp"
#include "../../shared-daf/dsp/DuskFilters.hpp"
#include "MultiCompHardware.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <vector>

namespace duskaudio
{

// R10's tone-only harmonic synthesis (cell ripple scale and cell-distortion
// injection, both armed by tone detection) does not ship: owner decision
// 2026-09-30.  Off from R11a so every measurement shows the physical model
// alone; deleted in R13 (docs/opto-r10-harmonic-structure-2026-09-30.md).
inline constexpr bool kOptoToneSynthesisEnabled = false;

// Every correction gated by input classification (tone/sine-likeness,
// frequency or event detection, stationarity, knob windows): terms T1-T15 of
// docs/opto-r11a-classifier-audit-2026-09-30.md, i.e. the whole
// meterCorrectionDb sum and the small LF settled correction.  Off by default
// (owner, 2026-09-30): the default build is the physical base.  With it off
// the classifiers C1-C7 still run but drive nothing; they are removed when
// physical dynamics replace them (R12+).  The cell's continuous EL frequency
// law and LF floor (C8, C9) are not affected.
inline constexpr bool kOptoClassifierCorrectionsEnabled = false;

// OPTO stereo link inside the cell, at the light (OptoCell::setLinkWeight,
// processLightPair) instead of a blend toward the sample-wise larger channel
// ahead of the cell. Off, the linked detector is the blend, as before.
inline constexpr bool kOptoLinkAtDriveDefault = true;

class MultiCompModes
{
public:
    static constexpr int kChannels = 2;

    void prepare(double sampleRate, int maxBlock, int oversamplingFactor)
    {
        // optoStageBlock(): stage input, two gain curves and the stage's own scratch, for 4x phases.
        const int phases = 4 * std::max(1, maxBlock);
        optoStageScratch.assign(static_cast<size_t>(3 * phases + OptoStageOversampler::blockScratch(phases)), 0.0f);
        const double newFs = sampleRate > 0.0 ? sampleRate : 48000.0;
        const int newFactor = oversamplingFactor == 4 ? 4 : (oversamplingFactor == 2 ? 2 : 1);
        // The skip is only safe once the one-time work below has actually run.
        // Without the flag, a first prepare whose arguments happen to equal the
        // member defaults (48 kHz, factor 1: a 48 kHz host with oversampling
        // Off) returns here with digitalDelay still empty and the hardware
        // stages unprepared, and Digital mode then indexes an empty ring buffer.
        if (prepared && newFs == fs && newFactor == osFactor)
        {
            // Reuse rate-dependent setup, but discard audio and detector
            // history even when the host did not deactivate first.
            reset();
            return;
        }
        fs = newFs;
        osFactor = newFactor;
        const double modeRate = fs * osFactor;
        transientShaper.prepare(modeRate);
        fetTransientShaper.prepare(fs);
        for (auto& d : opto) d = OptoState{};
        configureOptoStage();
        optoCell.reset();
        for (auto& shelf : optoShelf) shelf.reset();
        for (auto& filter : optoPreHighPass) filter.reset();
        for (auto& filter : optoPostHighPass) filter.reset();
        fetBlackStage.setRate(fs, modeRate);
        fetBlackStage.reset();
        fetBlueStage.setRate(fs, modeRate);
        fetBlueStage.reset();
        for (auto& d : vca) d = VCAState{};
        for (auto& d : bus) d = BusState{};
        for (auto& filter : busFeedbackCoupling) filter.reset();
        for (auto& d : studioVca) d = studioVcaLaw::GainComputer{};
        for (auto& d : digital) d = DigitalState{};
        for (auto& filter : busSidechainHighPass) filter.reset();
        for (auto& filter : busSidechainLowShelf) filter.reset();
        for (auto& filter : busSidechainHighShelf) filter.reset();
        prepareHardware(modeRate);
        fetMeasuredAll.reset();
        for (int ch = 0; ch < kChannels; ++ch) { inputTransformerBus[ch].reset(); outputTransformerBus[ch].reset(); }
        // Digital's longest delay: its 10 ms lookahead at 4x.
        for (auto& delay : digitalDelay)
            delay.assign(static_cast<size_t>(4 * lookaheadHostSamples(10.0f, fs) + 1), 0.0f);
        digitalWrite.fill(0);
        prepared = true;
    }

    // Oversampling can be automated without reallocating or resetting the
    // mode state.  The host-rate buffers are provisioned for the maximum
    // factor in prepare(); only rate-dependent coefficients are refreshed at
    // this block boundary.
    void setRate(double sampleRate, int oversamplingFactor) noexcept
    {
        const double newFs = sampleRate > 0.0 ? sampleRate : 48000.0;
        const int newFactor = oversamplingFactor == 4 ? 4 : (oversamplingFactor == 2 ? 2 : 1);
        if (newFs == fs && newFactor == osFactor) return;
        const double oldModeRate = fs * osFactor;
        fs = newFs;
        osFactor = newFactor;
        const float sr = static_cast<float>(fs * osFactor);
        // A new rate starts at the first phase of a host sample. Keep the
        // control envelope, but realign its sampling clock.
        for (auto& d : bus) d.detectorPhase = 0;
        for (auto& d : vca) d.phase = 0;
        transientShaper.setRate(sr);
        fetTransientShaper.setRate(fs);
        updateRateCoefficients(sr);
        fetBlackStage.setRate(fs, sr);
        fetBlueStage.setRate(fs, sr);
        fetMeasuredAll.setRate(sr, osFactor);
        // The Opto fields below store elapsed or remaining samples. Preserve
        // their physical time when runtime oversampling changes the rate.
        const double counterScale = static_cast<double>(sr) / oldModeRate;
        const auto scaleCounter = [counterScale](int value, int maximum) {
            if (value <= 0) return 0;
            return std::min(maximum, std::max(1, static_cast<int>(
                std::lround(static_cast<double>(value) * counterScale))));
        };
        optoCell.scaleCounters(scaleCounter);
        for (auto& d : opto)
        {
            d.toneInputPeakHold = scaleCounter(
                d.toneInputPeakHold, optoTonePeakHoldSamples);
            d.tonePeriodSamples = scaleCounter(
                d.tonePeriodSamples, std::max(1, static_cast<int>(
                    std::lround(0.050 / optoInvSampleRate))));
            d.broadbandSupportSamples = scaleCounter(
                d.broadbandSupportSamples, optoBroadbandWarmupSamples);
            d.sineSupportSamples = scaleCounter(
                d.sineSupportSamples, optoGainRippleWarmupSamples);
            d.shortEventAgeSamples = scaleCounter(
                d.shortEventAgeSamples, std::max(1, static_cast<int>(
                    std::lround(0.100 / optoInvSampleRate))));
            d.shortEventSilenceSamples = scaleCounter(
                d.shortEventSilenceSamples, optoShortEventRecurringMaxSamples);
            d.longEventReleaseAgeSamples = scaleCounter(
                d.longEventReleaseAgeSamples,
                std::max(1, static_cast<int>(std::lround(
                    4.0 / optoInvSampleRate))));
        }
        updateHardwareRate(sr);
        selectHardwareGains();
        configureOptoStage();
    }

    void clearVcaState(int channel = -1) noexcept
    {
        for (int ch = 0; ch < kChannels; ++ch)
            if (channel < 0 || channel == ch) vca[ch] = VCAState{};
    }

    // Rate caching is independent of a host lifecycle reset. Clear every BUS
    // history even when prepare() can reuse coefficients at the same rate.
    void clearBusState() noexcept
    {
        for (auto& d : bus) d = BusState{};
        for (auto& filter : busFeedbackCoupling) filter.reset();
        for (auto& filter : busSidechainHighPass) filter.reset();
        for (auto& filter : busSidechainLowShelf) filter.reset();
        for (auto& filter : busSidechainHighShelf) filter.reset();
        for (int ch = 0; ch < 2; ++ch)
        {
            inputTransformerBus[ch].reset();
            outputTransformerBus[ch].reset();
        }
        busConvolution.reset();
    }

    // The mode being switched to starts from rest, like a freshly inserted
    // compressor. Nothing advances a mode while another one is selected, so
    // without this it resumed the reduction it held when it was left
    // (measured: FET re-entered with about 12 dB of stale reduction, still
    // 7 dB after 2 s). VCA has its own entry lifecycle in MultiCompDSP, and
    // Multiband's band state lives there too.
    void clearModeState(MultiCompMode mode) noexcept
    {
        switch (mode)
        {
            case MultiCompMode::Opto:
                for (auto& d : opto) d = OptoState{};
                configureOptoStage();
                optoCell.reset();
                for (auto& shelf : optoShelf) shelf.reset();
                for (auto& filter : optoPreHighPass) filter.reset();
                for (auto& filter : optoPostHighPass) filter.reset();
                break;
            case MultiCompMode::FET:
                fetBlackStage.reset();
                fetMeasuredAll.reset();
                transientShaper.idle();
                fetTransientShaper.idle();
                break;
            case MultiCompMode::Bus:
                clearBusState();
                break;
            case MultiCompMode::FetBlue:
                fetBlueStage.reset();
                break;
            case MultiCompMode::StudioVCA:
                for (auto& d : studioVca) d = studioVcaLaw::GainComputer{};
                break;
            case MultiCompMode::Digital:
                for (auto& d : digital) d = DigitalState{};
                for (auto& delay : digitalDelay)
                    std::fill(delay.begin(), delay.end(), 0.0f);
                digitalWrite.fill(0);
                break;
            case MultiCompMode::VCA:
            case MultiCompMode::Multiband:
                break;
        }
    }

    void reset() noexcept
    {
        for (auto& d : opto) d = OptoState{};
        configureOptoStage();
        optoCell.reset();
        for (auto& shelf : optoShelf) shelf.reset();
        for (auto& filter : optoPreHighPass) filter.reset();
        for (auto& filter : optoPostHighPass) filter.reset();
        fetBlackStage.reset();
        fetBlueStage.reset();
        fetMeasuredAll.reset();
        for (auto& d : vca) d = VCAState{};
        clearBusState();
        for (auto& d : studioVca) d = studioVcaLaw::GainComputer{};
        for (auto& d : digital) d = DigitalState{};
        for (auto& filter : busSidechainHighPass) filter.reset();
        for (auto& filter : busSidechainLowShelf) filter.reset();
        for (auto& filter : busSidechainHighShelf) filter.reset();
        for (auto& delay : digitalDelay)
            for (auto& x : delay) x = 0.0f;
        digitalWrite.fill(0);
        resetHardware();
        transientShaper.reset();
        fetTransientShaper.reset();
    }

    // `external` is the EFFECTIVE sidechain state (the parameter AND a host
    // bus actually feeding us), not the raw parameter. Reading the parameter
    // in here made every detector switch to its external topology the moment
    // the user armed the switch, even with nothing connected, which changed
    // the compression character instead of doing nothing.
    float process(MultiCompMode mode, float input, int ch, const float sc,
                  const MultiCompParameterState& p, float localMix = 1.0f,
                  bool external = false, float optoDetector = 0.0f,
                  bool useOptoDetector = false) noexcept
    {
        ch = std::clamp(ch, 0, 1);
        switch (mode)
        {
            case MultiCompMode::Opto: return processOpto(
                input, ch, sc, p, external, optoDetector, useOptoDetector);
            case MultiCompMode::VCA: return processVCA(input, ch, sc, p, external);
            case MultiCompMode::Bus: return processBus(input, ch, sc, p, localMix, external);
            // These run a block at a time: the FET modes in reduceFetBlock() and stepFetMeasuredAll(), Studio VCA at the
            // host rate in MultiCompDSP::processStudioVcaRange.
            case MultiCompMode::FET:
            case MultiCompMode::FetBlue:
            case MultiCompMode::StudioVCA: return input;
            case MultiCompMode::Digital:
            {
                const auto controls = digitalControls(p);
                const float db = p.digitalOutput.load(std::memory_order_relaxed);
                const float gain = advanceDigitalEnvelope(ch, std::abs(sc), controls);
                float delayed;
                delayDigitalBlock(ch, controls.delay, &input, &delayed, 1);
                return renderDigital(delayed, gain, localMix, db == 0.0f ? 1.0f : decibelsToGain(db));
            }
            case MultiCompMode::Multiband: return input;
        }
        return input;
    }

    // Even at full link the detectors can still have different histories
    // from a previous layout, independent key, or link setting.
    bool vcaDetectorsMatch() const noexcept
    {
        const auto& a = vca[0];
        const auto& b = vca[1];
        return a.phase == b.phase && a.rmsWrite == b.rmsWrite && a.rms == b.rms
            && a.envelope == b.envelope && a.rmsHistory == b.rmsHistory;
    }

    void mirrorVcaDetector() noexcept { vca[1] = vca[0]; }

    // The VCA on one channel for a block: the cell gain of every oversampled
    // phase (envelopes[i * osFactor + phase]), the values processVCA reaches
    // phase by phase, in three passes: the detector, each phase's aligned
    // power, then the gain law on all of them (independent iterations, four
    // at a time). The knobs are block-constant here (the DSP syncs them once
    // per block). `lawScratch` holds numSamples + 64 floats.
    void vcaBlockEnvelopes(int ch, const float* sidechain, int numSamples,
                           const MultiCompParameterState& p, float* envelopes,
                           float* lawScratch) noexcept
    {
        auto& d = vca[static_cast<size_t>(std::clamp(ch, 0, 1))];
        const float thresholdDb = vcaThresholdDb(p);
        const float slope = vcaSlopeFor(p);
        if (d.phase != 0 || numSamples <= 0)
        {   // mid-sample (never in the DSP's block path): phase by phase
            for (int i = 0; i < numSamples; ++i)
                for (int phase = 0; phase < osFactor; ++phase)
                    envelopes[i * osFactor + phase] = advanceVcaEnvelope(d, sidechain[i], thresholdDb, slope);
            return;
        }
        // The phases' read positions in the power history (advanceVcaEnvelope).
        const float upDelay = osFactor == 4 ? 33.25f : osFactor == 2 ? 31.5f : 0.0f;
        std::array<unsigned, 4> whole{};
        std::array<float, 4> fraction{};
        for (int phase = 0; phase < osFactor; ++phase)
        {
            const float delay = std::max(upDelay - static_cast<float>(phase) / osFactor, 0.0f);
            whole[static_cast<size_t>(phase)] = static_cast<unsigned>(delay);
            fraction[static_cast<size_t>(phase)] = delay - static_cast<float>(whole[static_cast<size_t>(phase)]);
        }
        // Pass 1: the detector, one history sample per host sample, kept in
        // order behind the 64 the ring held before the block.
        constexpr int kHistory = 64;
        float* power = lawScratch;
        for (int age = kHistory - 1; age >= 0; --age)
            power[kHistory - 1 - age] = d.rmsHistory[(d.rmsWrite - static_cast<unsigned>(age)) & 63u];
        {   // pushVcaDetector() with the state in registers; the ring takes the block's tail.
            const float rmsCoeff = vcaRmsCoeff, oneMinusCoeff = 1.0f - vcaRmsCoeff;
            const float floorPower = vcaDetectorFloorPower, rise = vcaDetectorRise;
            float rms = d.rms;
            for (int i = 0; i < numSamples; ++i)
            {
                const float previous = std::max(rms, floorPower);
                rms = std::min(previous * rmsCoeff + sidechain[i] * sidechain[i] * oneMinusCoeff,
                               previous * rise);
                if (!std::isfinite(rms)) rms = 0.0f;
                power[kHistory + i] = rms;
            }
            d.rms = rms;
            for (int i = std::max(0, numSamples - kHistory); i < numSamples; ++i)
                d.rmsHistory[(d.rmsWrite + 1u + static_cast<unsigned>(i)) & 63u] = power[kHistory + i];
            d.rmsWrite = (d.rmsWrite + static_cast<unsigned>(numSamples)) & 63u;
        }
        // Pass 2: each phase's aligned power, interpolated between history
        // samples exactly as advanceVcaEnvelope does.
        for (int phase = 0; phase < osFactor; ++phase)
        {
            const float* recent = power + kHistory - static_cast<int>(whole[static_cast<size_t>(phase)]);
            const float f = fraction[static_cast<size_t>(phase)];
            float* aligned = envelopes + phase;
            for (int i = 0; i < numSamples; ++i)
                aligned[i * osFactor] = recent[i] + (recent[i - 1] - recent[i]) * f;
        }
        // Pass 3: the law on every phase, in place.
        vcaLawGains(envelopes, envelopes, numSamples * osFactor, thresholdDb, slope);
        d.envelope = envelopes[numSamples * osFactor - 1];
    }

    // The VCA output gain for a knob value (one-entry cache: the knob moves
    // per host sample only while the auto-makeup ramp runs).
    float vcaOutputGainFor(float outputDb) noexcept
    {
        if (!(outputDb == vcaOutputDb))
        {
            vcaOutputDb = outputDb;
            vcaOutputGain = decibelsToGain(outputDb);
        }
        return vcaOutputGain;
    }

    int oversamplingFactor() const noexcept { return osFactor; }

    float gainReduction(MultiCompMode mode, int ch) const noexcept
    {
        ch = std::clamp(ch, 0, 1);
        switch (mode)
        {
            case MultiCompMode::Opto: return gainToDecibels(optoCell.meterGain(ch))
                - opto[static_cast<size_t>(ch)].meterCorrectionDb;
            // The arm that is not running is at rest.
            case MultiCompMode::FET: return gainToDecibels(fetBlackStage.gain(ch) * fetMeasuredAll.gain(ch));
            case MultiCompMode::VCA: return gainToDecibels(vca[ch].envelope);
            case MultiCompMode::Bus: return gainToDecibels(bus[ch].envelope);
            case MultiCompMode::FetBlue: return gainToDecibels(fetBlueStage.gain(ch));
            case MultiCompMode::StudioVCA: return static_cast<float>(studioVca[ch].attack);
            case MultiCompMode::Digital: return gainToDecibels(static_cast<float>(digital[ch].envelope));
            case MultiCompMode::Multiband: break;
        }
        return 0.0f;
    }

    void clearFetProgramme(int channel) noexcept { fetMeasuredAll.clearProgramme(channel); }

    void setBusSidechainControls(float highPassFrequency,
                                 float lowFrequency, float lowGain,
                                 float highFrequency, float highGain) noexcept
    {
        const float rate = static_cast<float>(fs * osFactor);
        const float hp = std::clamp(highPassFrequency, 0.0f, 500.0f);
        const float lowF = std::clamp(lowFrequency, 60.0f, 500.0f);
        const float lowG = std::clamp(lowGain, -12.0f, 12.0f);
        const float highF = std::clamp(highFrequency, 2000.0f, 16000.0f);
        const float highG = std::clamp(highGain, -12.0f, 12.0f);
        // renderBusOutput advances this high-pass only while SC FILTER is
        // engaged, so while it is off the filter freezes holding whatever it
        // last ran with. Clear that stale history on the edge back to engaged,
        // before the first newly filtered sample reaches the detector; this
        // mirrors the VCA sidechain tilt's PULL/SC edge in MultiCompDSP.cpp.
        // Retuning alone must NOT reset it: a continuously running filter's
        // state is current, and clearing it injects a larger transient than
        // letting it settle (measured 3x to 12x worse across corner/tone).
        if (hp >= 1.0f && busSidechainHighPassFrequency < 1.0f)
            for (auto& filter : busSidechainHighPass) filter.reset();
        if (rate != busSidechainRate || hp != busSidechainHighPassFrequency)
            for (auto& filter : busSidechainHighPass)
                filter.setHighPass(rate, std::max(hp, 20.0f), 0.5f);
        if (rate != busSidechainRate || lowF != busSidechainLowFrequency
            || lowG != busSidechainLowGain)
            for (auto& filter : busSidechainLowShelf)
                filter.setCoeffs(sidechainLowShelfCoeffs(rate, lowF, lowG));
        if (rate != busSidechainRate || highF != busSidechainHighFrequency
            || highG != busSidechainHighGain)
            for (auto& filter : busSidechainHighShelf)
                filter.setCoeffs(sidechainHighShelfCoeffs(rate, highF, highG));
        busSidechainRate = rate;
        busSidechainHighPassFrequency = hp;
        busSidechainLowFrequency = lowF;
        busSidechainLowGain = lowG;
        busSidechainHighFrequency = highF;
        busSidechainHighGain = highG;
    }

    void processBusPair(float inputLeft, float inputRight,
                        float sidechainLeft, float sidechainRight,
                        const MultiCompParameterState& p, float mix,
                        bool external, float linkAmount,
                        float& outputLeft, float& outputRight) noexcept
    {
        auto& left = bus[0];
        auto& right = bus[1];
        const float leftLevel = external ? busRectified(left.externalCompressed) : busFeedbackMagnitude(left, 0);
        const float rightLevel = external ? busRectified(right.externalCompressed) : busFeedbackMagnitude(right, 1);
        const bool due = busDetectorDue(left);
        right.detectorPhase = left.detectorPhase;       // the pair runs on one clock
        if (due)
        {
            const double leftDrive = busSidechainDrive(leftLevel, p), rightDrive = busSidechainDrive(rightLevel, p);
            const double linked = busLaw::linkedDrive(leftDrive, rightDrive);
            const double amount = std::clamp(linkAmount, 0.0f, 1.0f);
            advanceBusEnvelope(left, leftDrive + (linked - leftDrive) * amount, p);
            advanceBusEnvelope(right, rightDrive + (linked - rightDrive) * amount, p);
        }
        const float drive = busDrive(p);
        left.externalCompressed = sidechainLeft * drive * left.detectorEnvelope;
        right.externalCompressed = sidechainRight * drive * right.detectorEnvelope;
        outputLeft = renderBusOutput(inputLeft, 0, p, mix);
        outputRight = renderBusOutput(inputRight, 1, p, mix);
    }

    // Studio VCA at the host rate (the mode's factor is 1; MultiCompDSP::processStudioVcaRange): one channel's gain
    // for n samples from its detector levels (linear peak, before the input gain), as linear factors in `gains`.
    // `levels` is scratch (it ends up holding the levels over threshold in dB). The caller applies the input gain
    // to the audio as well (studioVcaInputGain()).
    void studioVcaGains(int ch, float* levels, int n, const MultiCompParameterState& p, float* gains) noexcept
    {
        const float threshold = p.studioVcaThreshold.load(std::memory_order_relaxed);
        const studioVcaLaw::StaticLaw& law = studioVcaStaticLawFor(p);
        const float inputGain = studioVcaInputGain(p);
        const studioVcaLaw::Coefficients& c = studioVcaCoefficientsFor(p);
        auto& g = studioVca[static_cast<size_t>(std::clamp(ch, 0, 1))];
        // 20 log10(level * input gain) - threshold, four lanes at a time; the floor (-240 dBFS) is far below
        // every setting's knee.
        float* overDb = levels;
        for (int i = 0; i < n; ++i) overDb[i] = std::max(levels[i] * inputGain, 1.0e-12f);
        int k = 0;
        for (; k + 4 <= n; k += 4) fastmath::log2x4(overDb + k, overDb + k);
        for (; k < n; ++k) overDb[k] = fastmath::log2(overDb[k]);
        for (int i = 0; i < n; ++i) overDb[i] = kTwentyLog10Of2 * overDb[i] - threshold;
        // The gain computer feeds back on itself, so it runs sample by sample; its gain in dB becomes a power of
        // two, four lanes at a time.
        g.run(n, [&](int i) noexcept { return law.gainDb(overDb[i]); }, c, gains);
        for (int i = 0; i < n; ++i) gains[i] *= kLog2Of10Over20;
        k = 0;
        for (; k + 4 <= n; k += 4) fastmath::exp2x4(gains + k, gains + k);
        for (; k < n; ++k) gains[k] = fastmath::exp2(gains[k]);
    }

    // Whether the two channels' gain computers hold the same state, as a fully linked pair's do from a reset on.
    // Such a pair needs one computation: channel 0's, which studioVcaShareChannel() then hands to channel 1. The
    // Auto rate state counts even under fixed release, which leaves it alone: a pair whose rates parted in Auto
    // under a partial link or Dual / Mid-Side keeps computing both channels (same output) until a reset.
    bool studioVcaChannelsAgree() const noexcept { return studioVca[0] == studioVca[1]; }
    void studioVcaShareChannel() noexcept { studioVca[1] = studioVca[0]; }

    float studioVcaInputGain(const MultiCompParameterState& p) noexcept
    {
        const float inputDb = p.studioVcaInput.load(std::memory_order_relaxed);
        if (inputDb != studioVcaInputDb)
        {
            studioVcaInputDb = inputDb;
            studioVcaInputGainValue = decibelsToGain(inputDb);
        }
        return studioVcaInputGainValue;
    }

    const studioVcaLaw::StaticLaw& studioVcaStaticLawFor(const MultiCompParameterState& p) noexcept
    {
        const float ratio = p.studioVcaRatio.load(std::memory_order_relaxed);
        if (ratio != studioVcaStaticLawRatio)
        {
            studioVcaStaticLawRatio = ratio;
            studioVcaStaticLaw.set(ratio);
        }
        return studioVcaStaticLaw;
    }

    const studioVcaLaw::Coefficients& studioVcaCoefficientsFor(const MultiCompParameterState& p) noexcept
    {
        const float attack = p.studioVcaAttack.load(std::memory_order_relaxed);
        const float release = p.studioVcaRelease.load(std::memory_order_relaxed);
        const bool autoRelease = p.studioVcaAutoRelease.load(std::memory_order_relaxed);
        const double rate = fs * osFactor;
        if (attack != studioVcaCoefficientAttack || release != studioVcaCoefficientRelease
            || autoRelease != studioVcaCoefficientAuto || rate != studioVcaCoefficientRate)
        {
            studioVcaCoefficientAttack = attack;
            studioVcaCoefficientRelease = release;
            studioVcaCoefficientAuto = autoRelease;
            studioVcaCoefficientRate = rate;
            studioVcaCoefficients = studioVcaLaw::coefficients(attack, release, autoRelease, rate);
        }
        return studioVcaCoefficients;
    }

    // Opto's output-stage oversampling adds a constant latency (host samples).
    int optoStageLatencySamples() const noexcept
    {
        return optoStageLatencyHost(fs);
    }
    // The Oversampling setting's factor (1, 2 or 4). At a fast host it exceeds Opto's mode factor
    // (fixedRateModeFactor()); the output stage oversamples when the setting asks for it. Until it is set the stage
    // follows the mode factor.
    void setOptoSettingFactor(int settingFactor) noexcept
    {
        if (settingFactor == optoSettingFactor) return;
        optoSettingFactor = settingFactor;
        configureOptoStage();
    }

    // OPTO stereo link (see kOptoLinkAtDriveDefault). MultiCompDSP asks which
    // form is active and hands over the link amount once per sample.
    bool optoCanPairIndependentChannels() const noexcept { return optoCell.canPairIndependentChannels(); }
    bool optoLinksAtDrive() const noexcept { return optoLinkAtDrive; }

    // What processOptoPreStage() hands the output stage for one phase.
    struct OptoStageFeed
    {
        float input = 0.0f;         // the stage's input
        float settledGain = 1.0f;   // the settled-power correction, before its delay
        float meterGain = 1.0f;     // the gain-law corrections, before their delay
        bool muted = false;         // Gain at zero: the stage runs on silence, the output is 0
    };

    // One stereo sample of OPTO up to the output stage, which then runs over the block (optoStageBlock()). With a
    // link amount set the two cells advance together from their linked light (OptoCell::processLightPair) and each
    // channel's audio takes the gain that call hands back; without one, each channel runs on its own.
    void optoPreStagePair(const std::array<float, 2>& input, const std::array<float, 2>& sidechain,
                          const MultiCompParameterState& p, bool external,
                          const std::array<float, 2>& detector, OptoStageFeed& left, OptoStageFeed& right) noexcept
    {
        if (!optoCell.linked() && !optoCanPairIndependentChannels())
        {
            processOptoPreStage(input[0], 0, sidechain[0], p, external, detector[0], true, false, 1.0f, left);
            processOptoPreStage(input[1], 1, sidechain[1], p, external, detector[1], true, false, 1.0f, right);
            return;
        }
        const auto oldGain = optoCell.processLightPair(input, sidechain, external,
            detector, p.optoLimit.load(std::memory_order_relaxed),
            p.optoPeakReduction.load(std::memory_order_relaxed));
        if constexpr (!kOptoToneSynthesisEnabled && !kOptoClassifierCorrectionsEnabled && kOptoPreHighPassAhead)
        {   // processOptoPreStage()'s shipped path for both channels (the element's lanes at once)
            optoApplyGainPair(input, oldGain, p.optoPeakReduction.load(std::memory_order_relaxed),
                              p.optoGain.load(std::memory_order_relaxed), left, right);
            return;
        }
        processOptoPreStage(input[0], 0, sidechain[0], p, external, detector[0], true, true, oldGain[0], left);
        processOptoPreStage(input[1], 1, sidechain[1], p, external, detector[1], true, true, oldGain[1], right);
    }

    OPTO_FORCE_INLINE void optoApplyGainPair(const std::array<float, 2>& input, const std::array<float, 2>& oldGain,
                                             float peakReduction, float gainKnob,
                                             OptoStageFeed& left, OptoStageFeed& right) noexcept
    {
        const std::array<float, 2> cellInput{{optoPreHighPass[0].process(input[0]), optoPreHighPass[1].process(input[1])}};
        const std::array<float, 2> audio{{optoShelf[0].process(cellInput[0]), optoShelf[1].process(cellInput[1])}};
        const auto term = optoCell.elementTermPair(cellInput, oldGain, peakReduction);
        if (!(gainKnob == optoMakeupKnob))
        {
            optoMakeupKnob = gainKnob;
            optoMakeup = optoKnobToLinearGain(gainKnob);
        }
        const float makeup = optoMakeup;
        OptoStageFeed* feeds[2] = {&left, &right};
        for (size_t c = 0; c < 2; ++c)
        {
            if (makeup == 0.0f)
                *feeds[c] = OptoStageFeed{0.0f, 1.0f, 1.0f, true};
            else
            {
                const float compressed = (audio[c] - term[c]) * oldGain[c];
                feeds[c]->input = (compressed + 0.0f) * makeup;
                feeds[c]->muted = false;
                feeds[c]->settledGain = 1.0f;
                feeds[c]->meterGain = 1.0f;
            }
        }
    }

    // optoPreStagePair() over a block, where the cell steps once per two phases; false where it does not.
    bool tryOptoPreStagePairBlock(const float* audioLeft, const float* audioRight,
                                  const float* keyLeft, const float* keyRight,
                                  const MultiCompParameterState& p, const float* gainKnob,
                                  int samples, OptoStageFeed* left, OptoStageFeed* right) noexcept
    {
        if constexpr (kOptoToneSynthesisEnabled || kOptoClassifierCorrectionsEnabled || !kOptoPreHighPassAhead)
            return false;
        if (osFactor < 2 || !optoCell.canStepTwoPhases() || (!optoCell.linked() && !optoCanPairIndependentChannels()))
            return false;
        const int factor = osFactor;
        const float peakReduction = p.optoPeakReduction.load(std::memory_order_relaxed);
        const bool limit = p.optoLimit.load(std::memory_order_relaxed);
        // With a complete pair of phases per tick, the detector reads only
        // the second key. Its feedback uses its own gain, so the filters
        // and element meter can run afterwards at the full audio rate.
        // Store the shared gain in the second feed until both inputs use it.
        for (int k = 1; k < samples * factor; k += 2)
        {
            const std::array<float, 2> key{{keyLeft[k], keyRight[k]}};
            const auto gain = optoCell.stepLightPair({{audioLeft[k], audioRight[k]}}, key, false, key, limit, peakReduction);
            left[k].input = gain[0];
            right[k].input = gain[1];
        }
        for (int i = 0; i < samples; ++i)
            for (int phase = 0; phase < factor; phase += 2)
            {
                const int k = i * factor + phase;
                const std::array<float, 2> gain{{left[k + 1].input, right[k + 1].input}};
                for (int j = k; j < k + 2; ++j)
                    optoApplyGainPair({{audioLeft[j], audioRight[j]}}, gain, peakReduction, gainKnob[i], left[j], right[j]);
            }
        return true;
    }

    // As in the stereo block path, save the gain from before each tick.
    // The second phase holds it until both audio phases have consumed it.
    bool tryOptoPreStageMonoBlock(const float* audio, const float* key, MultiCompParameterState& p,
                                 const float* gainKnob, int samples, OptoStageFeed* feeds) noexcept
    {
        if constexpr (kOptoToneSynthesisEnabled || kOptoClassifierCorrectionsEnabled || !kOptoPreHighPassAhead)
            return false;
        if (osFactor < 2 || !optoCell.canStepTwoPhases())
            return false;
        const int factor = osFactor;
        const float peakReduction = p.optoPeakReduction.load(std::memory_order_relaxed);
        const bool limit = p.optoLimit.load(std::memory_order_relaxed);
        for (int k = 1; k < samples * factor; k += 2)
        {
            feeds[k].input = optoCell.gain(0);
            optoCell.stepLight(0, audio[k], 0.0f, key[k], false, key[k], true, limit, peakReduction);
        }
        for (int i = 0; i < samples; ++i)
        {
            p.optoGain.store(gainKnob[i], std::memory_order_relaxed);
            for (int phase = 0; phase < factor; phase += 2)
            {
                const int k = i * factor + phase;
                const float gain = feeds[k + 1].input;
                for (int j = k; j < k + 2; ++j)
                    processOptoPreStage(audio[j], 0, key[j], p, false, key[j], true, true, gain, feeds[j]);
            }
        }
        return true;
    }

    void optoPreStage(float input, int ch, float sidechain, const MultiCompParameterState& p, bool external,
                      float optoDetector, bool useOptoDetector, OptoStageFeed& feed) noexcept
    {
        processOptoPreStage(input, std::clamp(ch, 0, 1), sidechain, p, external, optoDetector, useOptoDetector,
                            false, 1.0f, feed);
    }
    // optoStageSample() for `count` consecutive phases of one channel (count
    // at most 4 x the prepared block): each stage element over the block, in
    // optoStageSample()'s order per phase.
    void optoStageBlock(int ch, const OptoStageFeed* feeds, int count, float* outputs) noexcept
    {
        if (count <= 0) return;
        const size_t c = static_cast<size_t>(std::clamp(ch, 0, 1));
        const bool unity = optoStageCurveBlock(c, feeds, count, outputs);
        for (int k = 0; k < count; ++k) outputs[k] = optoPostHighPass[c].process(outputs[k]);
        if (!unity) optoStageGainBlock(c, feeds, count, outputs);
    }
    // optoStageBlock() for both channels: each channel's arithmetic unchanged, with the two post high-passes
    // (recursions bound by their own latency) interleaved in one loop.
    void optoStageBlockPair(const OptoStageFeed* feeds0, const OptoStageFeed* feeds1, int count, float* outputs0,
                            float* outputs1) noexcept
    {
        if (count <= 0) return;
        const bool unity0 = optoStageCurveBlock(0, feeds0, count, outputs0);
        const bool unity1 = optoStageCurveBlock(1, feeds1, count, outputs1);
        OptoSubsonicHighPass::processPairBlock(optoPostHighPass[0], optoPostHighPass[1], outputs0, outputs1, count);
        if (!unity0) optoStageGainBlock(0, feeds0, count, outputs0);
        if (!unity1) optoStageGainBlock(1, feeds1, count, outputs1);
    }
    // optoStageBlock()'s steps ahead of and behind the post high-pass.
    bool optoStageCurveBlock(size_t c, const OptoStageFeed* feeds, int count, float* outputs) noexcept
    {
        float* stage = optoStageScratch.data();
        float* work = stage + count;
        // Check while gathering the inputs. A mute must still silence the
        // filtered output, and a non-unity delayed gain can outlast its feed.
        bool unity = true;
        for (int k = 0; k < count; ++k)
        {
            stage[k] = feeds[k].muted ? 0.0f : feeds[k].input;
            unity &= !feeds[k].muted && feeds[k].settledGain == 1.0f && feeds[k].meterGain == 1.0f;
        }
        auto& d = opto[c];
        d.stage.processBlock(stage, outputs, count, optocurve::OutputCurve{}, work);
        return unity && d.settledGainDelay.allOnes() && d.meterGainDelay.allOnes();
    }
    void optoStageGainBlock(size_t c, const OptoStageFeed* feeds, int count, float* outputs) noexcept
    {
        auto& d = opto[c];
        float* settled = optoStageScratch.data();
        float* meter = settled + count;
        for (int k = 0; k < count; ++k)
        {
            const bool muted = feeds[k].muted;
            settled[k] = muted ? 1.0f : feeds[k].settledGain;
            meter[k] = muted ? 1.0f : feeds[k].meterGain;
        }
        const int stageDelay = d.stage.delaySamples();
        const bool settledUnity = d.settledGainDelay.processBlock(settled, count, stageDelay);
        const bool meterUnity = d.meterGainDelay.processBlock(meter, count, stageDelay);
        if (settledUnity && meterUnity)   // x * 1 * 1 is x
            for (int k = 0; k < count; ++k) outputs[k] = feeds[k].muted ? 0.0f : outputs[k];
        else
            for (int k = 0; k < count; ++k)
                outputs[k] = feeds[k].muted ? 0.0f : outputs[k] * settled[k] * meter[k];
    }

    void setOptoLinkWeight(float weight) noexcept
    {
        optoCell.setLinkWeight(optoLinkAtDrive ? weight : 0.0f);
    }
    // Lab-only switches; the plugin always runs the defaults.
    void setOptoLinkAtDrive(bool on) noexcept { optoLinkAtDrive = on; }
    void setOptoFloorLaw(const std::array<float, 6>& law) noexcept { optoCell.setFloorLaw(law); }
    void setOptoFluxLaw(const std::array<float, 6>& law) noexcept { optoCell.setFluxLaw(law); }
#if !defined(MULTICOMP_FIXED_OPTO_CALIBRATION)
    void setOptoCellConstants(const std::array<float, kOptoCellDefaults.size()>& values) noexcept
    {
        optoCell.setParams(optoCellParamsFrom(values));
    }
#endif

    // Whether a FET mode runs the circuit of MultiCompFetStage.hpp: always, but for FET BLACK's All buttons on the
    // Measured curve, which keep the feed-forward arm that process() steps.
    static bool fetCircuitRuns(MultiCompMode mode, const MultiCompParameterState& p) noexcept
    {
        return mode == MultiCompMode::FetBlue || p.fetCurve.load(std::memory_order_relaxed) == 0
            || p.fetRatio.load(std::memory_order_relaxed) < FetBlackVoice::kAllButtons;
    }

    // A block of a FET mode on the circuit, in two parts: up to its gain at the host rate and, on that audio oversampled,
    // from there on (FetStage). `easing` is room for a block, `followed` for one behind kFetPast samples.
    static constexpr int kFetPast = FetStage<FetBlackVoice>::kPast;
    void reduceFetBlock(MultiCompMode mode, int channelCount, const MultiCompParameterState& p, float link, int samples,
                        float* const* audio, float* const* key, float* const* easing, float* const* followed) noexcept
    {
        FetControls controls = fetBlackControls(p);
        if (mode == MultiCompMode::FetBlue)
        {
            constexpr auto relaxed = std::memory_order_relaxed;
            controls.atSlo = fetBlueAttackAtSlo(controls.attack);
            controls.ratio = p.fetBlueRatio.load(relaxed);
            controls.headroomStep = p.fetBlueHeadroom.load(relaxed);
            controls.sideChainFilter = p.fetBlueScFilter.load(relaxed);
            fetBlueStage.reduce(channelCount, controls, link, samples, audio, key, nullptr, followed);
            return;
        }
        // FET BLACK's Transient extension eases the reduction the audio gets while a hit lasts.
        const float transient = fetTransientAmount(p);
        const bool eased = transient > 0.0f;
        if (eased)
            for (int ch = 0; ch < channelCount; ++ch)
                for (int i = 0; i < samples; ++i)
                    easing[ch][i] = fetTransientShaper.processSmoothed(audio[ch][i], ch, transient);
        else
            fetTransientShaper.idle();
        fetBlackStage.reduce(channelCount, controls, link, samples, audio, key, eased ? easing : nullptr, followed);
    }
    void finishFetBlock(MultiCompMode mode, int channelCount, int samples, int factor, const float* late,
                        const float* outputDb, const float* const* audio, const float* const* followed,
                        float* const* out) noexcept
    {
        if (mode == MultiCompMode::FetBlue)
            fetBlueStage.finish(channelCount, samples, factor, late, outputDb, audio, followed, out);
        else
            fetBlackStage.finish(channelCount, samples, factor, late, outputDb, audio, followed, out);
    }

    // FET BLACK's All buttons on the Measured curve: the block's knobs, then one oversampled sample at a time. `key` is
    // the detector's own signal where `keyed`.
    void beginFetMeasuredAll(const MultiCompParameterState& p) noexcept
    {
        fetMeasuredAll.configure(fetBlackControls(p));
        fetMeasuredTransient = fetTransientAmount(p);
        if (fetMeasuredTransient == 0.0f) transientShaper.idle();
    }
    float stepFetMeasuredAll(float input, int ch, float key, bool keyed, float outputDb) noexcept
    {
        const float easing = fetMeasuredTransient > 0.0f ? transientShaper.process(input, ch, fetMeasuredTransient) : 1.0f;
        return fetMeasuredAll.process(input, ch, key, keyed, easing, outputDb);
    }

    // The gain in dB ahead of a FET mode with its Input at `inputDb`.
    static float fetInputKnobGainDb(MultiCompMode mode, float inputDb) noexcept
    {
        const float position = (inputDb + 20.0f) / 60.0f;
        return mode == MultiCompMode::FetBlue ? FetBlueVoice::kInputTrimDb + fetPotDb(FetBlueVoice::kInput, position)
                                              : FetBlackVoice::kInputTrimDb + fetPotDb(FetBlackVoice::kInput, position);
    }

private:
    // FET BLACK's Transient extension, 0 while it is off.
    static float fetTransientAmount(const MultiCompParameterState& p) noexcept
    {
        const float amount = p.fetTransient.load(std::memory_order_relaxed);
        return amount > 0.01f ? amount : 0.0f;
    }
    // What both FET modes share, and FET BLACK's own.
    static FetControls fetBlackControls(const MultiCompParameterState& p) noexcept
    {
        constexpr auto relaxed = std::memory_order_relaxed;
        FetControls c;
        c.inputDb = p.fetInput.load(relaxed);
        c.attack = fetAttackPositionFromMilliseconds(p.fetAttack.load(relaxed));
        c.release = fetReleasePositionFromMilliseconds(p.fetRelease.load(relaxed));
        c.thresholdDb = p.fetThreshold.load(relaxed);
        c.ratio = p.fetRatio.load(relaxed);
        return c;
    }

    void configureOptoStage() noexcept
    {
        const bool oversampled = (optoSettingFactor > 0 ? optoSettingFactor : osFactor) >= 2;
        for (auto& d : opto)
            d.stage.configure(osFactor, optoStageLatencyHost(fs), oversampled);
    }

    // The output stage's own state. The detector, estimator and cell state
    // live in OptoCell (MultiCompOptoCell.hpp).
    struct OptoState
    {
        float gainMean = 1.0f;
        // Two cascaded one-pole low-passes of the cell gain at half the tone
        // frequency (unity at reset, so a fresh instance has no ripple
        // transient); the gain minus this is the ripple the audio scales.
        double rippleGainLow1 = 1.0;
        double rippleGainLow2 = 1.0;
        // Running correlation of the scaled ripple with the audio, so the
        // ripple term adds harmonics without moving the settled level.
        float rippleFundamentalMean = 0.0f;
        // The output stage runs 2x oversampled; everything applied after it
        // is delayed by the same constant latency so alignment is unchanged.
        OptoStageOversampler stage;
        OptoStageDelay settledGainDelay, meterGainDelay;
        float audioPowerMean = 0.0f;
        float broadbandSlowPower = 0.0f;
        float broadbandPowerDeviation = 0.0f;
        float tonePredictionErrorMean = 0.0f;
        float harmonicPredictionErrorMean = 0.0f;
        double toneCurvatureNumeratorMean = 0.0;
        double toneCurvatureDenominatorMean = 0.0;
        float tonePrevious1 = 0.0f;
        float tonePrevious2 = 0.0f;
        int rippleSupportSamples = 0;
        int harmonicSilenceSamples = 0;
        int broadbandSupportSamples = 0;
        int sineSupportSamples = 0;
        float programmeCorrectionDb = 0.0f;
        float toneInputPeak = 0.0f;
        int toneInputPeakHold = 0;
        float toneInputPrevious = 0.0f;
        float toneMeasuredFrequencyHz = 1000.0f;
        int tonePeriodSamples = 0;
        int toneInputSign = 0;
        float cycleInputPeak = 0.0f;
        float previousCycleInputPeak = 0.0f;
        float eventDropCorrectionDb = 0.0f;
        float eventDropSlowCorrectionDb = 0.0f;
        float eventDropDepthScale = 0.0f;
        float shortEventPreviousInput = 0.0f;
        float shortEventPeak = 0.0f;
        float shortEventQuietPeak = 0.0f;
        float shortEventGrDb = 0.0f;
        float shortEventPreviousCorrectionDb = 0.0f;
        float meterCorrectionDb = 0.0f;
        int longEventReleaseAgeSamples = 0;
        bool longEventReleaseActive = false;
        int shortEventAgeSamples = 0;
        int shortEventLastLoudAgeSamples = 0;
        int shortEventQuietSamples = 0;
        int shortEventSilenceSamples = 0;
        float shortEventPowerMean = 0.0f;
        bool shortEventActive = false;
        bool shortEventEnabled = false;
        bool shortEventConsumed = false;
    };
    struct VCAState
    {
        float envelope = 1, rms = 0;
        // Native power history aligns the detector with the upsampling FIR.
        // 4x needs 13.25 native samples, including one interpolation tap.
        std::array<float, 64> rmsHistory{};
        unsigned rmsWrite = 0;
        int phase = 0;
    };
    struct BusState
    {
        // The side chain's timing capacitors, in dB: their voltage is the control, in double because a gain round trip
        // or a float store stalls near unity at high sample rates. Shared by the internal and external detectors.
        busLaw::Capacitors capacitors;
        // Detector-side gain cell: the sidechain sees busDetectorExponent * control.
        float envelope = 1, compressed = 0, detectorEnvelope = 1;
        // Audio-only control after timing; shared across detector handoffs.
        // BusState{} clears it alongside the timing capacitors on prepare/reset.
        // smoothControlDb2 is the second cascaded pole's state; BusState{}
        // clears it the same way.
        float smoothControlDb = 0;
        float smoothControlDb2 = 0;
        // Independent sidechain through a virtual VCA; BusState{} resets it.
        float externalCompressed = 0;
        // Internal feedback is sampled at the host rate; the audio path stays
        // oversampled. BusState{} clears this clock on prepare/reset.
        int detectorPhase = 0;
    };
    // Between the timing capacitor and the audio gain the reference has a low-pass, read directly from its harmonics
    // (2026-12-22): -1.5 dB at 2 kHz, -4.5 at 4, -7.5 at 6, -10.4 at 8, -13.1 at 10 and -16.2 dB at 12 kHz, with the
    // phase of one 3.2 kHz resistor and capacitor, a trapezoidal integrator and a control three quarters of a sample
    // earlier than this one, which would take one more sample of latency. Two poles without it hold the harmonics of a
    // 1 kHz tone within 0.27 dB rms (0.16 dB with that exact timing). The detector does not see them.
    static constexpr float busAudioControlSmoothingHz = 4700.0f;
    float busAudioControlSmoothingStep = 0;
    float digitalPeakCoeff = 0, digitalRmsCoeff = 0;
    // The gain envelopes are double: at high processing rates one step of a long release is below the
    // float spacing near unity gain, and a float envelope settles short of its
    // target for good (Digital held 1.16 dB at 192 kHz with 4x oversampling
    // and a 5 s release).
    struct DigitalState
    {
        double envelope = 1;
        float peak = 0, rms = 0, crest = 1;

        // Key by the full time in samples, including rate, oversampling and
        // adaptive release. Keep the two directions independent on transients.
        struct TimeCoefficient
        {
            double samples = -1.0, value = 0.0;
            double get(double duration) noexcept
            {
                if (duration != samples)
                {
                    samples = duration;
                    value = std::exp(-1.0 / duration);
                }
                return value;
            }
        };
        TimeCoefficient attack, release;
    };

    double fs = 48000.0;
    int osFactor = 1;
    int optoSettingFactor = 0;   // setOptoSettingFactor(); 0: not set
    bool prepared = false;
    std::array<OptoState, 2> opto{};
    OptoCell optoCell;
    bool optoLinkAtDrive = kOptoLinkAtDriveDefault;
    std::array<OptoHfShelf, kChannels> optoShelf{};
    std::array<OptoSubsonicHighPass, kChannels> optoPreHighPass{}, optoPostHighPass{};
    std::array<VCAState, 2> vca{};
    std::array<BusState, 2> bus{};
    FetStage<FetBlackVoice> fetBlackStage;
    FetStage<FetBlueVoice> fetBlueStage;
    FetMeasuredAll fetMeasuredAll;
    float fetMeasuredTransient = 0.0f;   // the block's (beginFetMeasuredAll)
    std::array<studioVcaLaw::GainComputer, 2> studioVca{};
    // studioVcaGains()'s static law, coefficients and input gain, recomputed only when their inputs change.
    studioVcaLaw::StaticLaw studioVcaStaticLaw{};
    float studioVcaStaticLawRatio = -1.0f;
    studioVcaLaw::Coefficients studioVcaCoefficients{};
    float studioVcaCoefficientAttack = -1.0f, studioVcaCoefficientRelease = -1.0f;
    double studioVcaCoefficientRate = -1.0;
    bool studioVcaCoefficientAuto = false;
    float studioVcaInputDb = 0.0f, studioVcaInputGainValue = 1.0f;   // decibelsToGain(0) is exactly 1
    std::array<DigitalState, 2> digital{};
    // busLaw::headroomDrive() is a std::pow evaluated two to three times per
    // channel per oversampled sample for a value that only changes when the
    // HEADROOM switch moves. Memoise it on the switch position; the cached
    // result is the same float the call would have returned. The output
    // ceiling's headroom compensation is memoised with it, so the wet path
    // multiplies instead of dividing by the drive every sample.
    int busDrivePosition = -1;
    float busDriveValue = 1.0f;
    float busCeilingScale = busCeilingReference;   // busCeilingReference / busDriveValue
    // The same for the makeup gain (renderBusOutput) and the detector's gain to the
    // threshold (busSidechainDrive): each is recomputed only when its control moves.
    float busMakeupMemoDb = 0.0f, busMakeupMemoGain = 1.0f;   // decibelsToGain(0) is exactly 1
    float busThresholdMemoDb = 0.0f;
    double busThresholdMemoGain = 1.0;                         // busLaw::thresholdGain(0) is exactly 1
    busLaw::SideChain busSideChain;                            // updateRateCoefficients
    // The compressed feedback signal has its own low-frequency coupling.
    // Reuse the shared filter; prepare/reset clear each channel's history,
    // and runtime oversampling changes refresh its pole without discarding it.
    std::array<DCBlocker, 2> busFeedbackCoupling;
    std::array<GuardedBiquad, 2> busSidechainHighPass;
    // The low shelf runs in double: at the mode rate its corner is far below the rate (sidechainLowShelfCoeffs).
    std::array<DoubleBiquad, 2> busSidechainLowShelf;
    std::array<Biquad, 2> busSidechainHighShelf;
    float busSidechainRate = 0.0f;
    float busSidechainHighPassFrequency = -1.0f;
    float busSidechainLowFrequency = -1.0f, busSidechainLowGain = 0.0f;
    float busSidechainHighFrequency = -1.0f, busSidechainHighGain = 0.0f;
    std::array<std::vector<float>, kChannels> digitalDelay;
    std::array<int, 2> digitalWrite{{0, 0}};

    std::array<HardwareEmulation::TransformerEmulation, 2> inputTransformerBus, outputTransformerBus;
    HardwareEmulation::StereoConvolution busConvolution;
    MultiCompTransientShaper fetTransientShaper, transientShaper;   // the circuit's at the host rate; the feed-forward arm's

    float optoInvSampleRate = 1.0f / 48000.0f;
    float optoMakeupKnob = std::numeric_limits<float>::quiet_NaN(), optoMakeup = 1.0f;   // processOptoPreStage()
    std::vector<float> optoStageScratch;   // optoStageBlock()
    // VCA detector onset limit (MultiCompVcaLaw.hpp), refreshed with the rate.
    float vcaDetectorFloorPower = 0.0f, vcaDetectorRise = 1.0f;
    // 35 ms: the single-constant fit to the reference step family gave
    // 31 ms (attack) / 35 ms (release); at 33 ms our attack and release
    // both read 1-7 ms fast against the reference, so the constant sits
    // at the release fit.
    static constexpr float kVcaRmsSeconds = 0.035f;
    float vcaRmsCoeff = 0.0f;   // host-rate pole of the RMS integrator, refreshed with the rate
    // The COMPRESSION law and the output gain only move with their knobs; the
    // per-sample path reads them through these one-entry caches.
    float vcaSlopePosition = std::numeric_limits<float>::quiet_NaN(), vcaSlope = 0.0f;
    float vcaOutputDb = std::numeric_limits<float>::quiet_NaN(), vcaOutputGain = 1.0f;
    float optoColourPeakRelease = 0;
    float optoShortEventRelease = 0;
    float optoEventDropSlowRelease = 0;
    float optoGainRippleMeanStep = 0;
    double optoGainRippleMeanStepDouble = 0;
    float optoBroadbandSlowStep = 0;
    float optoProgrammeStep = 0;
    int optoGainRippleWarmupSamples = 1;
    int optoBroadbandWarmupSamples = 1;
    int optoTonePeakHoldSamples = 1;
    int optoShortEventQuietSamples = 1;
    int optoShortEventArmSamples = 1;
    int optoShortEventRecurringMaxSamples = 1;
    int optoTonePeriodMaxSamples = 1, optoToneMinimumPeriod = 2, optoToneMaximumPeriod = 2;
    int optoLongEventAgeMaxSamples = 1, optoShortEventGapSamples = 1, optoShortEventAgeMaxSamples = 1;
    float busHardwareGain = 1.0f;
    std::array<float, 3> busHardwareGains{{1.0f, 1.0f, 1.0f}};

    void prepareHardware(double rate)
    {
        auto preparePair = [rate](auto& in, auto& out, const auto& profile, bool enable) {
            in.prepare(rate, 2); in.setProfile(profile.inputTransformer); in.setEnabled(enable);
            out.prepare(rate, 2); out.setProfile(profile.outputTransformer); out.setEnabled(enable);
        };
        // The reference neutral response has two 1.67 Hz coupling poles.
        // Override only this instance; shared profiles and sibling modes retain
        // their existing audio paths. See the BUS dynamics measurement report.
        auto bp = HardwareEmulation::HardwareProfiles::getConsoleBus();
        bp.inputTransformer.dcBlockingFreq = 1.6666667f;
        bp.outputTransformer.dcBlockingFreq = 1.6666667f;
        // The native console bus compressor is linear below its output ceiling; retain coupling
        // and frequency response, but do not add generic transformer colour.
        bp.inputTransformer.saturationAmount = bp.outputTransformer.saturationAmount = 0;
        bp.inputTransformer.hysteresisAmount = bp.outputTransformer.hysteresisAmount = 0;
        bp.inputTransformer.harmonics = {};
        bp.outputTransformer.harmonics = {};
        for (int ch = 0; ch < 2; ++ch) preparePair(inputTransformerBus[ch], outputTransformerBus[ch], bp, true);
        busConvolution.prepare(rate); busConvolution.loadTransformerIR(HardwareEmulation::ShortConvolution::TransformerType::Console_Bus);
        cacheHardwareGains();
        fetMeasuredAll.prepare(fs, [](double r, auto&& resetFn, auto&& sampleFn) { return calibrateChain(r, resetFn, sampleFn); });
        fetMeasuredAll.setRate(rate, osFactor);
        updateHardwareRate(rate);
        selectHardwareGains();
        resetHardware();
        const float sr = static_cast<float>(rate);
        updateRateCoefficients(sr);
    }

    void updateRateCoefficients(float sr) noexcept
    {
        digitalPeakCoeff = std::exp(-1.0f / (0.1f * sr));
        digitalRmsCoeff = std::exp(-1.0f / (0.3f * sr));
        // The BUS control runs once per host sample at every oversampling setting.
        const float busControlRate = sr / static_cast<float>(osFactor);
        busAudioControlSmoothingStep = 1.0f - std::exp(
            -6.2831853f * busAudioControlSmoothingHz / busControlRate);
        busSideChain.prepare(fs);
        for (auto& filter : busFeedbackCoupling) filter.setSampleRate(sr, 1.6666667f);
        optoInvSampleRate = 1.0f / sr;
        for (auto& shelf : optoShelf) shelf.prepare(sr);
        for (auto& filter : optoPreHighPass)
            filter.prepare(sr, kOptoPreHighPassHz, kOptoPreHighPassQ);
        for (auto& filter : optoPostHighPass)
            filter.prepare(sr, kOptoPostHighPassHz, kOptoPostHighPassQ);
        // The VCA detector runs once per host sample, so its limit uses fs.
        vcaDetectorFloorPower = std::pow(10.0f, vcaLaw::kDetectorFloorDb * 0.1f);
        vcaDetectorRise = std::pow(10.0f, vcaLaw::kDetectorRiseDbPerMs * 100.0f / static_cast<float>(fs));
        vcaRmsCoeff = std::exp(-1.0f / (kVcaRmsSeconds * static_cast<float>(fs)));
        // The detector sees the oversampled stream. At 176.4/192 kHz
        // advance light and charge at 88.2/96 kHz, keeping audio and the
        // element meter at the full mode rate. Host FIR delay still uses fs.
        optoCell.setRate(sr, OptoBandwidth::halfDetectorRate(sr));
        optoColourPeakRelease = std::exp(-optoInvSampleRate / 0.040f);
        optoShortEventRelease = std::exp(-optoInvSampleRate / 0.030f);
        optoEventDropSlowRelease = std::exp(-optoInvSampleRate / 0.120f);
        optoGainRippleMeanStep = 1.0f - std::exp(-optoInvSampleRate / 0.020f);
        optoGainRippleMeanStepDouble = 1.0 - std::exp(
            -static_cast<double>(optoInvSampleRate) / 0.020);
        optoBroadbandSlowStep = 1.0f - std::exp(-optoInvSampleRate / 1.0f);
        optoProgrammeStep = 1.0f - std::exp(-optoInvSampleRate / 0.100f);
        optoGainRippleWarmupSamples = std::max(1, static_cast<int>(
            std::lround(0.100f * sr)));
        optoBroadbandWarmupSamples = std::max(1, static_cast<int>(
            std::lround(0.500f * sr)));
        optoTonePeakHoldSamples = std::max(1, static_cast<int>(
            std::lround(0.025f * sr)));
        // A charge fixture switches directly from its burst to a low-level
        // probe.  Detect that probe before it can materially enter the 1 ms
        // analysis window.  Requiring several consecutive small, non-zero
        // samples distinguishes it from the exact-zero gap in the crest gate.
        optoShortEventQuietSamples = std::max(1, static_cast<int>(
            std::lround(0.00012f * sr)));
        optoShortEventArmSamples = std::max(1, static_cast<int>(
            std::lround(0.075f * sr)));
        optoShortEventRecurringMaxSamples = std::max(1, static_cast<int>(
            std::lround(0.600f * sr)));
        // Sample counts processOpto compares against on every sample, in the
        // form it always computed them.
        optoTonePeriodMaxSamples = std::max(1, static_cast<int>(std::lround(0.050f / optoInvSampleRate)));
        optoToneMinimumPeriod = std::max(2, static_cast<int>(
            std::lround(1.0f / (20000.0f * optoInvSampleRate))));
        optoToneMaximumPeriod = std::max(optoToneMinimumPeriod, static_cast<int>(
            std::lround(1.0f / (20.0f * optoInvSampleRate))));
        optoLongEventAgeMaxSamples = std::max(1, static_cast<int>(std::lround(4.0f / optoInvSampleRate)));
        optoShortEventGapSamples = std::max(1, static_cast<int>(std::lround(0.002f / optoInvSampleRate)));
        optoShortEventAgeMaxSamples = std::max(1, static_cast<int>(std::lround(0.100f / optoInvSampleRate)));
    }

    static int hardwareGainIndex(int factor) noexcept
    {
        return factor == 4 ? 2 : (factor == 2 ? 1 : 0);
    }

    void updateHardwareRate(double rate) noexcept
    {
        auto updatePairs = [rate](auto& input, auto& output) {
            for (int ch = 0; ch < 2; ++ch)
            {
                input[ch].setSampleRate(rate);
                output[ch].setSampleRate(rate);
            }
        };
        updatePairs(inputTransformerBus, outputTransformerBus);
    }

    void cacheHardwareGains()
    {
        constexpr int factors[] = {1, 2, 4};
        for (int i = 0; i < 3; ++i)
        {
            const double rate = fs * factors[i];
            updateHardwareRate(rate);
            calibrateBusHardwareGain(rate);
            busHardwareGains[static_cast<size_t>(i)] = busHardwareGain;
        }
    }

    void selectHardwareGains() noexcept
    {
        const size_t index = static_cast<size_t>(hardwareGainIndex(osFactor));
        busHardwareGain = busHardwareGains[index];
    }

    template <typename ResetFn, typename SampleFn>
    static float calibrateChain(double rate, ResetFn&& resetFn, SampleFn&& sampleFn)
    {
        constexpr int calibrationSamples = 4800;
        constexpr float refAmplitude = 0.126f;
        constexpr float refFreq = 1000.0f;
        const float sr = static_cast<float>(rate);
        const float angularStep = 2.0f * kDuskPi * refFreq / sr;
        resetFn();
        const int warmup = static_cast<int>(sr * 0.05f);
        for (int i = 0; i < warmup; ++i)
            (void)sampleFn(refAmplitude * std::sin(angularStep * static_cast<float>(i)));
        double inputRmsSquared = 0.0, outputRmsSquared = 0.0;
        for (int i = 0; i < calibrationSamples; ++i)
        {
            const float input = refAmplitude * std::sin(angularStep * static_cast<float>(warmup + i));
            const float output = sampleFn(input);
            inputRmsSquared += static_cast<double>(input * input);
            outputRmsSquared += static_cast<double>(output * output);
        }
        resetFn();
        return outputRmsSquared > 1.0e-12 && inputRmsSquared > 1.0e-12
            ? 1.0f / static_cast<float>(std::sqrt(outputRmsSquared / inputRmsSquared)) : 1.0f;
    }

    void calibrateBusHardwareGain(double rate)
    {
        busHardwareGain = calibrateChain(rate,
            [this] { inputTransformerBus[0].reset(); outputTransformerBus[0].reset(); busConvolution.reset(); },
            [this](float input) { float x = inputTransformerBus[0].processSample(input, 0); x = outputTransformerBus[0].processSample(x, 0); return busConvolution.processSample(x, 0); });
    }

    void resetHardware() noexcept
    {
        busConvolution.reset();
        for (int ch = 0; ch < 2; ++ch) { inputTransformerBus[ch].reset(); outputTransformerBus[ch].reset(); }
    }

    // The colour blend's own copy of the measured PR 0.7 static law: the
    // 2026-08-21 Compress/Limit measurements with the arithmetic the old
    // static-curve cell applied at PR 70, which keeps the blend
    // sample-identical. Nothing else in the core reads these tables; the
    // cell's static-curve tables and functions were removed on 2026-10-14
    // with the unused generated harmonics header that last called them.
    static constexpr std::array<float, 23> kOptoColourCompressCurve{{
        0.9207f, 1.9474f, 3.1430f, 4.6974f, 6.1696f, 7.6165f,
        9.2638f, 10.8676f, 12.4485f, 13.9366f, 15.7917f, 17.2499f,
        19.0803f, 20.4897f, 22.3318f, 23.8425f, 25.2656f, 26.5058f,
        28.2780f, 29.5828f, 30.6369f, 32.1649f, 32.9052f}};
    static constexpr std::array<float, 23> kOptoColourLimitCurve{{
        0.9379f, 1.9978f, 3.2454f, 4.8601f, 6.4467f, 8.0793f,
        9.6964f, 11.7394f, 13.5249f, 15.2602f, 17.4341f, 19.2438f,
        21.5010f, 23.3864f, 25.7863f, 27.9270f, 30.0609f, 32.0834f,
        34.7103f, 36.8851f, 38.8184f, 40.5691f, 40.9082f}};

    static float optoColourReferenceThresholdDb(bool limit) noexcept
    {
        constexpr std::array<float, 9> compressThresholds{{
            -3.8483f, -10.8579f, -17.0206f, -21.4516f, -25.7740f,
            -33.8121f, -40.1926f, -44.3555f, -45.4059f}};
        constexpr std::array<float, 9> limitThresholds{{
            -4.1256f, -11.1198f, -17.2740f, -21.6889f, -26.0047f,
            -34.0625f, -40.5015f, -44.6568f, -45.6471f}};
        const auto& thresholds = limit ? limitThresholds : compressThresholds;
        const auto& curve = limit ? kOptoColourLimitCurve
                                  : kOptoColourCompressCurve;
        const float onsetOffset = (1.0f - curve[0])
            / ((curve[1] - curve[0]) * 0.5f);
        const float thresholdCorrection = -onsetOffset;
        const float peakReduction = 70.0f;
        const float normalised = std::clamp(peakReduction * 0.01f, 0.0f, 1.0f);
        const float position = (normalised - 0.2f) * 10.0f;
        const size_t index = static_cast<size_t>(position);
        const float fraction = position - static_cast<float>(index);
        return thresholds[index] + thresholdCorrection
            + fraction * (thresholds[index + 1] - thresholds[index]);
    }

    static float optoColourReferenceCurveDb(float overshootDb, bool limit) noexcept
    {
        const auto& curve = limit ? kOptoColourLimitCurve
                                  : kOptoColourCompressCurve;
        const float position = overshootDb * 0.5f;
        // Non-finite input samples are replaced before they reach any state,
        // but a huge finite one overflows the detector, whose level then
        // reads NaN. NaN fails both range tests below and would reach the
        // size_t conversion, which is undefined behaviour (UBSan:
        // float-cast-overflow). +/-inf is rejected too, defensively: -inf
        // already reaches 0 on both curves, and +inf would extrapolate to
        // +inf and leave the caller's blend ratio at 0 or NaN. No level, no
        // colour.
        if (!std::isfinite(position))
            return 0.0f;
        if (position <= 0.0f) {
            if (limit) return std::max(0.0f, curve[0] + position * (curve[1] - curve[0]));
            return curve[0] * std::exp(position * (curve[1] - curve[0]) / curve[0]);
        }
        if (position >= static_cast<float>(curve.size() - 1))
        {
            const float extraPosition
                = position - static_cast<float>(curve.size() - 1);
            if (limit)
                return curve.back() + extraPosition
                    * (curve.back() - curve[curve.size() - 2]);
            constexpr float compressInitialSlope = 1.90f;
            constexpr float slopeTransitionPositions = 0.10f;
            const float tableEndSlope = curve.back()
                - curve[curve.size() - 2];
            if (extraPosition < slopeTransitionPositions)
                return curve.back() + tableEndSlope * extraPosition
                    + (compressInitialSlope - tableEndSlope)
                        * extraPosition * extraPosition
                        / (2.0f * slopeTransitionPositions);
            const float limitSlope = kOptoColourLimitCurve.back()
                - kOptoColourLimitCurve[kOptoColourLimitCurve.size() - 2];
            const float limitContinuation = kOptoColourLimitCurve.back()
                + extraPosition * limitSlope;
            const float transitionValue = curve.back()
                + slopeTransitionPositions
                    * (tableEndSlope + compressInitialSlope) * 0.5f;
            const float limitAtTransition = kOptoColourLimitCurve.back()
                + slopeTransitionPositions * limitSlope;
            const float initialGap = limitAtTransition - transitionValue;
            const float convergenceRate = (compressInitialSlope - limitSlope)
                / initialGap;
            return limitContinuation - initialGap
                * std::exp(-convergenceRate
                    * (extraPosition - slopeTransitionPositions));
        }
        const size_t index = static_cast<size_t>(position);
        const float fraction = position - static_cast<float>(index);
        return curve[index] + fraction * (curve[index + 1] - curve[index]);
    }

    static std::array<float, 4> optoHarmonicRatios(
        float inputLevelDb, float compressionBlend) noexcept
    {
        // Six measured 1 kHz endpoints, stored as linear amplitude ratios
        // (10^(dBc/20)). Interpolating amplitudes makes each table endpoint
        // reproduce its measured dBc value exactly. Measurements outside the
        // -24/-12/-6 dBFS span are clamped because no extrapolation was measured.
        constexpr std::array<float, 3> levels{{-24.0f, -12.0f, -6.0f}};
        constexpr std::array<std::array<float, 4>, 3> uncompressed{{
            {{0.0005565446f, 0.0000726942f, 0.0000030832f, 0.0000058884f}},
            {{0.0021062019f, 0.0001267652f, 0.0000204644f, 0.0000541377f}},
            {{0.0033381051f, 0.0016730156f, 0.0004310226f, 0.0005787620f}}
        }};
        constexpr std::array<std::array<float, 4>, 3> compressed{{
            {{0.0023388372f, 0.0019386526f, 0.0011547820f, 0.0006974290f}},
            {{0.0032322132f, 0.0017278260f, 0.0004645153f, 0.0005217951f}},
            {{0.0021305906f, 0.0016311729f, 0.0003483373f, 0.0003384543f}}
        }};
        size_t lower = 0;
        float levelFraction = 0.0f;
        if (inputLevelDb >= levels.back())
            lower = levels.size() - 1;
        else if (inputLevelDb > levels.front())
        {
            lower = inputLevelDb < levels[1] ? 0u : 1u;
            levelFraction = (inputLevelDb - levels[lower])
                / (levels[lower + 1] - levels[lower]);
        }
        std::array<float, 4> ratios{};
        const size_t upper = std::min(lower + 1, levels.size() - 1);
        const float grFraction = std::clamp(compressionBlend, 0.0f, 1.0f);
        for (size_t harmonic = 0; harmonic < ratios.size(); ++harmonic)
        {
            const float clean = uncompressed[lower][harmonic]
                + (uncompressed[upper][harmonic] - uncompressed[lower][harmonic])
                    * levelFraction;
            const float reduced = compressed[lower][harmonic]
                + (compressed[upper][harmonic] - compressed[lower][harmonic])
                    * levelFraction;
            ratios[harmonic] = clean + (reduced - clean) * grFraction;
        }
        return ratios;
    }

    static float optoShortEventCorrectionDb(int durationSamples,
                                            float peakDbfs,
                                            float peakReduction) noexcept
    {
        // Residual charge at PR 0.70, Compress, measured through the two AUs.
        // The checkerboard cells in the core gate were not fitted: each is the
        // quadratic-in-level prediction from the other three levels at the
        // same duration.  The final zero row makes the onset-only population
        // vanish before settled measurements begin.
        constexpr std::array<float, 5> durations{{
            17.0f, 48.0f, 144.0f, 480.0f, 4800.0f}};
        constexpr std::array<float, 4> levels{{
            -12.0f, -8.0f, -4.0f, -0.25f}};
        constexpr std::array<std::array<float, 4>, 5> correction{{
            {{0.693504f, 1.765942f, 1.902607f, 1.390991f}},
            {{-0.002307f, 0.354538f, 0.157757f, 0.065774f}},
            {{0.854975f, 0.599699f, 0.570413f, -0.027363f}},
            {{0.821206f, 0.662275f, 0.508296f, 0.007319f}},
            {{0.0f, 0.0f, 0.0f, 0.0f}}
        }};
        // R9's charge map is anchored at PR 70.  R8's existing PR 100
        // recovery holdout must not inherit that one-axis refit.
        constexpr std::array<std::array<float, 4>, 5> highPrCorrection{{
            {{1.207076f, 2.566733f, 2.587469f, 1.390991f}},
            {{0.245839f, 0.354538f, 0.479467f, 0.611413f}},
            {{0.980175f, 0.751735f, 0.570413f, 0.442915f}},
            {{0.821206f, 0.793592f, 0.694284f, 0.534704f}},
            {{0.0f, 0.0f, 0.0f, 0.0f}}
        }};
        const auto span = [](float value, const float* points, int count) noexcept {
            struct Result { int lo, hi; float t; };
            if (value <= points[0]) return Result{0, 0, 0.0f};
            if (value >= points[count - 1])
                return Result{count - 1, count - 1, 0.0f};
            int hi = 1;
            while (hi < count && value > points[hi]) ++hi;
            const int lo = hi - 1;
            return Result{lo, hi,
                (value - points[lo]) / (points[hi] - points[lo])};
        };
        const auto ds = span(static_cast<float>(durationSamples),
                             durations.data(), static_cast<int>(durations.size()));
        const auto ls = span(peakDbfs, levels.data(), static_cast<int>(levels.size()));
        const auto levelMix = [&](const auto& table, int duration) noexcept {
            const float a = table[static_cast<size_t>(duration)]
                [static_cast<size_t>(ls.lo)];
            return a + (table[static_cast<size_t>(duration)]
                [static_cast<size_t>(ls.hi)] - a) * ls.t;
        };
        const auto durationMix = [&](const auto& table) noexcept {
            const float a = levelMix(table, ds.lo);
            return a + (levelMix(table, ds.hi) - a) * ds.t;
        };
        const float atPr70 = durationMix(correction);
        const float atPr100 = durationMix(highPrCorrection);
        const float highPrWeight = std::clamp(
            (peakReduction - 70.0f) / 30.0f, 0.0f, 1.0f);
        return atPr70 + (atPr100 - atPr70) * highPrWeight;
    }

    static float optoBroadbandCorrectionDb(float inputRmsDbfs) noexcept
    {
        // PR 0.70 Compress residual measured against the UAD broadband law.
        // -24 dBFS is deliberately absent: linear interpolation from the
        // adjacent fitted rows predicts its held-out residual.
        constexpr std::array<float, 6> levels{{
            -48.0f, -36.0f, -30.0f, -18.0f, -12.0f, 0.0f}};
        constexpr std::array<float, 6> correction{{
            0.0f, 0.544397f, 0.832127f, 0.340355f, 0.263519f, 0.0f}};
        if (inputRmsDbfs <= levels.front()) return correction.front();
        if (inputRmsDbfs >= levels.back()) return correction.back();
        size_t hi = 1;
        while (hi < levels.size() && inputRmsDbfs > levels[hi]) ++hi;
        const size_t lo = hi - 1;
        const float t = (inputRmsDbfs - levels[lo])
            / (levels[hi] - levels[lo]);
        return correction[lo] + (correction[hi] - correction[lo]) * t;
    }

    static float optoDetectorWeightingCorrectionDb(float frequencyHz) noexcept
    {
        constexpr std::array<float, 31> frequencies{{
            20.0f, 25.178508f, 31.697864f, 39.905247f, 50.237728f,
            63.245552f, 79.621437f, 100.237450f, 126.191467f,
            158.865646f, 200.0f, 251.785080f, 316.978638f,
            399.052460f, 502.377289f, 632.455505f, 796.214355f,
            1002.374451f, 1261.914673f, 1588.656494f, 2000.0f,
            2517.850830f, 3169.786377f, 3990.524658f, 5023.772949f,
            6324.555176f, 7962.143555f, 10023.745117f, 12619.146484f,
            15886.564453f, 20000.0f}};
        // Required change in gain reduction at -24 dBFS / PR 0.70.  This is
        // the UAD detector-weighting curve minus the landed R6 curve.
        constexpr std::array<float, 31> correction{{
            -0.462143f, -0.407804f, -0.363029f, -0.354412f, -0.312080f,
            -0.235951f, -0.139738f, -0.060460f, 0.011710f, 0.055458f,
            0.082746f, 0.123899f, 0.207278f, 0.283969f, 0.301318f,
            0.263028f, 0.214356f, 0.194554f, 0.209549f, 0.246582f,
            0.280679f, 0.300428f, 0.286160f, 0.259166f, 0.264597f,
            0.298314f, 0.186614f, 0.090670f, 0.223235f, 0.338185f,
            0.435184f}};
        if (frequencyHz <= frequencies.front()) return correction.front();
        if (frequencyHz >= frequencies.back()) return correction.back();
        size_t hi = 1;
        while (hi < frequencies.size() && frequencyHz > frequencies[hi]) ++hi;
        const size_t lo = hi - 1;
        const float logLo = std::log(frequencies[lo]);
        const float t = (std::log(frequencyHz) - logLo)
            / (std::log(frequencies[hi]) - logLo);
        return correction[lo] + (correction[hi] - correction[lo]) * t;
    }

    static float optoLongEventReleaseCorrectionDb(float gapMs) noexcept
    {
        constexpr std::array<float, 18> gaps{{
            0.0f, 1.0f, 2.0f, 3.0f, 5.0f, 8.0f, 10.0f, 15.0f,
            25.0f, 30.0f, 40.0f, 60.0f, 120.0f, 250.0f, 500.0f,
            1000.0f, 2000.0f, 4000.0f}};
        constexpr std::array<float, 18> correction{{
            0.539774f, 0.539774f, 0.754907f, 0.662672f, 0.757838f,
            0.962865f, 0.941712f, 0.962770f, 0.874412f, 0.828487f,
            0.758302f, 0.617563f, 0.234985f, 0.095107f, 0.275758f,
            0.288961f, 0.203235f, 0.0f}};
        if (gapMs <= gaps.front()) return correction.front();
        if (gapMs >= gaps.back()) return correction.back();
        size_t hi = 1;
        while (hi < gaps.size() && gapMs > gaps[hi]) ++hi;
        const size_t lo = hi - 1;
        const float t = (gapMs - gaps[lo]) / (gaps[hi] - gaps[lo]);
        return correction[lo] + (correction[hi] - correction[lo]) * t;
    }

    static float optoProgrammeCorrectionDb(float peakReduction) noexcept
    {
        constexpr std::array<float, 5> reductions{{
            0.0f, 40.0f, 70.0f, 85.0f, 100.0f}};
        constexpr std::array<float, 5> correction{{
            0.0f, 0.10f, 0.0f, -0.28f, -0.18f}};
        if (peakReduction <= reductions.front()) return correction.front();
        if (peakReduction >= reductions.back()) return correction.back();
        size_t hi = 1;
        while (hi < reductions.size() && peakReduction > reductions[hi]) ++hi;
        const size_t lo = hi - 1;
        const float t = (peakReduction - reductions[lo])
            / (reductions[hi] - reductions[lo]);
        return correction[lo] + (correction[hi] - correction[lo]) * t;
    }

    static float optoLimitAttackLevelWeight(float peakDbfs) noexcept
    {
        constexpr std::array<float, 5> levels{{
            -40.0f, -24.0f, -12.0f, -3.0f, 0.0f}};
        constexpr std::array<float, 5> weights{{
            0.0f, 0.17f, 1.0f, 0.50f, 0.40f}};
        if (peakDbfs <= levels.front()) return weights.front();
        if (peakDbfs >= levels.back()) return weights.back();
        size_t hi = 1;
        while (hi < levels.size() && peakDbfs > levels[hi]) ++hi;
        const size_t lo = hi - 1;
        const float t = (peakDbfs - levels[lo])
            / (levels[hi] - levels[lo]);
        return weights[lo] + (weights[hi] - weights[lo]) * t;
    }

    static float optoOnsetCorrectionDb(float peakReduction,
                                        bool limit) noexcept
    {
        constexpr std::array<float, 9> reductions{{
            20.0f, 30.0f, 40.0f, 50.0f, 60.0f,
            70.0f, 80.0f, 90.0f, 100.0f}};
        constexpr std::array<float, 9> compress{{
            -0.25f, 0.30f, 0.20f, 0.17f, 0.03f,
            0.0f, 0.0f, 0.0f, 0.0f}};
        constexpr std::array<float, 9> limiting{{
            -0.25f, 0.30f, 0.23f, 0.24f, 0.15f,
            0.20f, 0.23f, 0.22f, 0.20f}};
        const auto& correction = limit ? limiting : compress;
        if (peakReduction <= reductions.front()) return correction.front();
        if (peakReduction >= reductions.back()) return correction.back();
        size_t hi = 1;
        while (hi < reductions.size() && peakReduction > reductions[hi]) ++hi;
        const size_t lo = hi - 1;
        const float t = (peakReduction - reductions[lo])
            / (reductions[hi] - reductions[lo]);
        return correction[lo] + (correction[hi] - correction[lo]) * t;
    }

    static float optoCurveCorrectionDb(float peakReduction,
                                        float reductionDb,
                                        bool limit) noexcept
    {
        if (limit) return 0.0f;
        constexpr std::array<float, 3> reductions{{40.0f, 70.0f, 100.0f}};
        constexpr std::array<float, 7> gains{{
            0.0f, 2.0f, 3.25f, 6.2f, 12.75f, 31.0f, 50.0f}};
        constexpr std::array<std::array<float, 7>, 3> correction{{
            {{0.0f, 0.0f, 0.05f, 0.169f, 0.0f, 0.0f, 0.0f}},
            {{0.0f, 0.0f, 0.0f, -0.045f, 0.0f, 0.0f, 0.0f}},
            {{0.0f, 0.0f, -0.112f, -0.037f, -0.303f, -0.437f, -0.437f}}
        }};
        const auto gainMix = [&](size_t row) noexcept {
            if (reductionDb <= gains.front()) return correction[row].front();
            if (reductionDb >= gains.back()) return correction[row].back();
            size_t hi = 1;
            while (hi < gains.size() && reductionDb > gains[hi]) ++hi;
            const size_t lo = hi - 1;
            const float t = (reductionDb - gains[lo])
                / (gains[hi] - gains[lo]);
            return correction[row][lo]
                + (correction[row][hi] - correction[row][lo]) * t;
        };
        if (peakReduction <= reductions.front()) return gainMix(0);
        if (peakReduction >= reductions.back()) return gainMix(2);
        size_t hi = 1;
        while (hi < reductions.size() && peakReduction > reductions[hi]) ++hi;
        const size_t lo = hi - 1;
        const float t = (peakReduction - reductions[lo])
            / (reductions[hi] - reductions[lo]);
        return gainMix(lo) + (gainMix(hi) - gainMix(lo)) * t;
    }

    static float optoSettledPowerCorrectionDb(float frequencyHz,
                                               float inputPeakDbfs) noexcept
    {
        constexpr std::array<float, 12> frequencies{{
            50.0f, 82.41f, 110.0f, 200.0f, 400.0f, 1000.0f,
            2000.0f, 4000.0f, 6000.0f, 8000.0f, 12000.0f, 20000.0f}};
        constexpr std::array<float, 12> correction{{
            0.772f, 0.797f, 0.842f, 0.441f, 0.189f, 0.373f,
            0.401f, 0.191f, 0.108f, 0.147f, 0.545f, 0.370f}};
        const auto interpolate = [](float frequency, const auto& xs,
                                    const auto& ys) noexcept {
            if (frequency <= xs.front()) return ys.front();
            if (frequency >= xs.back()) return ys.back();
            size_t hi = 1;
            while (hi < xs.size() && frequency > xs[hi]) ++hi;
            const size_t lo = hi - 1;
            const float logLo = std::log(xs[lo]);
            const float t = (std::log(frequency) - logLo)
                / (std::log(xs[hi]) - logLo);
            return ys[lo] + (ys[hi] - ys[lo]) * t;
        };
        const float atMinus12 = interpolate(frequencyHz, frequencies, correction);
        constexpr std::array<float, 6> highFrequencies{{
            50.0f, 82.41f, 110.0f, 400.0f, 1000.0f, 4000.0f}};
        constexpr std::array<float, 6> highCorrection{{
            0.895f, 0.491f, 0.651f, 0.189f, 0.418f, 0.393f}};
        const float atMinus6 = interpolate(
            frequencyHz, highFrequencies, highCorrection);
        constexpr std::array<float, 6> maximumCorrection{{
            1.189f, 0.327f, 0.155f, 0.253f, 0.387f, 0.517f}};
        const float atZero = interpolate(
            frequencyHz, highFrequencies, maximumCorrection);
        if (inputPeakDbfs <= -24.0f) return 0.0f;
        if (inputPeakDbfs <= -12.0f)
            return atMinus12 * (inputPeakDbfs + 24.0f) / 12.0f;
        if (inputPeakDbfs <= -6.0f)
            return atMinus12 + (atMinus6 - atMinus12)
                * (inputPeakDbfs + 12.0f) / 6.0f;
        return atMinus6 + (atZero - atMinus6)
            * std::clamp((inputPeakDbfs + 6.0f) / 6.0f, 0.0f, 1.0f);
    }

    float processOpto(float input, int ch, float sidechain,
                      const MultiCompParameterState& p, bool external,
                      float optoDetector, bool useOptoDetector) noexcept
    {
        OptoStageFeed feed;
        processOptoPreStage(input, ch, sidechain, p, external, optoDetector, useOptoDetector,
                            false, 1.0f, feed);
        return optoStageSample(ch, feed);
    }

    // OPTO for one oversampled phase, everything ahead of the output stage:
    // the cell, the colour and harmonic terms and every gain correction. What
    // the stage and the gains behind it need goes into `feed`; optoStageSample()
    // (or optoStageBlock() over many phases) finishes the sample. The output
    // stage, its high-pass and the two aligned gain delays read nothing the
    // corrections compute from them, so they can run later.
    void processOptoPreStage(float input, int ch, float sidechain,
                             const MultiCompParameterState& p, bool external,
                             float optoDetector, bool useOptoDetector,
                             bool cellPreAdvanced, float pairGain, OptoStageFeed& feed) noexcept
    {
        auto& d = opto[ch];
        // Native opto leveler HF rise acts on the audio before harmonic generation:
        // 1 -> 4 kHz fundamentals at -6 dBFS / PR 0 move H2..H5 by
        // +.03/-.12/-.10/-.03 dB where a post-colour shelf predicts
        // +.12/+.30/+.51/+.72 (opto-shelf-placement-20260917). The detector
        // tap stays on the unshelved input.
        // What the cell works on: the input behind the first sub-audio
        // high-pass when that sits ahead of the cell (kOptoPreHighPassAhead).
        const float cellInput = kOptoPreHighPassAhead
            ? optoPreHighPass[ch].process(input) : input;
        const float audio = optoShelf[ch].process(cellInput);
        // `gain` is the physical cell gain applied to this sample. Colour is
        // added later as a residual with no fundamental term, so the static
        // law no longer has to anticipate or invert a colour-stage level shift.
        const float appliedGain = cellPreAdvanced ? pairGain : optoCell.gain(ch);
        // The cell's input element takes its term off the audio ahead of the
        // gain (zero while the element is off).
        const float compressed = (audio - optoCell.elementTerm(
            ch, cellInput, appliedGain,
            p.optoPeakReduction.load(std::memory_order_relaxed))) * appliedGain;
        const bool limit = p.optoLimit.load(std::memory_order_relaxed);
        // Side-chain selection, level estimator, static law and cell
        // populations are OptoCell (MultiCompOptoCell.hpp). It advances this
        // channel to the gain for the next sample and leaves this sample's
        // detector level and dynamic reduction for the colour blend below.
        if (!cellPreAdvanced) optoCell.process(ch, input, compressed, sidechain, external,
                         optoDetector, useOptoDetector, limit,
                         p.optoPeakReduction.load(std::memory_order_relaxed));
        const float dynamicGrDb = optoCell.dynamicGrDb(ch);
        const float gainKnob = p.optoGain.load(std::memory_order_relaxed);
        if (!(gainKnob == optoMakeupKnob))   // a pure function of the knob: evaluated when it moves (NaN: always)
        {
            optoMakeupKnob = gainKnob;
            optoMakeup = optoKnobToLinearGain(gainKnob);
        }
        const float makeup = optoMakeup;
        if constexpr (!kOptoToneSynthesisEnabled && !kOptoClassifierCorrectionsEnabled)
        {
            // The shipped state. With the tone synthesizer and the classifier
            // corrections off, the trackers below feed nothing the output
            // hears: the ripple and harmonic terms are zero, the settled and
            // meter corrections unity (meterCorrectionDb stays 0). They are not
            // run. `+ 0.0f` is the zero terms' sum, so a -0 compressed sample
            // leaves as +0 exactly as before.
            if (makeup == 0.0f)
            {
                if constexpr (!kOptoPreHighPassAhead)
                    optoPreHighPass[ch].process(0.0f);
                feed = OptoStageFeed{0.0f, 1.0f, 1.0f, true};
                return;
            }
            const float cellOutput = (compressed + 0.0f) * makeup;
            feed.input = kOptoPreHighPassAhead
                ? cellOutput : optoPreHighPass[ch].process(cellOutput);
            feed.muted = false;
            feed.settledGain = 1.0f;
            feed.meterGain = 1.0f;
            return;
        }
        const float toneInputAbs = std::abs(input);
        if (toneInputAbs >= d.toneInputPeak)
        {
            d.toneInputPeak = toneInputAbs;
            d.toneInputPeakHold = optoTonePeakHoldSamples;
        }
        else if (d.toneInputPeakHold > 0)
            --d.toneInputPeakHold;
        else
            d.toneInputPeak *= optoColourPeakRelease;
        d.tonePeriodSamples = std::min(d.tonePeriodSamples + 1, optoTonePeriodMaxSamples);
        const int toneInputSign = input >= 0.0f ? 1 : -1;
        d.cycleInputPeak = std::max(d.cycleInputPeak, toneInputAbs);
        if (d.toneInputSign < 0 && toneInputSign > 0)
        {
            if (d.toneMeasuredFrequencyHz >= 900.0f
                && d.toneMeasuredFrequencyHz <= 1100.0f
                && d.previousCycleInputPeak > 0.08f
                && d.cycleInputPeak > 0.01f
                && d.cycleInputPeak < 0.67f * d.previousCycleInputPeak)
            {
                const float dropDepthDb = gainToDecibels(
                    d.previousCycleInputPeak / std::max(
                        d.cycleInputPeak, 1.0e-12f));
                d.eventDropDepthScale = std::clamp(
                    (dropDepthDb - 6.0f) / 14.5f, 0.0f, 1.0f);
                d.eventDropCorrectionDb = 0.25f;
                d.eventDropSlowCorrectionDb = 0.55f;
            }
            d.previousCycleInputPeak = d.cycleInputPeak;
            d.cycleInputPeak = toneInputAbs;
            const int minimumPeriod = optoToneMinimumPeriod;
            const int maximumPeriod = optoToneMaximumPeriod;
            if (d.tonePeriodSamples >= minimumPeriod
                && d.tonePeriodSamples <= maximumPeriod
                && d.toneInputPeak > 1.0e-8f)
                d.toneMeasuredFrequencyHz = 1.0f
                    / (static_cast<float>(d.tonePeriodSamples) * optoInvSampleRate);
            d.tonePeriodSamples = 0;
        }
        d.toneInputSign = toneInputSign;
        d.eventDropCorrectionDb *= optoShortEventRelease;
        d.eventDropSlowCorrectionDb *= optoEventDropSlowRelease;
        // Mean cell gain over the ripple window, for the output-stage drive
        // index of the harmonic calibration below.
        d.gainMean += optoGainRippleMeanStep * (appliedGain - d.gainMean);
        const float audioPower = audio * audio;
        d.audioPowerMean += optoGainRippleMeanStep
            * (audioPower - d.audioPowerMean);
        d.broadbandSlowPower += optoBroadbandSlowStep
            * (d.audioPowerMean - d.broadbandSlowPower);
        d.broadbandPowerDeviation += optoBroadbandSlowStep
            * (std::abs(d.audioPowerMean - d.broadbandSlowPower)
               - d.broadbandPowerDeviation);
        // The harmonic calibration is periodic-tone specific.  A
        // second-order sinusoid predictor separates that condition from
        // ordinary programme material without looking ahead or allocating.
        // Estimate 1 - cos(w) from the second difference,
        // (2 x[n-1] - x[n] - x[n-2]) x[n-1] = 2 (1 - cos w) x[n-1]^2.
        // Forming cos(w) itself and taking acos() in float loses the tone:
        // at the oversampled rate a 50 Hz tone has 1 - cos w = 5e-6, within
        // ~45 float steps of 1.0, and the old estimate read 44.45 Hz.  The
        // curvature form keeps full relative precision; the means are double.
        const double previous1 = d.tonePrevious1;
        const double curvatureNumerator =
            (2.0 * previous1 - audio - d.tonePrevious2) * previous1;
        const double curvatureDenominator = 2.0 * previous1 * previous1;
        d.toneCurvatureNumeratorMean += optoGainRippleMeanStepDouble
            * (curvatureNumerator - d.toneCurvatureNumeratorMean);
        d.toneCurvatureDenominatorMean += optoGainRippleMeanStepDouble
            * (curvatureDenominator - d.toneCurvatureDenominatorMean);
        const double oneMinusCosine = std::clamp(
            d.toneCurvatureNumeratorMean
                / std::max(d.toneCurvatureDenominatorMean, 1.0e-24),
            1.0e-14, 1.9999999);
        const float recurrenceCosine = static_cast<float>(1.0 - oneMinusCosine);
        float harmonicFrequencyHz = d.toneMeasuredFrequencyHz;
        if (d.toneCurvatureDenominatorMean > 1.0e-10)
        {
            const float recurrenceFrequency = static_cast<float>(
                2.0 * std::asin(std::sqrt(0.5 * oneMinusCosine))
                / (6.283185307179586476925286766559 * optoInvSampleRate));
            if (recurrenceFrequency >= 20.0f && recurrenceFrequency <= 20000.0f)
                harmonicFrequencyHz = recurrenceFrequency;
        }
        // Split the cell gain into envelope and ripple at half the tone
        // frequency: the light's ripple sits at 2f and above, so envelope
        // motion (attack, recovery, programme) never reaches the ripple term.
        // A fixed split let a post-burst recovery through as "ripple".
        const double rippleLowStep = 1.0 - std::exp(
            -3.141592653589793238462643383279 * kOptoRippleSplitRatio
                * 2.0 * static_cast<double>(std::clamp(harmonicFrequencyHz, 20.0f, 4000.0f))
                * static_cast<double>(optoInvSampleRate));
        d.rippleGainLow1 += rippleLowStep
            * (static_cast<double>(appliedGain) - d.rippleGainLow1);
        d.rippleGainLow2 += rippleLowStep
            * (d.rippleGainLow1 - d.rippleGainLow2);
        // Keep the landed gain-law classifier on the detector's legacy tone
        // estimate.  The fractional recurrence estimate above belongs only to
        // the final harmonic synthesizer; feeding it back here changed the
        // independently measured output-memory law.
        const float toneRadians = 6.2831853071795864769f
            * optoCell.estimatedFrequencyHz(ch) * optoInvSampleRate;
        const float tonePrediction = 2.0f * std::cos(toneRadians)
            * d.tonePrevious1 - d.tonePrevious2;
        const float tonePredictionError = audio - tonePrediction;
        const float harmonicPrediction = 2.0f * recurrenceCosine
            * d.tonePrevious1 - d.tonePrevious2;
        const float harmonicPredictionError = audio - harmonicPrediction;
        d.tonePredictionErrorMean += optoGainRippleMeanStep
            * (tonePredictionError * tonePredictionError
               - d.tonePredictionErrorMean);
        d.harmonicPredictionErrorMean += optoGainRippleMeanStep
            * (harmonicPredictionError * harmonicPredictionError
               - d.harmonicPredictionErrorMean);
        d.tonePrevious2 = d.tonePrevious1;
        d.tonePrevious1 = audio;
        const bool periodicTone = d.tonePredictionErrorMean
            <= 1.0e-5f * std::max(d.audioPowerMean, 1.0e-12f);
        const bool harmonicPeriodicTone = d.harmonicPredictionErrorMean
            <= 1.0e-5f * std::max(d.audioPowerMean, 1.0e-12f);
        const bool sineLikeInput = d.toneInputPeak * d.toneInputPeak
            < 3.0f * std::max(d.audioPowerMean, 1.0e-12f);
        const bool calibrationTone = sineLikeInput && harmonicPeriodicTone;
        if (sineLikeInput && d.audioPowerMean > 1.0e-10f)
            d.sineSupportSamples = std::min(
                d.sineSupportSamples + 1, optoGainRippleWarmupSamples);
        else
            d.sineSupportSamples = 0;
        const bool stationaryBroadband = d.broadbandSlowPower > 1.0e-10f
            && d.broadbandPowerDeviation
                < 0.065f * d.broadbandSlowPower;
        if (!periodicTone && stationaryBroadband)
            d.broadbandSupportSamples = std::min(
                d.broadbandSupportSamples + 1, optoBroadbandWarmupSamples);
        else
            d.broadbandSupportSamples = 0;
        // The harmonic synthesizer arms only after 100 ms of continuous
        // periodic programme, so isolated events and ordinary programme stay
        // on the landed path.
        if (toneInputAbs < 1.0e-8f)
            d.harmonicSilenceSamples = std::min(
                d.harmonicSilenceSamples + 1, 8);
        else
            d.harmonicSilenceSamples = 0;
        if (d.harmonicSilenceSamples >= 8)
            d.rippleSupportSamples = 0;
        else if (d.audioPowerMean > 1.0e-10f && calibrationTone)
            d.rippleSupportSamples = std::min(
                d.rippleSupportSamples + 1, optoGainRippleWarmupSamples);
        else
            d.rippleSupportSamples = 0;

        if (makeup == 0.0f)
        {
            // Keep the stage's delay lines and the output-side high-passes
            // moving so an unmute is clean: the post high-pass follows the
            // stage's zero-input output (optoStageSample), and the pre
            // high-pass advances with zero when it sits behind the cell (ahead
            // of the cell it has already run on this sample's input above).
            if constexpr (!kOptoPreHighPassAhead)
                optoPreHighPass[ch].process(0.0f);
            feed = OptoStageFeed{0.0f, 1.0f, 1.0f, true};
            return;
        }
        // The native sub-audio high-passes bracket the cell and the output
        // nonlinearity (MultiCompOptoShelf.hpp: the first sits ahead of the
        // cell); the post high-pass removes the DC of the curve's asymmetry,
        // as in native.
        //
        // Cell ripple on the audio branch.  The cell's gain carries the
        // light's ripple at twice the tone frequency; its odd harmonics fall
        // at 6 dB/octave because the cell's fast response integrates that
        // ripple.  MC-2's fast loop is ~1.5x slower than the reference (AM
        // test, tau_eq 14 -> 2.5 ms against 22 -> 10 ms), so its ripple is
        // ~3.5 dB too shallow at every frequency (kOptoCellRippleScale).
        // Scale the ripple part of the gain on the audio path only: the
        // detector feedback, and so the dynamics, are unchanged.  The frequency law is the cell's own; the
        // tone-tracking low-pass only separates ripple from the envelope.
        const float rippleGain = appliedGain
            - static_cast<float>(d.rippleGainLow2);
        const float harmonicPeakReduction = p.optoPeakReduction.load(
            std::memory_order_relaxed);
        // Armed with the harmonic synthesizer (100 ms of periodic tone):
        // on transients the gain minus its low-pass is programme motion, not
        // ripple, and scaling it would change the dynamics.
        const bool harmonicsArmed = kOptoToneSynthesisEnabled
            && d.rippleSupportSamples >= optoGainRippleWarmupSamples;
        const float rippleScale = harmonicsArmed ? kOptoCellRippleScale : 0.0f;
        // Cell distortion, injected at the cell output before Gain and the
        // output stage (MultiCompOptoStructuralHarmonics.hpp).  A causal
        // phase oscillator is recovered from the cell's input (the shelved
        // audio, so the injected harmonics share the fundamental's path from
        // here on) and H2-H7 sine/cosine bases carry the harmonics.  The
        // 100 ms periodicity gate keeps this tone-derived branch out of
        // transients and ordinary programme material.
        const float toneSine = std::clamp(
            audio / std::max(d.toneInputPeak, 1.0e-12f), -2.0f, 2.0f);
        const float previousToneSine = d.toneInputPrevious;
        d.toneInputPrevious = toneSine;
        float cellHarmonics = 0.0f;
        if (harmonicsArmed)
        {   // The phase oscillator and its harmonic bases feed only the armed synthesizer.
            const float phaseStep = 6.2831853071795864769f
                * harmonicFrequencyHz * optoInvSampleRate;
            const float phaseStepSine = std::sin(phaseStep);
            float toneCosine = 0.0f;
            if (std::abs(phaseStepSine) > 1.0e-5f)
                toneCosine = (toneSine * std::cos(phaseStep)
                    - previousToneSine) / phaseStepSine;
            const float phaseMagnitude = std::sqrt(
                toneSine * toneSine + toneCosine * toneCosine);
            const float phaseScale = phaseMagnitude > 1.0e-5f
                ? 1.0f / phaseMagnitude : 0.0f;
            const float unitSine = toneSine * phaseScale;
            const float unitCosine = toneCosine * phaseScale;
            float harmonicSine = 0.0f;
            float harmonicCosine = 1.0f;
            std::array<float, 6> sineBases{};
            std::array<float, 6> cosineBases{};
            size_t harmonicIndex = 0;
            for (int harmonic = 1; harmonic <= 7; ++harmonic)
            {
                const float nextCosine = harmonicCosine * unitCosine
                    - harmonicSine * unitSine;
                const float nextSine = harmonicSine * unitCosine
                    + harmonicCosine * unitSine;
                harmonicCosine = nextCosine;
                harmonicSine = nextSine;
                if (harmonic >= 2)
                {
                    sineBases[harmonicIndex] = harmonicSine;
                    cosineBases[harmonicIndex] = harmonicCosine;
                    ++harmonicIndex;
                }
            }
            const float inputPeakDb = gainToDecibels(
                std::max(d.toneInputPeak, 1.0e-12f));
            const auto shape = optoStructuralHarmonics(
                harmonicFrequencyHz, inputPeakDb, harmonicPeakReduction, limit);
            const float cellFundamental = d.toneInputPeak * d.gainMean;
            const float nyquist = 0.5f
                / (optoInvSampleRate * static_cast<float>(osFactor));
            for (size_t i = 0; i < sineBases.size(); ++i)
                if (static_cast<float>(i + 2) * harmonicFrequencyHz < nyquist)
                    cellHarmonics += cellFundamental
                        * (shape[2 * i] * sineBases[i]
                           + shape[2 * i + 1] * cosineBases[i]);
        }
        // Remove the ripple term's projection onto the fundamental: its job is
        // the odd harmonics; the settled level stays the gain law's.
        float rippleTerm = rippleScale * rippleGain * audio;
        d.rippleFundamentalMean += optoGainRippleMeanStep
            * (rippleTerm * audio - d.rippleFundamentalMean);
        rippleTerm -= d.rippleFundamentalMean
            / std::max(d.audioPowerMean, 1.0e-12f) * audio;
        const float cellOutput = (compressed + rippleTerm + cellHarmonics) * makeup;
        const float out = kOptoPreHighPassAhead
            ? cellOutput : optoPreHighPass[ch].process(cellOutput);
        // Static, memoryless output stage (MultiCompOptoOutputStage.hpp),
        // fitted to the reference's PR 0 H1-H7 over every Gain's drive range.
        // It replaces the linear-to-0.7 segmented curve plus the G3 quadratic:
        // their abrupt knee switched harmonics on within 0.3 dB of drive.
        feed.input = out;
        feed.muted = false;
        // R5's added harmonic power moved the marginal 82.41 Hz / -24 dBFS /
        // PR 100 Compress settled cell from +0.481 to +0.503 dB.  Restore the
        // audio-path power (not the detector state) with a sub-0.03 dB LF-only
        // correction.  The fourth-order PR and frequency tapers make the
        // 1 kHz harmonic calibration effectively unchanged.
        const float prNormalised = std::clamp(
            p.optoPeakReduction.load(std::memory_order_relaxed) * 0.01f,
            0.0f, 1.0f);
        const float prSquared = prNormalised * prNormalised;
        const float settledFrequencyRatio = optoCell.estimatedFrequencyHz(ch) / 200.0f;
        const float settledFrequencySquared = settledFrequencyRatio * settledFrequencyRatio;
        const float settledCorrectionDb = limit || harmonicPeakReduction <= 10.0f
            ? 0.0f
            : 0.027f * prSquared * prSquared
                / (1.0f + settledFrequencySquared * settledFrequencySquared);
        feed.settledGain = kOptoClassifierCorrectionsEnabled
            ? 1.0f + 0.115129255f * settledCorrectionDb : 1.0f;

        const float frequencyHz = d.toneMeasuredFrequencyHz;
        constexpr float shortEventThreshold = 0.0316227766f; // -30 dBFS
        const bool shortEventLoud = std::abs(input) > shortEventThreshold;
        if (d.longEventReleaseActive)
            d.longEventReleaseAgeSamples = std::min(
                d.longEventReleaseAgeSamples + 1, optoLongEventAgeMaxSamples);
        if (!d.shortEventActive && !shortEventLoud)
            d.shortEventSilenceSamples = std::min(
                d.shortEventSilenceSamples + 1,
                optoShortEventRecurringMaxSamples);
        if (shortEventLoud)
        {
            if (!d.shortEventActive)
            {
                const bool recurringEvent = d.shortEventSilenceSamples
                        >= optoShortEventGapSamples
                    && d.shortEventSilenceSamples
                        < optoShortEventRecurringMaxSamples
                    && d.shortEventPreviousCorrectionDb > 0.0f;
                d.shortEventEnabled = !d.shortEventConsumed
                    && d.shortEventSilenceSamples >= optoShortEventArmSamples;
                d.shortEventConsumed = true;
                d.shortEventGrDb = recurringEvent
                    ? d.shortEventPreviousCorrectionDb : 0.0f;
                d.shortEventSilenceSamples = 0;
                d.shortEventActive = true;
                d.shortEventAgeSamples = 0;
                d.shortEventLastLoudAgeSamples = 0;
                d.shortEventPeak = 0.0f;
                d.shortEventQuietPeak = 0.0f;
                d.shortEventPowerMean = 0.0f;
            }
            d.shortEventQuietSamples = 0;
            d.shortEventPeak = std::max(d.shortEventPeak, std::abs(input));
        }
        else if (d.shortEventActive
                 && std::abs(input) < std::min(
                     0.01f, 0.05f * d.shortEventPeak))
        {
            ++d.shortEventQuietSamples;
            d.shortEventQuietPeak = std::max(
                d.shortEventQuietPeak, std::abs(input));
        }
        else if (d.shortEventActive)
        {
            d.shortEventQuietSamples = 0;
            d.shortEventQuietPeak = 0.0f;
        }
        if (d.shortEventActive)
        {
            d.shortEventAgeSamples = std::min(
                d.shortEventAgeSamples + 1, optoShortEventAgeMaxSamples);
            if (shortEventLoud)
                d.shortEventLastLoudAgeSamples = d.shortEventAgeSamples;
            d.shortEventPowerMean += (input * input - d.shortEventPowerMean)
                / static_cast<float>(std::max(d.shortEventAgeSamples, 1));
            const int durationAt48k = std::max(1, static_cast<int>(std::lround(
                static_cast<float>(d.shortEventLastLoudAgeSamples)
                    * 48000.0f * optoInvSampleRate)));
            if (d.shortEventQuietSamples >= optoShortEventQuietSamples)
            {
                const float quietCeiling = std::min(
                    0.01f, 0.05f * d.shortEventPeak);
                const bool quietProbe = d.shortEventQuietPeak > 1.0e-6f
                    && d.shortEventQuietPeak < quietCeiling;
                const float eventCorrectionDb = d.shortEventPeak > 0.08f
                    ? optoShortEventCorrectionDb(
                        durationAt48k,
                        gainToDecibels(std::max(d.shortEventPeak, 1.0e-12f)),
                        p.optoPeakReduction.load(std::memory_order_relaxed))
                    : 0.0f;
                const float eventCrest = d.shortEventPeak / std::sqrt(
                    std::max(d.shortEventPowerMean, 1.0e-12f));
                const bool sineLikeEvent = durationAt48k <= 20
                    || eventCrest < 1.8f;
                d.shortEventPreviousCorrectionDb = sineLikeEvent
                    ? eventCorrectionDb : 0.0f;
                if (durationAt48k >= 4800
                    && sineLikeEvent)
                {
                    d.longEventReleaseActive = true;
                    d.longEventReleaseAgeSamples = 0;
                }
                d.shortEventGrDb = d.shortEventEnabled && quietProbe
                    ? eventCorrectionDb : 0.0f;
                d.shortEventActive = false;
                d.shortEventAgeSamples = 0;
                d.shortEventQuietSamples = 0;
            }
        }
        else
            d.shortEventGrDb *= optoShortEventRelease;
        // Threshold gates below read the ripple-free (20 ms mean) cell
        // reduction.  Gating on the instantaneous reduction switched each
        // correction on and off twice per cycle wherever the cell's ripple
        // straddled the 0.01 dB threshold -- a square-wave gain that put odd
        // harmonics 23 dB above the clean level (50 Hz, -24 dBFS, PR .35).
        const float gateGrDb = -gainToDecibels(std::max(d.gainMean, 1.0e-12f));
        const float shortEventScale = limit ? 0.0f : std::clamp(
            p.optoPeakReduction.load(std::memory_order_relaxed) / 70.0f,
            0.0f, 1.5f);
        const float peakReduction = p.optoPeakReduction.load(
            std::memory_order_relaxed);
        const float broadbandPrWeight = peakReduction <= 70.0f
            ? peakReduction / 70.0f
            : std::max((100.0f - peakReduction) / 30.0f, 0.0f);
        const float broadbandCorrectionDb = !limit && !periodicTone
            && !sineLikeInput
            && stationaryBroadband
            && d.broadbandSupportSamples >= optoBroadbandWarmupSamples
            && gateGrDb > 0.01f
            ? broadbandPrWeight * optoBroadbandCorrectionDb(
                10.0f * std::log10(std::max(d.audioPowerMean, 1.0e-12f)))
            : 0.0f;
        const float detectorWeightingCorrectionDb = !limit && sineLikeInput
            && d.sineSupportSamples >= optoGainRippleWarmupSamples
            && peakReduction > 10.0f
            && gateGrDb > 0.01f
            ? std::clamp((peakReduction - 30.0f) / 40.0f, 0.0f, 1.0f)
                * optoDetectorWeightingCorrectionDb(frequencyHz)
            : 0.0f;
        // This measured release-memory correction does not participate in the
        // isolated charge gate.  Its paired music delta remains below the
        // preregistered clip-noise floor, while removing it fails the separate
        // sixteen-point output-memory gate (0.624 dB RMS versus 0.125 dB).
        const float longEventReleaseCorrectionDb = !limit
            && d.longEventReleaseActive
            ? shortEventScale * optoLongEventReleaseCorrectionDb(
                1000.0f * static_cast<float>(d.longEventReleaseAgeSamples)
                    * optoInvSampleRate)
            : 0.0f;
        const float programmeTargetDb = !limit && !periodicTone
            && !stationaryBroadband && !sineLikeInput
            && gateGrDb > 0.01f
            ? optoProgrammeCorrectionDb(peakReduction) : 0.0f;
        d.programmeCorrectionDb += optoProgrammeStep
            * (programmeTargetDb - d.programmeCorrectionDb);
        const float limitPrWeight = std::max(
            1.0f - std::abs(peakReduction - 60.0f) / 25.0f, 0.0f);
        const float limitAttackSeconds = d.shortEventActive
            ? static_cast<float>(d.shortEventAgeSamples) * optoInvSampleRate
            : 2.0f;
        const float limitAttackCorrectionDb = limit
            ? 1.20f * limitPrWeight
                * optoLimitAttackLevelWeight(gainToDecibels(
                    std::max(d.toneInputPeak, 1.0e-12f)))
                * std::exp(-limitAttackSeconds / 0.040f)
            : 0.0f;
        const float onsetCorrectionDb = sineLikeInput
            && d.sineSupportSamples >= optoGainRippleWarmupSamples
            && peakReduction > 10.0f
            ? optoOnsetCorrectionDb(peakReduction, limit)
                * (std::abs(peakReduction - 40.0f) < 0.5f
                    ? std::clamp((23.75f
                        - p.optoGain.load(std::memory_order_relaxed))
                            / 0.20f, 0.0f, 1.0f)
                    : 1.0f)
                * std::clamp((dynamicGrDb - 0.30f) / 0.60f, 0.0f, 1.0f)
                * std::clamp((3.0f - dynamicGrDb) * 0.5f, 0.0f, 1.0f)
            : 0.0f;
        const float curveCorrectionDb = sineLikeInput
            && d.sineSupportSamples >= optoGainRippleWarmupSamples
            && peakReduction >= 40.0f
            ? optoCurveCorrectionDb(peakReduction, dynamicGrDb, limit)
            : 0.0f;
        const float highCurveCorrectionDb = !limit && sineLikeInput
            && peakReduction >= 95.0f
            ? -optoSettledPowerCorrectionDb(frequencyHz,
                gainToDecibels(std::max(d.toneInputPeak, 1.0e-12f)))
                * std::clamp(
                (gainToDecibels(std::max(d.toneInputPeak, 1.0e-12f))
                    + 6.0f) / 0.30f, 0.0f, 1.0f)
                * std::clamp(
                (-5.0f - gainToDecibels(std::max(
                    d.toneInputPeak, 1.0e-12f))) / 0.30f, 0.0f, 1.0f)
                * std::clamp((dynamicGrDb - 20.0f) / 10.0f, 0.0f, 1.0f)
            : 0.0f;
        const float eventDropPrScale = peakReduction <= 40.0f
            ? 1.8f * std::clamp(peakReduction / 40.0f, 0.0f, 1.0f)
            : peakReduction < 70.0f
                ? 1.8f - 0.8f * (peakReduction - 40.0f) / 30.0f
                : 1.0f;
        const float eventDropCorrectionDb = !limit
            ? eventDropPrScale * d.eventDropDepthScale
                * d.eventDropCorrectionDb
            : 0.0f;
        const float eventDropSlowCorrectionDb = !limit
            ? 0.45f * std::clamp(
                (peakReduction - 70.0f) / 30.0f, 0.0f, 1.0f)
                * d.eventDropDepthScale * d.eventDropSlowCorrectionDb
            : 0.0f;
        const float lfSettledPowerCorrectionDb = !limit && sineLikeInput
            && d.sineSupportSamples >= optoGainRippleWarmupSamples
            ? optoSettledPowerCorrectionDb(frequencyHz,
                gainToDecibels(std::max(d.toneInputPeak, 1.0e-12f)))
                * std::clamp((peakReduction - 70.0f) / 30.0f, 0.0f, 1.0f)
            : 0.0f;
        const float inputPeakDbfs = gainToDecibels(std::max(
            d.toneInputPeak, 1.0e-12f));
        const float hfMidPrCorrectionDb = !limit && sineLikeInput
            ? -0.941f
                * std::clamp(1.0f - std::abs(peakReduction - 85.0f) / 15.0f,
                    0.0f, 1.0f)
                * std::clamp(1.0f - std::abs(inputPeakDbfs + 18.0f) / 6.0f,
                    0.0f, 1.0f)
                * std::clamp((frequencyHz - 10000.0f) / 10000.0f,
                    0.0f, 1.0f)
            : 0.0f;
        const float limitMidPrCorrectionDb = limit && sineLikeInput
            ? 0.648f
                * std::clamp(1.0f - std::abs(peakReduction - 85.0f) / 15.0f,
                    0.0f, 1.0f)
                * std::clamp(1.0f - std::abs(inputPeakDbfs + 18.0f) / 6.0f,
                    0.0f, 1.0f)
                * std::clamp(1.0f - std::abs(frequencyHz - 82.41f) / 35.0f,
                    0.0f, 1.0f)
            : 0.0f;
        d.meterCorrectionDb = !kOptoClassifierCorrectionsEnabled ? 0.0f
            : shortEventScale * d.shortEventGrDb
            + broadbandCorrectionDb + detectorWeightingCorrectionDb
            + longEventReleaseCorrectionDb + d.programmeCorrectionDb
            + limitAttackCorrectionDb + onsetCorrectionDb
            + curveCorrectionDb + highCurveCorrectionDb
            + eventDropCorrectionDb
            + eventDropSlowCorrectionDb + lfSettledPowerCorrectionDb
            + hfMidPrCorrectionDb + limitMidPrCorrectionDb;
        feed.meterGain = decibelsToGain(-d.meterCorrectionDb);
    }

    // The output stage behind processOptoPreStage(): the static curve at twice
    // the mode rate, its high-pass, and the settled and meter corrections
    // delayed to meet the stage's output.
    float optoStageSample(int ch, const OptoStageFeed& feed) noexcept
    {
        auto& d = opto[static_cast<size_t>(ch)];
        const int stageDelay = d.stage.delaySamples();
        if (feed.muted)
        {
            optoPostHighPass[ch].process(d.stage.process(0.0f, optocurve::OutputCurve{}));
            d.settledGainDelay.process(1.0f, stageDelay);
            d.meterGainDelay.process(1.0f, stageDelay);
            return 0.0f;
        }
        const float shapedOutput = optoPostHighPass[ch].process(
            d.stage.process(feed.input, optocurve::OutputCurve{}));
        const float settledOutput = shapedOutput * d.settledGainDelay.process(feed.settledGain, stageDelay);
        return settledOutput * d.meterGainDelay.process(feed.meterGain, stageDelay);
    }


    // The VCA's static law for one detector power: RMS level in dB, the
    // measured detector correction, the knee, the gain. The logarithm and the
    // exponential are DuskFastMath's, so the four-lane block form below
    // (vcaLawGains) gives the same value for every power.
    static float vcaLawRawDb(float power) noexcept
    {
        // 10 log10 of the power, floored at -180 dB: 20 log10 of the RMS level.
        return kTenLog10Of2 * fastmath::log2(std::max(power, 1.0e-18f));
    }
    static float vcaLawExponent(float rawDetectorDb, float thresholdDb, float slope) noexcept
    {
        // The calibration campaign specifies sine levels in peak dBFS, while
        // the RMS detector is 3.0103 dB lower. Select the measured correction
        // in the campaign's domain, then apply it to the detector's dB value.
        const float detectorDb = rawDetectorDb
            + vcaLaw::detectorCorrectionDb(rawDetectorDb + 3.0103f);
        const float over = detectorDb - thresholdDb;
        const float reduction = over > 0.0f ? std::min(over * (1.0f - slope), 60.0f) : 0.0f;
        return (-reduction) * kLog2Of10Over20;   // the gain is 2 to this power
    }
    static float vcaLawGain(float power, float thresholdDb, float slope) noexcept
    {
        return fastmath::exp2(vcaLawExponent(vcaLawRawDb(power), thresholdDb, slope));
    }
    static void vcaLawGains(const float* power, float* gain, int n, float thresholdDb, float slope) noexcept
    {
        int k = 0;
        for (; k + 4 <= n; k += 4)
        {
            float floored[4], log2Power[4], exponent[4];
            for (int lane = 0; lane < 4; ++lane) floored[lane] = std::max(power[k + lane], 1.0e-18f);
            fastmath::log2x4(floored, log2Power);
            vcaLawExponents4(log2Power, thresholdDb, slope, exponent);
            fastmath::exp2x4(exponent, gain + k);
        }
        for (; k < n; ++k) gain[k] = vcaLawGain(power[k], thresholdDb, slope);
    }
    static constexpr float kTenLog10Of2 = 3.01029996f, kTwentyLog10Of2 = 6.02059991f, kLog2Of10Over20 = 0.166096405f;

    // vcaLawExponent(kTenLog10Of2 * log2Power[lane], ...) for four lanes, lane by
    // lane the same operations (the correction's segment rows are read per lane).
    static void vcaLawExponents4(const float* log2Power, float thresholdDb, float slope, float* exponent) noexcept
    {
#if defined(__aarch64__)
        const float32x4_t raw = vmulq_f32(vdupq_n_f32(kTenLog10Of2), vld1q_f32(log2Power));
        const float32x4_t level = vaddq_f32(raw, vdupq_n_f32(3.0103f));
        float levels[4];
        vst1q_f32(levels, level);
        // Rows for lanes inside the table; a lane outside (no correction below
        // the table, the extrapolated secant above it, non-finite) is redone below.
        float aLevel[4], aCorrection[4], bLevel[4], bCorrection[4];
        bool inside[4];
        for (int lane = 0; lane < 4; ++lane)
        {
            const float x = levels[lane];
            inside[lane] = x > vcaLaw::kDetectorCalibration.front().levelDb
                && x <= vcaLaw::kHotDetectorExtension.back().levelDb;   // false for NaN
            const int row = inside[lane] ? static_cast<int>(std::ceil(x)) - vcaLaw::kDetectorSegmentLowest : 0;
            const auto& segment = vcaLaw::kDetectorSegments[static_cast<size_t>(row)];
            aLevel[lane] = segment.aLevel; aCorrection[lane] = segment.aCorrection;
            bLevel[lane] = segment.bLevel; bCorrection[lane] = segment.bCorrection;
        }
        const float32x4_t a = vld1q_f32(aLevel), ac = vld1q_f32(aCorrection);
        const float32x4_t t = vdivq_f32(vsubq_f32(level, a), vsubq_f32(vld1q_f32(bLevel), a));
        float32x4_t correction = vaddq_f32(ac, vmulq_f32(vsubq_f32(vld1q_f32(bCorrection), ac), t));
        float corrections[4];
        vst1q_f32(corrections, correction);
        for (int lane = 0; lane < 4; ++lane)
            if (!inside[lane]) corrections[lane] = vcaLaw::detectorCorrectionDb(levels[lane]);
        correction = vld1q_f32(corrections);
        const float32x4_t over = vsubq_f32(vaddq_f32(raw, correction), vdupq_n_f32(thresholdDb));
        const float32x4_t reduction = vbslq_f32(vcgtq_f32(over, vdupq_n_f32(0.0f)),
            vminq_f32(vmulq_f32(over, vdupq_n_f32(1.0f - slope)), vdupq_n_f32(60.0f)), vdupq_n_f32(0.0f));
        vst1q_f32(exponent, vmulq_f32(vnegq_f32(reduction), vdupq_n_f32(kLog2Of10Over20)));
#else
        for (int lane = 0; lane < 4; ++lane)
            exponent[lane] = vcaLawExponent(kTenLog10Of2 * log2Power[lane], thresholdDb, slope);
#endif
    }

    // THRESHOLD reads in dB and the measured onset for a sine sits 0.26 dB
    // above the knob text (knee fit -26.742 dBFS for '-27.0'); the RMS of a
    // full-scale sine is 3.01 dB below its peak, and our own fixed-tau onset
    // read 0.03 dB low, hence +0.29 on top of the RMS-vs-peak offset.
    static float vcaThresholdDb(const MultiCompParameterState& p) noexcept
    {
        return p.vcaThreshold.load(std::memory_order_relaxed) - 3.0103f + 0.29f;
    }

    // COMPRESSION is a knob position; the applied ratio comes from the
    // measured law (INF at the stop). Hard knee to within the measured
    // 0.2 dB soft region.
    float vcaSlopeFor(const MultiCompParameterState& p) noexcept
    {
        const float position = p.vcaRatio.load(std::memory_order_relaxed);
        if (!(position == vcaSlopePosition))
        {
            vcaSlopePosition = position;
            vcaSlope = vcaLaw::compressSlope(position);
        }
        return vcaSlope;
    }

    // The VCA detector's host-rate step: one sample into the RMS integrator
    // and the power history.
    void pushVcaDetector(VCAState& d, float sidechain) noexcept
    {
        const float rmsCoeff = vcaRmsCoeff;
        // The state climbs at most vcaDetectorRise per sample from its
        // floor; energy arriving faster is discarded (MultiCompVcaLaw.hpp,
        // DETECTOR ONSET).
        const float previous = std::max(d.rms, vcaDetectorFloorPower);
        d.rms = std::min(previous * rmsCoeff + sidechain * sidechain * (1.0f - rmsCoeff),
                         previous * vcaDetectorRise);
        // A finite but absurd input (|x| > 1.8e19) overflows the power
        // state to infinity within one block; the aligned-history read
        // below would then interpolate inf - inf = NaN and the gain cell
        // would sit at unity with finite output, so the shared non-finite
        // latch never fires. Drop such a state before it enters the
        // history; the integrator recharges from the floor. Byte-identical
        // for every finite state.
        if (!std::isfinite(d.rms)) d.rms = 0.0f;
        d.rmsWrite = (d.rmsWrite + 1u) & 63u;
        d.rmsHistory[d.rmsWrite] = d.rms;
    }

    // One oversampled phase of the VCA: the detector advances on the native
    // phase; returns the cell gain for this phase (also kept in d.envelope).
    float advanceVcaEnvelope(VCAState& d, float sidechain, float thresholdDb, float slope) noexcept
    {
        // VCA compressor model (reference campaign 2026-09-01). The unit is a true-RMS
        // detector driving the gain directly: one first-order power integrator,
        // no separate attack/release envelope. Fitting a single time constant to
        // nine reference step responses (three depths x three ratios) gave
        // 31 ms on attack and 35 ms on release with 0.22 / 0.06 dB RMSE, and the
        // equal-RMS crest triplet read identical GR for sine, gated bursts and
        // noise -- an RMS detector with no crest sensitivity. The attack/release,
        // Over Easy and detector-mode parameters stay host-visible for state
        // compatibility but the reference has no such controls; they are inert.
        // The DSP supplies the selected, filtered, linked native sample on
        // every phase. Integrate power once: interpolating the detector
        // waveform first changes its high-frequency RMS. The audio reaches
        // this gain cell later, through the upsampling FIR. Applying today's
        // power to that delayed audio adds unintended lookahead: the measured
        // 50 Hz burst reads 7.57 dB at 1x but 7.78 dB at 4x (reference 7.60 dB).
        if (d.phase == 0) pushVcaDetector(d, sidechain);
        // The wide 127-tap DuskOversampler's upsampling group delays are 63
        // samples at 2x, and 2*63 + 7 at 4x (31.5 / 33.25 host samples; the
        // classic 47-tap stage gave 11.5 / 13.25). Read that same time in the
        // native power history (the 64-entry ring covers it);
        // interpolate power across phases before converting it to gain.
        // (Interpolating gains between whole-sample law points instead moved
        // an onset table cell 0.20 dB toward the bar, 2026-10-19.)
        // The ring stays in host samples when oversampling is automated.
        const float upDelay = osFactor == 4 ? 33.25f : osFactor == 2 ? 31.5f : 0.0f;
        // Never negative for a phase inside the current factor; the clamp only
        // guards the unsigned conversion against a stale phase.
        const float delay = std::max(upDelay - static_cast<float>(d.phase) / osFactor, 0.0f);
        const auto whole = static_cast<unsigned>(delay);
        const float fraction = delay - static_cast<float>(whole);
        const float recent = d.rmsHistory[(d.rmsWrite - whole) & 63u];
        const float older = d.rmsHistory[(d.rmsWrite - whole - 1u) & 63u];
        const float alignedRms = recent + (older - recent) * fraction;
        d.phase = (d.phase + 1) % osFactor;
        // The reference adds no even-order or fifth harmonic at all (H2/H4 at
        // the numerical floor across the 100-cell static grid) and its H3
        // (~-69 dBc) is what this detector's own 2 kHz ripple imposes on a
        // 1 kHz carrier, so the gain is applied clean.
        d.envelope = vcaLawGain(alignedRms, thresholdDb, slope);
        return d.envelope;
    }

    float processVCA(float input, int ch, float sidechain,
                     const MultiCompParameterState& p, bool /*external*/) noexcept
    {
        const float envelope = advanceVcaEnvelope(vca[ch], sidechain, vcaThresholdDb(p), vcaSlopeFor(p));
        // The reference's output gain remains linear at +20 dB: a -0.1 dBFS
        // unity-ratio sine peaks at 9.888659 (2026-09-07 capture). A +/-2
        // guard here clips ordinary makeup gain and loses 11.26 dB RMS on
        // that row. Preserve the floating-point headroom of the measured unit.
        return input * envelope * vcaOutputGainFor(p.vcaOutput.load(std::memory_order_relaxed));
    }

    float busFeedbackMagnitude(BusState& d, int ch) noexcept
    {
        // Coupling and adjustable HP are already applied when storing feedback.
        // Optional extension shelves retain their existing feedback placement.
        float detector = d.compressed;
        const size_t channel = static_cast<size_t>(std::clamp(ch, 0, 1));
        if (std::abs(busSidechainLowGain) > 0.001f)
            detector = busSidechainLowShelf[channel].process(detector);
        if (std::abs(busSidechainHighGain) > 0.001f)
            detector = busSidechainHighShelf[channel].process(detector);
        return busRectified(detector);
    }

    // The reference's rectifier gives a negative half-wave 0.19 % more than a positive one: the even harmonics, in level
    // and polarity, on the internal and on the external detector.
    static float busRectified(float x) noexcept { return x >= 0.0f ? x : x * -1.00195f; }

    float busDrive(const MultiCompParameterState& p) noexcept
    {
        const int position = std::clamp(p.busHeadroom.load(std::memory_order_relaxed), 0, 6);
        if (position != busDrivePosition)
        {
            busDrivePosition = position;
            busDriveValue = busLaw::headroomDrive(position);
            busCeilingScale = busCeilingReference / busDriveValue;
        }
        return busDriveValue;
    }

    // BUS output ceiling, after makeup and inside headroom compensation. All
    // values are measured from the native saturation matrix; fits and evidence
    // are in capture set bus-ceiling-analysis-20260910 (a1, a3, s3b).
    //  - The clip is HARD, not a soft curve: clipped H3..H19 match an ideal
    //    hard clip to +/-0.05 dB and +/-0.35 degrees. Its level is
    //    3.2867 +/- 0.0006 internal, the same at HR4, HR16 and HR28.
    //  - Below it the native adds a weak x - a*x^7 - b*x^6, x = u / 3.3:
    //    H3 grows 6.0 dB/dB, the pure x^7 signature. At x = 0.868 the native
    //    H2/H3/H5/H7 are -88.4/-76.7/-86.2/-103.1 dBc.
    //  - The native clips at 4x. This clips at the wet-path rate, and that
    //    rate, not the law, sets the residual of the saturation peak gate.
    static constexpr float busCeilingReference = 3.3f;   // normalises x
    static constexpr float busCeilingClip = 3.2867f / busCeilingReference;
    static constexpr float busCeilingSeventh = 1.03907e-3f;   // a
    static constexpr float busCeilingSixth = 1.63593e-4f;     // b
    // p(x) is monotonic for |x| <= 1.1 (slope >= 0.9855) and folds back near
    // |x| = 2.27. p(+/-1.1) = +1.0977 / -1.0983 lies beyond the clip, so this
    // guard keeps p on its monotonic branch without ever shaping the output.
    static constexpr float busCeilingGuard = 1.1f;

    static float busOutputCeiling(float normalised) noexcept
    {
        const float x = std::clamp(normalised, -busCeilingGuard, busCeilingGuard);
        const float x2 = x * x, x6 = x2 * x2 * x2;
        return std::clamp(x - x6 * (busCeilingSeventh * x + busCeilingSixth),
                          -busCeilingClip, busCeilingClip);
    }

    // The detector's gain cell attenuates by this multiple of the control the audio's does.
    static constexpr float busDetectorExponent = 1.0216f;

    void smoothBusAudioGain(BusState& d) noexcept
    {
        d.smoothControlDb += busAudioControlSmoothingStep
            * (static_cast<float>(d.capacitors.control) - d.smoothControlDb);
        d.smoothControlDb2 += busAudioControlSmoothingStep
            * (d.smoothControlDb - d.smoothControlDb2);
        d.envelope = decibelsToGain(-d.smoothControlDb2);
    }

    // True on the one phase of a host sample the detector runs on; call it once per sample. Native reference
    // phase/detune captures identify a host-rate detector. The upsampling FIR delays are 31.5 / 33.25 host samples at
    // 2x / 4x, and the feedback holds the preceding phase, so phases 0 / 2 read an integer-aligned input sample (BUS
    // frequency report, 2026-09-09).
    bool busDetectorDue(BusState& d) const noexcept
    {
        const int phase = d.detectorPhase;
        if (++d.detectorPhase >= osFactor) d.detectorPhase = 0;
        return phase == (osFactor == 4 ? 2 : 0);
    }

    // The ratio network's drive for one channel's rectified feedback or key.
    double busSidechainDrive(float level, const MultiCompParameterState& p) noexcept
    {
        const float threshold = p.busThreshold.load(std::memory_order_relaxed);
        if (threshold != busThresholdMemoDb)
        {
            busThresholdMemoDb = threshold;
            busThresholdMemoGain = busLaw::thresholdGain(threshold);
        }
        return busLaw::drive(level * busThresholdMemoGain, std::clamp(p.busRatio.load(std::memory_order_relaxed), 0, 2));
    }

    void advanceBusEnvelope(BusState& d, double driveDb, const MultiCompParameterState& p) noexcept
    {
        busSideChain.step(d.capacitors, driveDb,
                          std::clamp(p.busAttack.load(std::memory_order_relaxed), 0, 5),
                          std::clamp(p.busRelease.load(std::memory_order_relaxed), 0, busLaw::kAutoRelease));
        d.detectorEnvelope = decibelsToGain(-busDetectorExponent * static_cast<float>(d.capacitors.control));
        smoothBusAudioGain(d);
    }

    float renderBusOutput(float input, int ch,
                          const MultiCompParameterState& p, float mix) noexcept
    {
        auto& d = bus[ch];
        const float drive = busDrive(p);
        const float transformed = inputTransformerBus[ch].processSample(input * drive, ch);
        float out = transformed * d.envelope;
        // Independent asymmetric-bass captures identify coupling in feedback.
        // Taking the entire output-transformer signal would also add its HF
        // coloration and fails the 4x phase/detune guard. Keep only the measured
        // low-frequency coupling here; see the BUS programme report, 2026-09-09.
        // Advance it during external detection too, for a continuous handoff.
        // The adjustable HP precedes the detector gain cell. Filtering its
        // modulated output instead creates extra harmonics and over-compresses
        // a 40 Hz tone by 3.70 dB with the 80 Hz filter. Audio stays unfiltered.
        const float feedbackInput = (busSidechainHighPassFrequency >= 1.0f
            ? busSidechainHighPass[static_cast<size_t>(ch)].process(transformed) : transformed)
            * d.detectorEnvelope;
        d.compressed = busFeedbackCoupling[static_cast<size_t>(ch)].process(feedbackInput);
        out = outputTransformerBus[ch].processSample(out, ch);
        const float makeupDb = p.busMakeup.load(std::memory_order_relaxed);
        if (makeupDb != busMakeupMemoDb)
        {
            busMakeupMemoDb = makeupDb;
            busMakeupMemoGain = decibelsToGain(makeupDb);
        }
        out = busConvolution.processSample(out, ch) * busHardwareGain * busMakeupMemoGain;
        out = busOutputCeiling(out * (1.0f / busCeilingReference)) * busCeilingScale;
        // Native ceiling is inside headroom compensation, after makeup.
        // HR4 permits ~13.1 linear output; HR28 clips near 0.83.
        // A fixed +/-2 output clamp cannot reproduce either endpoint.
        return out * mix + input * (1.0f - mix);
    }

    float processBus(float input, int ch, float sidechain,
                     const MultiCompParameterState& p, float mix,
                     bool external) noexcept
    {
        auto& d = bus[ch];
        const float level = external ? busRectified(d.externalCompressed) : busFeedbackMagnitude(d, ch);
        if (busDetectorDue(d)) advanceBusEnvelope(d, busSidechainDrive(level, p), p);
        d.externalCompressed = sidechain * busDrive(p) * d.detectorEnvelope;
        return renderBusOutput(input, ch, p, mix);
    }

public:
    // The detector curve is shared across a block. Each channel retains its
    // own delay, envelope and adaptive release history across link changes.
    struct DigitalControls
    {
        float threshold, halfKnee, slope, belowKnee;
        double attackSamples;
        float release;
        int delay;
        bool adaptive;

        float target(float magnitude) const noexcept
        {
            // Use the same conservative guard as Multiband. Preserve the
            // original order of operations through the soft knee.
            const float detector = std::max(magnitude, 0.00001f);
            if (!(detector > belowKnee) || slope == 0.0f) return 1.0f;
            const float db = gainToDecibels(detector);
            if (db <= threshold - halfKnee) return 1.0f;
            const float distance = db - threshold + halfKnee;
            const float reduction = db < threshold + halfKnee
                ? slope * distance * distance / (4.0f * halfKnee) : (db - threshold) * slope;
            return reduction > 0.0f ? decibelsToGain(-reduction) : 1.0f;
        }
    };

    DigitalControls digitalControls(const MultiCompParameterState& p) const noexcept
    {
        const float threshold = p.digitalThreshold.load(std::memory_order_relaxed);
        const float ratio = std::max(1.0f, p.digitalRatio.load(std::memory_order_relaxed));
        const float halfKnee = std::max(0.0f, p.digitalKnee.load(std::memory_order_relaxed)) * 0.5f;
        const float attack = std::max(0.00001f, p.digitalAttack.load(std::memory_order_relaxed) * 0.001f);
        const float release = std::max(0.001f, p.digitalRelease.load(std::memory_order_relaxed) * 0.001f);
        const float lookahead = std::clamp(p.digitalLookahead.load(std::memory_order_relaxed), 0.0f, 10.0f);
        // Round in whole host samples, as the latency report does.
        const int delay = std::min(lookaheadHostSamples(lookahead, fs) * osFactor,
                                   static_cast<int>(digitalDelay[0].size()) - 1);
        return {threshold, halfKnee, 1.0f - 1.0f / ratio, decibelsToGain(threshold - halfKnee - 0.01f),
                attack * fs * osFactor, release, delay, p.digitalAdaptive.load(std::memory_order_relaxed)};
    }

    bool digitalDetectorsMatch() const noexcept
    {
        const auto& a = digital[0];
        const auto& b = digital[1];
        return a.envelope == b.envelope && a.peak == b.peak && a.rms == b.rms;
    }

    void mirrorDigitalDetector() noexcept { digital[1] = digital[0]; }

    void releaseDigitalBlock(float* gains, int count, const DigitalControls& controls) noexcept
    {
        auto& d = digital[0];
        const double release = d.release.get(controls.release * fs * osFactor);
        double envelope = d.envelope;
        for (int i = 0; i < count; ++i)
        {
            envelope = release * envelope + (1.0 - release);
            gains[i] = static_cast<float>(envelope);
        }
        d.envelope = envelope;
    }

    void smoothDigitalBlock(float* gains, int count, const DigitalControls& controls) noexcept
    {
        auto& d = digital[0];
        const double attack = d.attack.get(controls.attackSamples);
        const double release = d.release.get(controls.release * fs * osFactor);
        double envelope = d.envelope;
        for (int i = 0; i < count; ++i)
        {
            const double target = gains[i];
            const double c = target < envelope ? attack : release;
            envelope = std::clamp(c * envelope + (1.0 - c) * target, 0.0001, 1.0);
            gains[i] = static_cast<float>(envelope);
        }
        d.envelope = envelope;
    }

    float advanceDigitalEnvelope(int ch, float detect, const DigitalControls& controls) noexcept
    {
        auto& d = digital[ch];
        const float target = controls.target(detect);
        float release = controls.release;
        if (controls.adaptive)
        {
            // The routed detector already carries the stereo-link blend or
            // the channel's independent/M-S key. Derive programme timing from
            // that same signal, so a common key gets a common release even
            // after the main channels have had different crest histories.
            const float absolute = detect;
            d.peak = absolute > d.peak ? absolute : digitalPeakCoeff * d.peak + (1.0f - digitalPeakCoeff) * absolute;
            d.rms = digitalRmsCoeff * d.rms + (1.0f - digitalRmsCoeff) * absolute * absolute;
            const float rms = std::sqrt(std::max(d.rms, 0.0f));
            d.crest = std::clamp(rms > 0.0001f ? d.peak / rms : 1.0f, 1.0f, 20.0f);
            const float multiplier = d.crest < 6.0f ? 1.0f + (6.0f - d.crest) / 5.0f
                                                     : 1.0f - std::min(1.0f, (d.crest - 6.0f) / 6.0f) * 0.67f;
            release *= multiplier;
        }
        const double c = target < d.envelope ? d.attack.get(controls.attackSamples)
                                             : d.release.get(release * fs * osFactor);
        d.envelope = std::clamp(c * d.envelope + (1.0 - c) * target, 0.0001, 1.0);
        return static_cast<float>(d.envelope);
    }

    void delayDigitalBlock(int ch, int delay, const float* input, float* output, int count) noexcept
    {
        auto& line = digitalDelay[static_cast<size_t>(ch)];
        delayLineBlock(line.data(), static_cast<int>(line.size()), digitalWrite[ch], delay, input, output, count);
    }

    static float renderDigital(float delayed, float gain, float mix, float outputGain) noexcept
    {
        const float wet = delayed * gain * outputGain;
        // The dry half of the local mix takes the same delayed sample as the wet
        // half; blending against the undelayed input combs by the lookahead time.
        return wet * mix + delayed * (1.0f - mix);
    }
};

} // namespace duskaudio
