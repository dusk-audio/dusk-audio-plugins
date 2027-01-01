// Copyright (C) 2026 Dusk Audio , GNU GPL v3.0 or later (see repository LICENSE).
// MultiCompDSP , framework-free C++17 DSP core (zero JUCE/DAF includes).
#pragma once

#include "MultiCompModes.hpp"
#include "MultiCompBusMeter.hpp"
#include "MultiCompParams.hpp"
#include "MultiCompVcaLaw.hpp"
#include "MultiCompAutoGain.hpp"
#include "MultiCompHelpers.hpp"
#include "MultiCompLatencyPad.hpp"
#include "../../shared-daf/dsp/DuskCrossover.hpp"
#include "../../shared-daf/dsp/DuskDenormals.hpp"
#include "../../shared-daf/dsp/DuskFilters.hpp"
#include "../../shared-daf/dsp/DuskOversampler.hpp"
#include "../../shared-daf/dsp/DuskSmoothed.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <vector>

namespace duskaudio
{

struct MultiCompDSPTestAccess;

class MultiCompDSP
{
public:
    static constexpr float kMinPublishedGainReductionDb = -60.0f;
    static constexpr float kMaxPublishedGainReductionDb = 0.0f;

    enum class Parameter
    {
        Mode, Bypass, StereoLink, Mix, SidechainHP, TruePeakEnable, TruePeakQuality, ExternalSidechain, AutoMakeup, Distortion, DistortionAmount,
        Oversampling, GlobalLookahead, OptoPeakReduction, OptoGain, OptoLimit,
        FetInput, FetOutput, FetAttack, FetRelease, FetRatio, FetCurve, FetTransient, FetThreshold,
        VcaThreshold, VcaRatio, VcaAttack, VcaRelease, VcaOutput, VcaOverEasy, VcaClassicDetector,
        BusThreshold, BusRatio, BusAttack, BusRelease, BusMakeup, BusMix,
        StudioVcaThreshold, StudioVcaRatio, StudioVcaAttack, StudioVcaRelease, StudioVcaOutput,
        DigitalThreshold, DigitalRatio, DigitalKnee, DigitalAttack, DigitalRelease, DigitalLookahead, DigitalMix, DigitalOutput, DigitalAdaptive,
        Crossover1, Crossover2, Crossover3, EnvelopeCurve, GlobalSidechainListen,
        MbMix, MbOutput, NoiseEnable, SaturationMode, ScLowFreq, ScLowGain,
        ScHighFreq, ScHighGain, StereoLinkMode,
        BusHeadroom, BusFadeRate, BusFade,
        StudioVcaInput, StudioVcaAutoRelease,
        FetBlueRatio, FetBlueScFilter, FetBlueHeadroom,
        None // Host-persisted display controls have no audio parameter binding.
    };
    enum class MultibandParameter { Threshold, Ratio, Attack, Release, Makeup, Bypass, Solo, Enabled };

    void prepare(double sampleRate, int maxBlockSize);
    void reset();

    void processBlock(const float* const* in, float* const* out, int numChannels, int numSamples);
    void processBlockExternal(const float* const* in, const float* const* sidechain,
                              float* const* out, int numChannels, int numSamples);

    void setParameter(Parameter parameter, float value) noexcept;
    void setMultibandParameter(int band, MultibandParameter parameter, float value) noexcept;
    void setMode(int value) noexcept { setParameter(Parameter::Mode, static_cast<float>(value)); }
    void setBypass(bool value) noexcept { params.bypass.store(value, std::memory_order_relaxed); }
    void setMix(float value) noexcept { setParameter(Parameter::Mix, value); }
    void setStereoLink(float value) noexcept { setParameter(Parameter::StereoLink, value); }
    void setExternalSidechain(bool value) noexcept { params.externalSidechain.store(value, std::memory_order_relaxed); }
    void setOversampling(int value) noexcept { params.oversampling.store(value, std::memory_order_relaxed); }

    MultiCompParameterState& parameterState() noexcept { return params; }
    const MultiCompParameterState& parameterState() const noexcept { return params; }
    float getBusMeterReading() const noexcept { return busMeterReading.load(std::memory_order_relaxed); }
    float getBusFadePosition() const noexcept { return busFadeMeter.load(std::memory_order_relaxed); }

