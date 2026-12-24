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
#include "MultiCompOptoElement.hpp"
#include "MultiCompOptoLoop.hpp"
#include "MultiCompOptoBandwidth.hpp"
#include "MultiCompOptoOutputCurve.hpp"
#include "MultiCompOptoOutputStage.hpp"
#include "MultiCompOptoStageOversampler.hpp"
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

class MultiCompModes
{
public:
    static constexpr int kChannels = 2;

    void prepare(double sampleRate, int maxBlock, int oversamplingFactor)
    {
        // optoStageBlock(): stage input and the stage's own scratch, for 4x phases.
        const int phases = 4 * std::max(1, maxBlock);
        optoStageScratch.assign(static_cast<size_t>(phases + OptoStageOversampler::blockScratch(phases)), 0.0f);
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
        optoLoop.reset();
        optoElement.reset();
        for (auto& key : optoKeys) key.reset();
        optoLoad.reset();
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
        fs = newFs;
        osFactor = newFactor;
        const float sr = static_cast<float>(fs * osFactor);
        // A new rate starts at the first phase of a host sample. Keep the
        // control envelope, but realign its sampling clock.
        for (auto& d : bus) d.detectorPhase = 0;
        transientShaper.setRate(sr);
        fetTransientShaper.setRate(fs);
        updateRateCoefficients(sr);
        fetBlackStage.setRate(fs, sr);
        fetBlueStage.setRate(fs, sr);
        fetMeasuredAll.setRate(sr, osFactor);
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
                optoLoop.reset();
                optoElement.reset();
                for (auto& key : optoKeys) key.reset();
                optoLoad.reset();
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
        optoLoop.reset();
        optoElement.reset();
        for (auto& key : optoKeys) key.reset();
        optoLoad.reset();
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
                  bool external = false) noexcept
    {
        ch = std::clamp(ch, 0, 1);
        switch (mode)
        {
            case MultiCompMode::Opto: return processOpto(input, ch, sc, p);
            case MultiCompMode::Bus: return processBus(input, ch, sc, p, localMix, external);
            // These run a block at a time: the FET modes in reduceFetBlock() and stepFetMeasuredAll(), VCA and Studio VCA at
            // the host rate in MultiCompDSP::processVcaRange and processStudioVcaRange.
            case MultiCompMode::VCA:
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
        return a.power == b.power && a.envelope == b.envelope;
    }

    void mirrorVcaDetector() noexcept { vca[1] = vca[0]; }

    // The VCA on one channel for a block: the cell's gain per host sample. The unit is a true-RMS detector driving the
    // gain directly: one power integrator, no envelope behind it, and the gain runs at the host rate, on the power the
    // sample itself has reached, as in the reference (2026-12-23: its gain steps once a host sample, with no trace of a
    // filter around the corner where it sets in). Attack, release, Over Easy and detector mode stay host-visible for
    // state compatibility; the reference has no such controls. It adds no harmonics of its own (H2 and H4 at the
    // numerical floor), and its H3 is what the detector's ripple imposes on the carrier, so the gain is applied clean.
    // The knobs are block-constant here (the DSP syncs them once per block).
    void vcaGains(int ch, const float* sidechain, int numSamples, const MultiCompParameterState& p, float* gains) noexcept
    {
        if (numSamples <= 0) return;
        auto& d = vca[static_cast<size_t>(std::clamp(ch, 0, 1))];
        const double step = vcaDetectorStep, floorPower = vcaDetectorFloorPower;
        double power = std::max(d.power, floorPower);
        for (int i = 0; i < numSamples; ++i)
        {
            // MultiCompVcaLaw.hpp, DETECTOR.
            const double sample = sidechain[i], ratio = sample * sample / power;
            const double nepers = step * ((ratio < vcaLaw::kDetectorMostOver ? ratio : vcaLaw::kDetectorMostOver) - 1.0);
            // exp(nepers) within 1e-7: the step cannot pass 0.45, from 41 kHz up.
            power *= 1.0 + nepers * (1.0 + nepers * (1.0 / 2.0) * (1.0 + nepers * (1.0 / 3.0) * (1.0 + nepers * (1.0 / 4.0)
                         * (1.0 + nepers * (1.0 / 5.0) * (1.0 + nepers * (1.0 / 6.0))))));
            power = std::max(power, floorPower);
            gains[i] = static_cast<float>(power);
        }
        // Seconds of an absurd input (over 1e15) would leave an average that takes seconds more to fall.
        d.power = power < 1.0e30 ? power : floorPower;
        vcaLawGains(gains, gains, numSamples, vcaThresholdDb(p), vcaSlopeFor(p));
        d.envelope = gains[numSamples - 1];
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
            case MultiCompMode::Opto: return gainToDecibels(optoLoop.gain(ch) * optoElement.share(ch));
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

    // The Oversampling setting's factor (1, 2 or 4). At a fast host it exceeds Opto's mode factor
    // (fixedRateModeFactor()); the output stage oversamples when the setting asks for it. Until it is set the stage
    // follows the mode factor.
    void setOptoSettingFactor(int settingFactor) noexcept
    {
        if (settingFactor == optoSettingFactor) return;
        optoSettingFactor = settingFactor;
        configureOptoStage();
    }

    bool optoChannelsInStep() const noexcept { return optoLoop.phasesAgree(); }

    // A 44.1 / 48 kHz host with oversampling off: the loop needs twice that rate, so its key comes from OptoKeyDoubler.
    bool optoKeyDoubled() const noexcept { return optoKeyDoubled(osFactor); }
    bool optoKeyDoubled(int factor) const noexcept { return factor == 1 && hostRateMultiple(fs) == 1; }
    // The knob's load on the audio, ahead of the mode's oversampling.
    OptoKnobLoad& optoKnobLoad() noexcept { return optoLoad; }
    // One per channel, fed at every setting (process() or idle()) so that a switch of the setting finds its history.
    OptoKeyDoubler& optoKeyDoubler(int ch) noexcept { return optoKeys[static_cast<size_t>(ch)]; }

    // What optoApplyGain() hands the output stage for one phase.
    struct OptoStageFeed
    {
        float input = 0.0f;         // the stage's input
        bool muted = false;         // Gain at zero: the stage runs on silence, the output is 0
    };

    // One stereo sample of OPTO up to the output stage, which then runs over the block (optoStageBlock()): the two cells
    // step together, from their linked light where a link amount is set (OptoLoop::processPair).
    void optoPreStagePair(const std::array<float, 2>& input, const std::array<float, 2>& key,
                          const MultiCompParameterState& p, OptoStageFeed& left, OptoStageFeed& right) noexcept
    {
        if (!optoLoop.linked() && !optoChannelsInStep())
        {
            optoPreStage(input[0], 0, key[0], p, left);
            optoPreStage(input[1], 1, key[1], p, right);
            return;
        }
        const float peakReduction = p.optoPeakReduction.load(std::memory_order_relaxed);
        const bool limit = p.optoLimit.load(std::memory_order_relaxed);
        const auto gain = optoLoop.processPair(key, limit, peakReduction);
        if (optoKeyDoubled()) (void)optoLoop.processPair(key, limit, peakReduction);   // as in optoPreStage()
        optoApplyGainPair(input, gain, peakReduction, p.optoGain.load(std::memory_order_relaxed), left, right);
    }

    // A sample of one channel through everything between the cell and the output stage, at the cell's gain for it.
    OPTO_FORCE_INLINE void optoApplyGain(float input, int ch, float gain, float peakReduction, float gainKnob,
                                         OptoStageFeed& feed) noexcept
    {
        const auto c = static_cast<size_t>(ch);
        // The cell works on the input behind the first sub-audio high-pass. The reference leveler's HF rise acts on the
        // audio before harmonic generation: 1 -> 4 kHz fundamentals at -6 dBFS / PR 0 move H2..H5 by
        // +.03/-.12/-.10/-.03 dB where a shelf behind it predicts +.12/+.30/+.51/+.72. The key stays unshelved.
        const float cellInput = optoPreHighPass[c].process(input);
        const float audio = optoShelf[c].process(cellInput);
        const float compressed = (audio - optoElement.term(ch, cellInput, gain, peakReduction)) * gain;
        if (!(gainKnob == optoMakeupKnob))   // a pure function of the knob: evaluated when it moves (NaN: always)
        {
            optoMakeupKnob = gainKnob;
            optoMakeup = optoKnobToLinearGain(gainKnob);
        }
        // `+ 0.0f`: a -0 compressed sample leaves as +0.
        feed = optoMakeup == 0.0f ? OptoStageFeed{0.0f, true} : OptoStageFeed{(compressed + 0.0f) * optoMakeup, false};
    }
    OPTO_FORCE_INLINE void optoApplyGainPair(const std::array<float, 2>& input, const std::array<float, 2>& gain,
                                             float peakReduction, float gainKnob,
                                             OptoStageFeed& left, OptoStageFeed& right) noexcept
    {
        optoApplyGain(input[0], 0, gain[0], peakReduction, gainKnob, left);
        optoApplyGain(input[1], 1, gain[1], peakReduction, gainKnob, right);
    }

    // OPTO where the host runs at 44.1 / 48 kHz with oversampling off: the audio at the host rate, `keys` at twice that
    // (OptoKeyDoubler), the key's second phase of each pair standing on the audio's sample. The loop's own step is half a
    // sample, as everywhere else: a sample takes the gain from between the two.
    void optoPreStageDoubled(const float* const* audio, const float* const* keys, const MultiCompParameterState& p,
                             const float* gainKnob, int channels, int samples, OptoStageFeed* const* feeds) noexcept
    {
        const float peakReduction = p.optoPeakReduction.load(std::memory_order_relaxed);
        const bool limit = p.optoLimit.load(std::memory_order_relaxed);
        for (int i = 0; i < samples; ++i)
        {
            if (channels == 2)
            {
                optoLoop.stepPair({{keys[0][2 * i], keys[1][2 * i]}}, limit, peakReduction);
                optoApplyGainPair({{audio[0][i], audio[1][i]}}, {{optoLoop.gain(0), optoLoop.gain(1)}}, peakReduction,
                                  gainKnob[i], feeds[0][i], feeds[1][i]);
                optoLoop.stepPair({{keys[0][2 * i + 1], keys[1][2 * i + 1]}}, limit, peakReduction);
            }
            else
            {
                optoLoop.step(0, keys[0][2 * i], limit, peakReduction);
                optoApplyGain(audio[0][i], 0, optoLoop.gain(0), peakReduction, gainKnob[i], feeds[0][i]);
                optoLoop.step(0, keys[0][2 * i + 1], limit, peakReduction);
            }
        }
    }

    // optoPreStagePair() over a block, where the cell steps once per two phases; false where it does not.
    bool tryOptoPreStagePairBlock(const float* audioLeft, const float* audioRight,
                                  const float* keyLeft, const float* keyRight,
                                  const MultiCompParameterState& p, const float* gainKnob,
                                  int samples, OptoStageFeed* left, OptoStageFeed* right) noexcept
    {
        if (osFactor < 2 || !optoLoop.canStepTwoPhases())
            return false;
        const int factor = osFactor;
        const float peakReduction = p.optoPeakReduction.load(std::memory_order_relaxed);
        const bool limit = p.optoLimit.load(std::memory_order_relaxed);
        // With a complete pair of phases per tick, the loop reads only
        // the second key. Its feedback uses its own gain, so the filters
        // and the element can run afterwards at the full audio rate.
        // Store the shared gain in the second feed until both inputs use it.
        for (int k = 1; k < samples * factor; k += 2)
        {
            left[k].input = optoLoop.gain(0);
            right[k].input = optoLoop.gain(1);
            optoLoop.stepPair({{keyLeft[k], keyRight[k]}}, limit, peakReduction);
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
    bool tryOptoPreStageMonoBlock(const float* audio, const float* key, const MultiCompParameterState& p,
                                 const float* gainKnob, int samples, OptoStageFeed* feeds) noexcept
    {
        if (osFactor < 2 || !optoLoop.canStepTwoPhases())
            return false;
        const int factor = osFactor;
        const float peakReduction = p.optoPeakReduction.load(std::memory_order_relaxed);
        const bool limit = p.optoLimit.load(std::memory_order_relaxed);
        for (int k = 1; k < samples * factor; k += 2)
        {
            feeds[k].input = optoLoop.gain(0);
            optoLoop.step(0, key[k], limit, peakReduction);
        }
        for (int i = 0; i < samples; ++i)
            for (int phase = 0; phase < factor; phase += 2)
            {
                const int k = i * factor + phase;
                const float gain = feeds[k + 1].input;
                for (int j = k; j < k + 2; ++j) optoApplyGain(audio[j], 0, gain, peakReduction, gainKnob[i], feeds[j]);
            }
        return true;
    }

    // One phase of one channel on its own up to the output stage.
    void optoPreStage(float input, int ch, float key, const MultiCompParameterState& p, OptoStageFeed& feed) noexcept
    {
        const float peakReduction = p.optoPeakReduction.load(std::memory_order_relaxed);
        optoApplyGain(input, ch, optoLoop.gain(ch), peakReduction, p.optoGain.load(std::memory_order_relaxed), feed);
        const bool limit = p.optoLimit.load(std::memory_order_relaxed);
        optoLoop.process(ch, key, limit, peakReduction);
        // A sample at a time there is no doubled key: the loop's two steps share this one. The block path has
        // optoPreStageDoubled().
        if (optoKeyDoubled()) optoLoop.process(ch, key, limit, peakReduction);
    }
    // optoStageSample() for `count` consecutive phases of one channel (count
    // at most 4 x the prepared block): each stage element over the block, in
    // optoStageSample()'s order per phase.
    void optoStageBlock(int ch, const OptoStageFeed* feeds, int count, float* outputs) noexcept
    {
        if (count <= 0) return;
        const size_t c = static_cast<size_t>(std::clamp(ch, 0, 1));
        const bool muted = optoStageCurveBlock(c, feeds, count, outputs);
        for (int k = 0; k < count; ++k) outputs[k] = optoPostHighPass[c].process(outputs[k]);
        if (muted) optoStageMute(feeds, count, outputs);
    }
    // optoStageBlock() for both channels: each channel's arithmetic unchanged, with the two post high-passes
    // (recursions bound by their own latency) interleaved in one loop.
    void optoStageBlockPair(const OptoStageFeed* feeds0, const OptoStageFeed* feeds1, int count, float* outputs0,
                            float* outputs1) noexcept
    {
        if (count <= 0) return;
        const bool muted0 = optoStageCurveBlock(0, feeds0, count, outputs0);
        const bool muted1 = optoStageCurveBlock(1, feeds1, count, outputs1);
        OptoSubsonicHighPass::processPairBlock(optoPostHighPass[0], optoPostHighPass[1], outputs0, outputs1, count);
        if (muted0) optoStageMute(feeds0, count, outputs0);
        if (muted1) optoStageMute(feeds1, count, outputs1);
    }
    // optoStageBlock()'s steps ahead of and behind the post high-pass. The first returns whether any phase is muted.
    bool optoStageCurveBlock(size_t c, const OptoStageFeed* feeds, int count, float* outputs) noexcept
    {
        float* stage = optoStageScratch.data();
        bool muted = false;
        for (int k = 0; k < count; ++k)
        {
            stage[k] = feeds[k].muted ? 0.0f : feeds[k].input;
            muted |= feeds[k].muted;
        }
        opto[c].stage.processBlock(stage, outputs, count, optocurve::OutputCurve{}, stage + count);
        return muted;
    }
    static void optoStageMute(const OptoStageFeed* feeds, int count, float* outputs) noexcept
    {
        for (int k = 0; k < count; ++k)
            if (feeds[k].muted) outputs[k] = 0.0f;
    }

    void setOptoLinkWeight(float weight) noexcept { optoLoop.setLinkWeight(weight); }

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
        // Where the key is doubled the audio meets the gain late by the doubler's delay, out of the stage's own latency.
        const int latency = optoStageLatencyHost(fs) - (optoKeyDoubled() ? OptoKeyDoubler::kDelay : 0);
        for (auto& d : opto) d.stage.configure(osFactor, latency, oversampled);
    }

    // The output stage's own state. The detector, estimator and cell state
    // live in OptoLoop (MultiCompOptoLoop.hpp).
    struct OptoState
    {
        OptoStageOversampler stage;
    };
    struct VCAState { float envelope = 1; double power = 0.0; };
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
    OptoLoop optoLoop;
    OptoInputElement optoElement;
    std::array<OptoKeyDoubler, 2> optoKeys;
    OptoKnobLoad optoLoad;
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

    float optoMakeupKnob = std::numeric_limits<float>::quiet_NaN(), optoMakeup = 1.0f;   // optoPreStage()
    std::vector<float> optoStageScratch;   // optoStageBlock()
    double vcaDetectorStep = 0.0, vcaDetectorFloorPower = 0.0;   // MultiCompVcaLaw.hpp, DETECTOR; refreshed with the rate
    // The COMPRESSION law and the output gain only move with their knobs; the
    // per-sample path reads them through these one-entry caches.
    float vcaSlopePosition = std::numeric_limits<float>::quiet_NaN(), vcaSlope = 0.0f;
    float vcaOutputDb = std::numeric_limits<float>::quiet_NaN(), vcaOutputGain = 1.0f;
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
        optoLoop.prepare({{optoLoopRate(1), optoLoopRate(2), optoLoopRate(4)}});   // every setRate() this host can ask for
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
        for (auto& shelf : optoShelf) shelf.prepare(sr);
        for (auto& filter : optoPreHighPass)
            filter.prepare(sr, kOptoPreHighPassHz, kOptoPreHighPassQ);
        for (auto& filter : optoPostHighPass)
            filter.prepare(sr, kOptoPostHighPassHz, kOptoPostHighPassQ);
        // The VCA detector runs once per host sample.
        vcaDetectorFloorPower = std::pow(10.0, vcaLaw::kDetectorFloorDb * 0.1);
        vcaDetectorStep = 1.0 / (vcaLaw::kDetectorSeconds * fs);
        // The loop steps at the mode rate, on every second phase of a 176.4 / 192 kHz one, or twice a host sample
        // (optoKeyDoubled()). Audio and the element keep the mode rate.
        optoLoop.setRate(optoLoopRate(osFactor), OptoBandwidth::halfDetectorRate(sr));
        optoElement.setRate(sr);
        optoLoad.prepare(fs);
    }

    // The rate OPTO's loop steps at for a mode factor: 88.2 / 96 kHz at every rate the mode itself runs at.
    double optoLoopRate(int factor) const noexcept
    {
        const double sr = static_cast<float>(fs * factor);
        return optoKeyDoubled(factor) ? 2.0 * sr : OptoBandwidth::halfDetectorRate(sr) ? 0.5 * sr : sr;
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

    float processOpto(float input, int ch, float key, const MultiCompParameterState& p) noexcept
    {
        OptoStageFeed feed;
        optoPreStage(input, ch, key, p, feed);
        return optoStageSample(ch, feed);
    }


    // The output stage behind optoPreStage(): the static curve at twice the mode rate and its high-pass. With
    // Gain at zero it runs on silence, so its delay lines and the high-pass are clean when the knob comes back up.
    float optoStageSample(int ch, const OptoStageFeed& feed) noexcept
    {
        const float shaped = optoPostHighPass[ch].process(
            opto[static_cast<size_t>(ch)].stage.process(feed.muted ? 0.0f : feed.input, optocurve::OutputCurve{}));
        return feed.muted ? 0.0f : shaped;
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

    // The law is in a sine's peak level, the detector in its mean square, 3.01 dB below.
    static float vcaThresholdDb(const MultiCompParameterState& p) noexcept
    {
        return vcaLaw::appliedThresholdDb(p.vcaThreshold.load(std::memory_order_relaxed)) - 3.0103f;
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

    // A control in dB of reduction as a gain. Not std::pow: the detector feeds back on this gain, and the last digit
    // that math libraries round differently reaches the output.
    static float busGain(float reductionDb) noexcept { return fastmath::exp2(reductionDb * -kLog2Of10Over20); }

    // The detector's gain cell attenuates by this multiple of the control the audio's does.
    static constexpr float busDetectorExponent = 1.0216f;

    void smoothBusAudioGain(BusState& d) noexcept
    {
        d.smoothControlDb += busAudioControlSmoothingStep
            * (static_cast<float>(d.capacitors.control) - d.smoothControlDb);
        d.smoothControlDb2 += busAudioControlSmoothingStep
            * (d.smoothControlDb - d.smoothControlDb2);
        d.envelope = busGain(d.smoothControlDb2);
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
        d.detectorEnvelope = busGain(busDetectorExponent * static_cast<float>(d.capacitors.control));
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