    float getBandGainReduction(int band) const noexcept
    {
        return band >= 0 && band < kMultiCompBands
            ? std::clamp(bandGR[static_cast<size_t>(band)].load(std::memory_order_relaxed),
                         kMinPublishedGainReductionDb, kMaxPublishedGainReductionDb)
            : 0.0f;
    }
    float getGainReduction() const noexcept
    {
        return std::clamp(masterGR.load(std::memory_order_relaxed),
                          kMinPublishedGainReductionDb, kMaxPublishedGainReductionDb);
    }
    float getInputLevel() const noexcept { return inputLevel.load(std::memory_order_relaxed); }
    float getOutputLevel() const noexcept { return outputLevel.load(std::memory_order_relaxed); }

    // The JUCE product reports the maximum oversampling latency so PDC remains
    // constant while the quality selector changes. Multiband is native-rate.
    int getLatencySamples() const noexcept;

    // The latency still differs between modes (Opto's output stage adds a
    // little, Multiband adds none), and a report that moves with the mode makes
    // VST3 and CLAP hosts restart the plugin while AU hosts never hear of it.
    // A plugin holds its report at getHostLatencySamples() with host latency
    // padding on: the dry, bypass and listen paths are delayed straight to the
    // host latency, which every mode shares, so a mode switch never moves them
    // (Multiband's split-band dry is padded like its wet path), and each
    // part's wet path is delayed by getLatencyPaddingSamples(), the
    // deepest mode's latency minus that of the mode the part ran in, ahead of
    // Mix; a ducked switch keeps the old padding until its mute has covered the
    // change. Only the lookaheads move the report. Off by default: the core
    // tests read each mode's own latency. Both reports are the latency the
    // output carries: that of the configuration the last block ran (a ducked
    // switch's old one until its silence, a lookahead from the first block
    // that applies it), whatever the parameters have asked for since; before
    // the first block after prepare() or reset(), the parameters'.
    void setHostLatencyPadding(bool enabled) noexcept { hostLatencyPadding = enabled; }
    int getHostLatencySamples() const noexcept;
    // Latency a fresh activation would use at the prepared rate, even if
    // the last audio block still carries a different configuration.
    int getRequestedHostLatencySamples() const noexcept { return getRequestedHostLatencySamples(sampleRate); }
    // Hosts may query the configured rate before prepare() has run.
    int getRequestedHostLatencySamples(double hostRate) const noexcept;
    int getLatencyPaddingSamples() const noexcept;
    int getMaximumLatencyPaddingSamples() const noexcept;

private:
    friend struct MultiCompDSPTestAccess;

    static constexpr int kMaxChannels = 2;
    static constexpr int kBypassRampMs = 30;
    static constexpr int kSidechainListenRampMs = 30;
    static constexpr int kAutoGainTransitionMs = 50;
    static constexpr int kAutoGainMeasurementWindow = 64;
    static constexpr int kCrossoverRampMs = 20;
    static constexpr int kKnobRampMs = 20;   // as the Mix ramps
    static constexpr int kCrossoverCoefficientInterval = 8;
    // The switch duck (switchDuck*): the fades, and the mute that covers the anti-alias path realigning on its
    // new factor (the longest disturbance measured over every factor-changing switch, 88.2-192 kHz, plus margin;
    // the switches into and out of Studio VCA and Opto at 44.1 / 48 kHz stay inside it too).
    static constexpr double kSwitchDuckFadeMs = 1.0;
    static constexpr int kSwitchDuckMuteSamples = 128;
    // A configuration that starts from rest (startsFromRest) starts without gain reduction too, and let loud audio out
    // up to 24 dB above its settled level until its attack had caught up. Its wet path stays muted until the reduction
    // of every channel, in Multiband of every band, has deepened by no more than kSwitchSettleDb over some steps of
    // 1 ms: kSwitchSettleSteps where there is none (within kSwitchSettleEngageDb), kSwitchSettleEngagedSteps once
    // there is any, since on a low note it holds still around each zero crossing (at 50 Hz three steps let Digital out
    // 7.2 dB over, six 2.4 dB). At most kSwitchSettleMaxSteps in all. An attack so slow that it moves less than that
    // (Digital and the bands near 100 ms) is not waited for: no mute of this length covers it.
    static constexpr double kSwitchSettleStepMs = 1.0;
    static constexpr int kSwitchSettleSteps = 3;
    static constexpr int kSwitchSettleEngagedSteps = 6;
    static constexpr int kSwitchSettleMaxSteps = 35;
    static constexpr float kSwitchSettleDb = 0.5f;
    static constexpr float kSwitchSettleEngageDb = 0.05f;

    // Replaces any non-finite sample with silence, into `scratch`, and returns
    // the channel pointers to use downstream. Returns `source` untouched when
    // the block is clean, so normal audio is processed through the host's own
    // buffers and is not merely copied bit-exactly -- it is not copied at all.
    const float* const* sanitizeChannels(
        const float* const* source,
        std::array<std::vector<float>, kMaxChannels>& scratch,
        const float* (&pointers)[kMaxChannels], int nCh, int nSamples) noexcept;

    // DRIVE over a block: its curve, and its amount per host sample.
    struct Drive
    {
        DistortionType type = DistortionType::Off;
        const float* amounts = nullptr;
        float operator()(float sample, int i) const noexcept
        {
            return type == DistortionType::Off ? sample : applyCoreDistortion(sample, type, amounts[i]);
        }
        void block(float* phases, int nSamples, int factor) const noexcept
        {
            if (type == DistortionType::Off) return;
            for (int i = 0; i < nSamples; ++i)
                for (int phase = 0; phase < factor; ++phase, ++phases) *phases = applyCoreDistortion(*phases, type, amounts[i]);
        }
    };
    void processRange(const float* const* in, const float* const* sidechain,
                      float* const* out, int nCh, int nSamples,
                      bool externalSidechain, bool autoMakeup,
                      MultiCompMode mode, int linkMode, int actualOversampling,
                      float digitalLookaheadMs);
    void processVcaRange(const float* const* in, const float* const* sidechain,
                         float* const* out, int nCh, int nSamples, float linkAmount, int linkMode,
                         int hostSidechainDelay, Drive drive) noexcept;
    void processOptoRange(const float* const* in, const float* const* sidechain,
                          float* const* out, int nCh, int nSamples, float linkAmount,
                          int linkMode, int hostSidechainDelay, Drive drive) noexcept;
    void processFetRange(MultiCompMode mode, const float* const* in, const float* const* sidechain,
                         float* const* out, int nCh, int nSamples, bool external, float linkAmount,
                         int linkMode, int factor, int hostSidechainDelay, const float* inputMove,
                         Drive drive) noexcept;
    void processStudioVcaRange(const float* const* in, const float* const* sidechain,
                               float* const* out, int nCh, int nSamples, bool external, float linkAmount,
                               int linkMode, int hostSidechainDelay, const float* inputMove, Drive drive) noexcept;
    void processDigitalRange(const float* const* in, const float* const* sidechain,
                             float* const* out, int nCh, int nSamples, float linkAmount, int linkMode,
                             int factor, int hostSidechainDelay, Drive drive) noexcept;
    void processBusRange(const float* const* in, const float* const* sidechain,
                         float* const* out, int nSamples, bool external, float linkAmount, int factor,
                         int hostSidechainDelay, Drive drive) noexcept;
    void processBusChannels(const float* const* in, const float* const* sidechain,
                            float* const* out, int nCh, int nSamples, bool external, int linkMode, int factor,
                            int hostSidechainDelay, Drive drive) noexcept;
    void idleHostRateFeeds(const float* sc0, const float* sc1, int nSamples, int hostSidechainDelay,
                           bool midSideDetector, bool idleKeyFeed = true) noexcept;
    void syncModeParameters(MultiCompMode mode, float digitalLookaheadMs) noexcept;
    void prepareLookahead(const float* const* in, const float* (&processingIn)[kMaxChannels],
                          int nCh, int nSamples, int delay);
    void processMultiband(const float* const* input, const float* const* sidechain,
                          float* const* output, int nCh, int nSamples, int linkMode, Drive drive);
    float outputKnobDb(MultiCompMode mode) const noexcept;
    float inputKnobDb(MultiCompMode mode) const noexcept;
    static const float* knobMove(LinearRamp& ramp, float targetDb, std::vector<float>& curve, int nSamples) noexcept;
    std::array<float, 3> crossoverTargets() const noexcept;
    void prepareCrossovers() noexcept;
    void resetCrossovers() noexcept;
    void updateCrossoverTargets() noexcept;
    void rebuildMultibandTopology(std::uint8_t mask) noexcept;
    DuskCrossover& crossoverForBoundary(int boundary, int channel, bool sidechain) noexcept;
    void updateMeters(float inPeak, float* const* out, int nCh, int nSamples);
    // Advances the raw-input history and leaves the latency-aligned dry in
    // `bypassDry`. Never writes the output: `out` may alias `in`, and the
    // stages that follow still have to read the untouched input.
    void processLatencyHistory(const float* const* in, int nCh,
                               int nSamples, int delay) noexcept;
    void processSidechainListenHistory(const float* const* sidechain, int nCh,
                                       int nSamples, int delay) noexcept;
    void resetAutoGainMeasurement() noexcept;
    MultiCompMode currentMode() const noexcept;
    float globalMixTarget(MultiCompMode mode) const noexcept;
    // What a block runs in, as far as a switch is concerned: the mode, the Oversampling setting (0..2) and FET
    // BLACK's Ratio position and Curve (All buttons have their own laws, and on the Measured curve their own arm).
    struct SwitchConfig
    {
        int mode = -1;
        int oversampling = 0;
        int fetRatio = 0;
        int fetCurve = 0;
        // How two channels run: 0 linked, 1 Mid-Side, 2 Dual Mono (one channel: 0). Only into or out of Mid-Side is
        // a switch: between its encoder and its decoder every filter and delay holds the other layout's signals.
        int linkMode = 0;
        // Multiband's band buttons as it runs them (multibandButtons): on in bits 0..3, S in 4..7, B in 8..11.
        unsigned bands = 0;
        // DRIVE's curve (0 at an amount of 0, where none runs: the first percent bends the peaks already), and its
        // amount, held with it. The amount on its own ramps (driveAmountRamp).
        int drive = 0;
        float driveAmount = 0.0f;
        // The lookaheads (ms, as their parameters hold them), held with the rest while a switch fades out: a preset
        // or INIT that writes Mode and Lookahead together moves every delay line at the switch, in silence, not at
        // the request. A lookahead change on its own is not a switch (switchChangesAudioPath): it applies at once,
        // so a dragged or automated lookahead never gates the output.
        float globalLookahead = 0.0f;
        float digitalLookahead = 0.0f;
    };
    SwitchConfig requestedConfig(int nCh) const noexcept;
    unsigned multibandButtons() const noexcept;
    bool switchChangesAudioPath(const SwitchConfig& from, const SwitchConfig& to) const noexcept;
    bool startsFromRest(const SwitchConfig& from, const SwitchConfig& to) const noexcept;
    void armSwitchSettle(const SwitchConfig& to) noexcept;
    void holdWaitInMode(MultiCompMode mode) noexcept;
    void advanceSwitchSettle(int nSamples) noexcept;
    void holdWetShare(int nSamples) noexcept;
    void releaseSwitchDuckDryPaths() noexcept;
    void armSwitchDuckDryPaths(const SwitchConfig& from, const SwitchConfig& to) noexcept;
    // The chain Sidechain Listen hears in a mode (listenChainFor): the switch duck fades the listen path where it
    // changes (switchDuckListenChain).
    int listenChainFor(int mode) const noexcept;
    // The furthest any path the duck fades is from silence: the wet path's position, and each armed dry path's.
    int switchDuckSilentAt() const noexcept;
    int reportedLatencyFor(const SwitchConfig& config) const noexcept;
    int switchMuteSamples(const SwitchConfig& to) const noexcept;
    void resetSwitchDuck() noexcept;
    bool advanceSwitchDuck(int nSamples, int& shaped) noexcept;
    void publishCarriedLatency(MultiCompMode mode, int latency) noexcept;
    void padWetPath(float* const* out, int nCh, int nSamples) noexcept;
    void holdPaddingThroughSwitch(int previousMode) noexcept;
    int paddingForMode(int mode) const noexcept;
    static float advanceFetStartupBlend(int& activeSamples,
                                        int fullCorrectionSamples,
                                        int correctionEndSamples) noexcept;
    int latencySamplesForMode(MultiCompMode mode, float globalLookaheadMs,
                              float digitalLookaheadMs) const noexcept;
    // The part of a mode's latency its controls cannot change.
    int baseLatencyForMode(MultiCompMode mode) const noexcept;
    // A lookahead in host samples (lookaheadHostSamples, which Digital's mode-rate delay rounds with too). The
    // latency, the delays and the delay lines' sizes all round it here.
    int lookaheadSamples(float milliseconds) const noexcept;

    MultiCompParameterState params;
    float busFadeControl = 0.0f;
    std::atomic<float> busFadeMeter{0.0f};
    MultiCompParameterState modeParams;
    MultiCompModes modes;
    double sampleRate = 48000.0;
    int maxBlock = 512;
    std::array<MultiCompAntiAliasing, kMaxChannels> oversamplers;
    // OPTO's detector feeds use the classic 47-tap upsampler on the host-rate sidechain (delayed by
    // kHostSidechainAlignmentSamples); the loop's gain is applied to the wide-FIR audio path.
    // keyOversamplers take the key up the audio's own filters, for BUS and for the FETs while they detect on a key
    // (processFetRange). Other modes leave the feeds idle (LazyUpsampler).
    std::array<LazyUpsampler<MultiCompOversampler>, kMaxChannels> optoOwnDetectorUpsamplers;
    std::array<LazyUpsampler<MultiCompAntiAliasing>, kMaxChannels> keyOversamplers;
    MultiCompTruePeakDetector truePeakDetector;
    bool truePeakActive = false;   // the detector ran last block (an idle one restarts from rest)
    std::array<MultiCompSidechainFilter, kMaxChannels> sidechainFilters;
    bool sidechainHPActive = false;   // the high-pass ran last block (an idle one restarts from rest)
    // The sidechain EQ shapes this block's key: a shelf is off 0 dB, or was and has not run out. The detectors that read
    // the audio itself take the key then.
    bool sidechainShaped = false;
    int shelfTailSamples = 0;   // what is left of the shelves' tail (MultiCompSidechainEQ::kTailSeconds)
    std::array<vcaLaw::OutputVoicing, kMaxChannels> vcaOutputVoicing;
    bool vcaVoicingActive = false;
    std::array<vcaLaw::LowFrequencyHighPass, kMaxChannels> vcaAudioCoupling;
    bool vcaAudioCouplingActive = false;
    std::array<vcaLaw::LowFrequencyHighPass, kMaxChannels> vcaDetectorCoupling;
    bool vcaDetectorCouplingActive = false;
    std::array<vcaLaw::SidechainResponse, kMaxChannels> vcaScResponse;
    bool vcaScResponseActive = false;
    int vcaLifecycleChannels = 0;
    std::array<MultiCompSidechainEQ, kMaxChannels> sidechainEQ;

    std::array<DuskCrossover, kMaxChannels> crossover1, crossover2, crossover3;
    std::array<DuskCrossover, kMaxChannels> scCrossover1, scCrossover2, scCrossover3;
    // Each lower branch must carry the all-pass rotation of the splits after it.
    // Index by physical band / later boundary / channel so unchanged paths keep
    // their history when an unrelated band is enabled or disabled.
    using MultibandPhaseFilters = std::array<std::array<std::array<DuskCrossover,
        kMaxChannels>, kMultiCompBands - 1>, kMultiCompBands - 1>;
    MultibandPhaseFilters multibandPhase, sidechainMultibandPhase;
    bool rightBandHistory = false;
    bool separateBandDetector = false;
    std::array<LinearRamp, 3> crossoverRamps;
    std::array<std::vector<float>, 3> crossoverCurves;
    std::array<std::array<std::vector<float>, kMaxChannels>, kMultiCompBands> bands, sidechainBands;
    std::array<std::vector<float>, kMultiCompBands> multibandTargets;   // one channel's gain targets per band
    std::vector<float> multibandOutputGains;
    std::array<std::vector<float>, kMultiCompBands> bandMakeupMoves;   // a moving MAKE-UP's knobMove() per band
    std::array<std::vector<float>, kMaxChannels> processedSidechain;
    std::array<std::vector<float>, kMaxChannels> truePeakKey;   // processedSidechain as True Peak hands it to a detector
    std::array<std::vector<float>, kMaxChannels> modeInput;
    // The running mode's output gain in dB per host sample: its own knob, faded out while Auto Makeup is on.
    // `outputDbSteady`: one value over the block. And DRIVE's amount, and a moving INPUT's knobMove().
    std::vector<float> outputDbCurve, driveAmountCurve, inputMoveCurve;
    bool outputDbSteady = true;
    // VCA block path (processVcaRange): each channel's detector feed, the
    // output gain per host sample, and the cell gain per oversampled phase.
    std::array<std::vector<float>, kMaxChannels> vcaSidechain;
    std::vector<float> vcaGains, vcaOutputGains, vcaPhases;
    // The block paths' host-rate feeds (VCA, OPTO, FET): the aligned host
    // sidechains, then scratch.
    std::array<std::vector<float>, 3> vcaFeedScratch;
    // The OPTO and FET block paths' audio and output per oversampled phase
    // (one mode runs per block).
    std::array<std::vector<float>, kMaxChannels> audioPhaseBlock, outputPhaseBlock;
    // OPTO block path (processOptoRange): the detector feeds per oversampled
    // phase, the audio behind the knob's load, what the pre-stage hands the
    // stage, and the Gain knob per host sample.
    std::array<std::vector<float>, kMaxChannels> optoOwnPhaseBlock, optoOwnFeed, optoLoadedAudio;
    std::array<OptoBandwidth, kMaxChannels> optoBandwidth;
    std::vector<float> optoKeyScratch, optoGainKnob;
    std::array<std::vector<MultiCompModes::OptoStageFeed>, kMaxChannels> optoStageFeeds;
    // keyOversamplers' output per oversampled phase (BUS, and the FETs' key), and
    // per host sample what FET BLACK's Transient divides the reduction by, what
    // the FETs' colour follows (behind that of the blocks before) and BUS's Mix ramp.
    std::array<std::vector<float>, kMaxChannels> keyPhases, fetEasing, fetFollowed;
    std::vector<float> busMixCurve;
    // Studio VCA block path (processStudioVcaRange): each channel's detector level and gain per host sample, and the
    // linear makeup gain shared by both channels.
    std::array<std::vector<float>, kMaxChannels> studioVcaLevels, studioVcaGainCurves;
    std::vector<float> studioVcaMakeupGain;
    // Scratch for the input guard. Written only when a block actually carries
    // a non-finite or above-ceiling sample; see sanitizeChannels.
    std::array<std::vector<float>, kMaxChannels> sanitizedInput, sanitizedSidechain;
    std::vector<float> dry, bypassDry, fetStartupInput;
    std::vector<float> mixCurve, bypassCurve, autoGainCurve, listenCurve, fadeCurve, listenSource, switchDuckCurve,
        switchDuckDryCurve, switchDuckLatencyCurve, switchDuckListenCurve;
    std::array<std::vector<float>, kMaxChannels> dryPathDelay;
    std::array<int, kMaxChannels> dryPathWrite{{0, 0}};
    std::array<std::vector<float>, kMaxChannels> bypassDelay;
    int bypassWrite = 0;
    std::array<std::vector<float>, kMaxChannels> sidechainListenDelay;
    std::array<int, kMaxChannels> sidechainListenWrite{{0, 0}};
    std::array<std::vector<float>, kMaxChannels> delayedInput;
    std::array<std::vector<float>, kMaxChannels> globalLookahead;
    std::array<int, kMaxChannels> globalLookaheadWrite{{0, 0}};
    // DIGITAL's detector goes from the key's level at one host sample to the next: the last one of the block before.
    std::array<float, kMaxChannels> digitalKeyEnd{{0.0f, 0.0f}};
    std::array<bool, kMaxChannels> digitalKeyEndValid{{false, false}};
    // Host-rate sidechain delay that keeps the calibrated detector-to-audio
    // timing of the OPTO feeds and the FET link control under the wide audio
    // FIR (MultiCompAntiAliasing::kHostSidechainAlignmentSamples).
    static constexpr int kHostSidechainRing = 32;
    static_assert(MultiCompAntiAliasing::kHostSidechainAlignmentSamples < kHostSidechainRing,
                  "host sidechain ring must cover the alignment delay");
    std::array<std::array<float, kHostSidechainRing>, kMaxChannels> hostSidechainHistory{};
    int hostSidechainWrite = 0;
    std::array<double, kMultiCompBands * kMaxChannels> multibandEnvelopes{};
    std::array<float, kMaxChannels> fetStartupInputPeak{{0.0f, 0.0f}};
    std::array<int, kMaxChannels> fetStartupActiveSamples{{0, 0}};
    std::array<int, kMaxChannels> fetStartupSilentSamples{{0, 0}};
    std::uint8_t activeBandMask = 0x0f;
    std::array<int, kMultiCompBands> enabledBandIndices{{0, 1, 2, 3}};
    std::array<int, kMultiCompBands - 1> stageBoundaryIndices{{0, 1, 2}};
    int numEnabledBands = kMultiCompBands;
    int numActiveStages = kMultiCompBands - 1;
    int topBandIndex = kMultiCompBands - 1;

    LinearRamp busMixRamp;
    LinearRamp digitalMixRamp;
    SmoothedValue globalMixSmoother;
    LinearRamp bypassRamp;
    LinearRamp sidechainListenRamp;
    LinearRamp manualMakeupScaleRamp;
    // The gain knobs in dB and DRIVE's amount (0..1), ramped so that a move within a mode does not play as a step at
    // the next block: the running mode's output (outputKnobDb()) and input (inputKnobDb()), and Multiband's band
    // MAKE-UPs. `knobsStart`: a mode was entered, and its knobs start where they are.
    LinearRamp outputKnobRamp, inputKnobRamp, driveAmountRamp;
    std::array<LinearRamp, kMultiCompBands> bandMakeupRamps;
    bool knobsStart = true;
    MultiCompAutoGainMatcher autoGainMatcher;
    SmoothedValue autoGainSmoother;
    bool bypassSettled = false;
    bool lastBypass = false;
    bool lastExternalSidechain = false;
    bool lastAutoMakeup = false;
    bool firstBlock = true;
    SwitchConfig lastConfig;           // what the last block ran in; mode -1: none since prepare() or reset()
    SwitchConfig blockConfig;          // what this block runs in: the old one while a ducked switch fades it out
    unsigned switchDuckSwitches = 0;   // switches the duck has made (tests: MultiCompDSPTestAccess)
    // A switch that changes the audio path (switchChangesAudioPath()) is ducked: every mode switch (owner ruling
    // 2026-11-05; until then only those that changed the anti-alias oversampler's factor or brought Opto's output
    // stage in or out, ruling 2026-10-21), an Oversampling change that changes the mode's path, FET BLACK's Ratio
    // into or out of All, and its Curve at All, Mid-Side in or out, Multiband's band buttons and DRIVE's curve.
    // Instant, each replayed or skipped part of a delay line, restarted a filter from rest, swapped a running state
    // for one at rest or cut a band or a curve in under the audio. The old configuration is held while the wet path
    // fades out, the switch happens at silence, the realignment stays muted (one that starts from rest until its gain
    // reduction has caught up, switchSettleStepsLeft) and the new configuration fades in (processBlockExternal). A
    // switch that also moves a dry path fades it too (switchDuckDryMix and below).
    SwitchConfig switchDuckHeld;   // the old configuration, processed while the fade runs; mode -1: none held
    int switchDuckPosition = 1;    // wet fade position in samples: 0 silent .. switchDuckFadeSamples full
    int switchDuckMuted = 0;       // samples still muted after the switch (switchMuteSamples)
    int switchDuckFadeSamples = 1;
    // The entered mode's wait for its gain reduction (kSwitchSettleSteps): the wet path alone stays muted for it.
    int switchSettleStepSamples = 1;
    int switchSettleStepsLeft = 0;       // steps the wait may still take; 0: none
    int switchSettleStepRemaining = 0;   // samples to the end of this step; no block part runs past it
    int switchSettleStillSteps = 0;      // steps since the reduction last deepened
    bool switchSettleEngaged = false;    // some channel has started to reduce
    // The reduction (dB, 0 or below) each channel deepened to then; in Multiband each band's in each channel, as
    // multibandEnvelopes.
    std::array<float, kMultiCompBands * kMaxChannels> switchSettleDb{};
    // BUS and Digital with their own MIX below 100 % blend their dry in ahead of the duck. There the wait holds the wet
    // share alone, at the mode's output gain (holdWetShare), and the duck opens for the dry after the mute.
    bool switchSettleInMode = false;
    int switchWetSharePosition = 1;      // the wet share's fade, on the duck's scale
    int switchWetMuted = 0;              // samples the duck's wet path stays muted after the wait moved into the mode
    // The dry paths a switch moves, faded with the wet path until each is back at full gain (the wet path may wait on
    // in silence, switchSettleStepsLeft), each from full gain where it is armed (a request that retargets a fade can
    // arm one mid-way) and on a position of its own, same scale:
    // - Mix's dry (switchDuckDryPosition) when Multiband comes in, goes or splits anew (its dry is the band sum), the
    //   reported latency moves (a lookahead counts in one mode and not the other, or, without host latency padding,
    //   any two base latencies), or its level does (the modes run different Mix controls, and Auto Makeup's gain,
    //   which goes over the dry too, starts again at unity);
    // - the bypass and listen paths (switchDuckLatencyPosition) when the latency moves, since their delay lines then
    //   change length;
    // - the key going into the listen delay line (switchDuckListenPosition) when the chain Listen hears changes
    //   (listenChainFor): the splice reaches the listen output that delay after the switch, and the fade with it.
    bool switchDuckDryMix = false;
    bool switchDuckDryLatency = false;
    bool switchDuckListenChain = false;
    int switchDuckDryPosition = 1;
    int switchDuckLatencyPosition = 1;
    int switchDuckListenPosition = 1;
    // Samples, from this block's first, whose output the duck still shapes where Auto Makeup measures it (after the
    // wet padding): the measurement skips them, so the matcher never takes the duck for gain reduction.
    int autoGainDuckSkip = 0;
    // The latencies the output carries (getLatencySamples(), getHostLatencySamples()): those of the configuration
    // the last block part ran, published by the audio thread at its end (publishCarriedLatency()), so the reports read
    // on any thread and an edit made while a block runs does not move them before a block has run it; -1 before the
    // first block after prepare() or reset().
    std::atomic<int> carriedLatency{-1};
    std::atomic<int> carriedHostLatency{-1};
    // Host latency padding (setHostLatencyPadding): the wet path delayed to the
    // deepest mode's latency, part by part. Multiband's dry is its split-band
    // sum, built after the dry delay line, so it takes the same padding in a
    // pad of its own, which the other modes keep fed with their dry input.
    bool hostLatencyPadding = false;
    LatencyPad latencyPad;
    LatencyPad multibandDryPad;
    int paddingHoldMode = -1;      // the mode whose padding a ducked switch keeps (holdPaddingThroughSwitch)
    int paddingHoldSamples = 0;    // samples it keeps it for
    // Samples Mix and the Auto Makeup gain still run at the old mode's values after a mode switch, while the wet
    // padding plays the last of its fade-out; then they start at the entered mode's. -1: no switch pending.
    int oldGainSamples = -1;
    int autoGainHoldSamples = 0;
    double autoGainInputPower = 0.0;
    double autoGainOutputPower = 0.0;
    int autoGainMeasurementCount = 0;
    int antiAliasLatency = 0;

    std::array<std::atomic<float>, kMultiCompBands> bandGR{{0.0f, 0.0f, 0.0f, 0.0f}};
    busLaw::CompressionMeter busCompressionMeter;
    std::atomic<float> busMeterReading{0.0f};
    std::atomic<float> masterGR{0.0f}, inputLevel{-60.0f}, outputLevel{-60.0f};
    std::uint32_t noiseState = 0x6d2b79f5u;
};

} // namespace duskaudio
