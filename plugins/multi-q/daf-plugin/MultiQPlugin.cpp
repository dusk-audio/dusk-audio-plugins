// Copyright (C) 2026 Dusk Audio — GNU GPL v3.0 or later (see repository LICENSE).
// Third-party components in the built plugins (DAF — ISC; Dear ImGui — MIT; and
// others) are attributed in plugins/shared-daf/THIRD_PARTY_LICENSES.md.
//
// MultiQPlugin.cpp — DAF shell around the framework-free MultiQDSP core.
//
// The shell owns the 192 host-automation parameters (MultiQParams.hpp), caches
// them as relaxed atomics, and snapshots them into a MultiQDSP::Params struct
// once per block before calling MultiQDSP::process(). The DSP core is unchanged.

#include "DafPlugin.hpp"
#include "MultiQAccess.hpp"
#include "MultiQParams.hpp"
#include "MultiQProgramPresets.hpp"  // Digital factory presets (host programs)
#include "MultiQVersion.hpp"
#include "MultiQDSP.hpp"
#include "DuskDenormals.hpp"
#include "DuskInputGuard.hpp"
#include "util/CrashLog.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <mutex>
#include <string>

START_NAMESPACE_DAF

class MultiQPlugin : public Plugin
{
    DuskCrashLog::ScopedRegistration crashLog_ { "Multi-Q 2", MQ2_VERSION_STRING };

public:
    MultiQPlugin()
        : Plugin(kParamCount,
                 1 + mqprog::kNumDigitalPrograms + mqprog::kNumBritishPrograms + mqprog::kNumTubePrograms
                     /* Default + Digital + British + Tube presets */,
                 2 /* states: the Match learned/correction blob + the UI preset selection */)
    {
        for (uint32_t i = 0; i < kParamCount; ++i)
            values[i].store(kMqParams[i].def, std::memory_order_relaxed);
    }

    // same-process meter/analyzer access for the UI bridge (MultiQAccess.hpp)
    float inPeakLForUI()  const noexcept { return dsp.getInputPeakL(); }
    float inPeakRForUI()  const noexcept { return dsp.getInputPeakR(); }
    float outPeakLForUI() const noexcept { return dsp.getOutputPeakL(); }
    float outPeakRForUI() const noexcept { return dsp.getOutputPeakR(); }
    const duskaudio::SpectrumRing* outSpecForUI() const noexcept { return &dsp.outputSpectrum(); }
    const duskaudio::SpectrumRing* inSpecForUI()  const noexcept { return &dsp.inputSpectrum(); }
    float bandDynGainForUI(int band) const noexcept { return dsp.getBandDynamicGain(band); }
    float limiterGrForUI() const noexcept { return dsp.getLimiterGainReduction(); }

    // Solo write-bridge (transient editor state — the UI drives it, it is not a
    // host-automatable parameter, mirroring the JUCE build's soloedBand/deltaSolo).
    void setSoloForUI(int band, bool delta) noexcept
    {
        soloBand.store(band, std::memory_order_relaxed);
        deltaSolo.store(delta, std::memory_order_relaxed);
    }
    int  soloBandForUI()  const noexcept { return soloBand.load(std::memory_order_relaxed); }
    bool soloDeltaForUI() const noexcept { return deltaSolo.load(std::memory_order_relaxed); }

    //--- Match spectrum-EQ UI bridge (message thread) --------------------------
    void matchStartLearnCurrentForUI(bool on) noexcept
    {
        const StateGuard guard(stateMutex);
        if (on) dsp.matchProcessor().requestStartLearnCurrent();
        else    dsp.matchProcessor().requestStopLearning();
    }
    void matchStartLearnReferenceForUI(bool on) noexcept
    {
        const StateGuard guard(stateMutex);
        if (on) dsp.matchProcessor().requestStartLearnReference();
        else    dsp.matchProcessor().requestStopLearning();
    }
    bool matchComputeForUI() noexcept
    {
        const StateGuard guard(stateMutex);
        // Read the live Match params (mirrors MultiQ::computeMatchCorrection).
        auto f = [this](int i) { return param((uint32_t)i); };
        const float applyAmount = f(kParamMatchApply) / 100.0f;      // -1..+1
        const float smoothing   = f(kParamMatchSmoothing);          // semitones
        const bool  limitBoost  = f(kParamMatchLimitBoost) > 0.5f;
        const bool  limitCut    = f(kParamMatchLimitCut) > 0.5f;
        const float maxBoostDB  = limitBoost ? 6.0f : 0.0f;         // 0 = hard ±15 only
        const float maxCutDB    = limitCut ? -6.0f : 0.0f;
        const bool ok = dsp.matchProcessor().computeCorrection(
            smoothing, applyAmount, maxBoostDB, maxCutDB, /*minimumPhase*/ true);
        // No setLatency() here — this runs on the message thread. run()'s per-block
        // updateLatency() reports any Match-FIR latency change (DAF contract: setLatency
        // is confined to run()/activate()).
        return ok;
    }
    void matchClearForUI() noexcept
    { const StateGuard guard(stateMutex); dsp.matchProcessor().requestClear(); }

    bool matchIsLearningForUI() const noexcept
    { const StateGuard guard(stateMutex); return dsp.matchProcessor().isLearning(); }
    bool matchIsLearningCurrentForUI() const noexcept
    { const StateGuard guard(stateMutex); return dsp.matchProcessor().isLearningCurrent(); }
    bool matchIsLearningReferenceForUI() const noexcept
    { const StateGuard guard(stateMutex); return dsp.matchProcessor().isLearningReference(); }
    int matchFrameCountForUI() const noexcept
    { const StateGuard guard(stateMutex); return dsp.matchProcessor().getLearningFrameCount(); }
    bool matchHasCurrentForUI() const noexcept
    { const StateGuard guard(stateMutex); return dsp.matchProcessor().hasCurrentSpectrum(); }
    bool matchHasReferenceForUI() const noexcept
    { const StateGuard guard(stateMutex); return dsp.matchProcessor().hasReferenceSpectrum(); }
    bool matchHasCorrectionForUI() const noexcept
    { const StateGuard guard(stateMutex); return dsp.matchProcessor().hasCorrectionCurve(); }
    void matchGetCurrentDbForUI(float* out, int n) const noexcept
    { const StateGuard guard(stateMutex); dsp.matchProcessor().getCurrentSpectrumDB(out, n); }
    void matchGetReferenceDbForUI(float* out, int n) const noexcept
    { const StateGuard guard(stateMutex); dsp.matchProcessor().getReferenceSpectrumDB(out, n); }
    void matchGetCorrectionDbForUI(float* out, int n) const noexcept
    { const StateGuard guard(stateMutex); dsp.matchProcessor().getCorrectionCurveDB(out, n); }

    // Persisted UI dropdown selection ("d,b,t"), read back by the editor on open so
    // the preset dropdown reflects the loaded preset (see initState index 1).
    std::string uiPresetsForUI() const
    { const StateGuard guard(stateMutex); return uiPresetsStr; }

protected:
    //--- metadata --------------------------------------------------------------
    const char* getLabel() const override { return "MultiQ2"; }
    const char* getDescription() const override
    {
        return "Universal EQ: 8-band digital EQ with per-band shapes, routing, "
               "saturation and dynamics, plus British console and Tube EQ characters.";
    }
    const char* getMaker() const override    { return "Dusk Audio"; }
    const char* getHomePage() const override { return "https://dusk-audio.github.io/"; }
    const char* getLicense() const override  { return "GPL-3.0-or-later"; }
    uint32_t    getVersion() const override
    { return d_version(MQ2_VERSION_MAJOR, MQ2_VERSION_MINOR, MQ2_VERSION_PATCH); }
    int64_t     getUniqueId() const override { return d_cconst('D', 's', 'M', 'q'); } // DsMq

    //--- parameters ------------------------------------------------------------
    void initParameter(uint32_t index, Parameter& p) override
    {
        if (index >= kParamCount)
            return;

        // The single global bypass takes the host bypass designation (which sets
        // its own name/symbol/range); everything else is a normal parameter.
        if (index == kParamBypass)
        {
            p.initDesignation(kParameterDesignationBypass);
            return;
        }

        const MqParam& d = kMqParams[index];
        switch (d.kind)
        {
        case 'c': // discrete choice
        case 'b': // boolean toggle (Off/On), exposed as a 2-value integer choice
            p.hints = kParameterIsAutomatable | kParameterIsInteger;
            break;
        default:  // 'f' linear / 'g' skewed float (UI owns the skew feel)
            p.hints = kParameterIsAutomatable;
            break;
        }

        p.name       = d.name;
        p.symbol     = d.id;
        p.unit       = d.unit;
        p.ranges.def = d.def;
        p.ranges.min = d.min;
        p.ranges.max = d.max;

        if ((d.kind == 'c' || d.kind == 'b') && d.choices != nullptr && d.numChoices > 0)
        {
            p.enumValues.count = (uint8_t)d.numChoices;
            p.enumValues.restrictedMode = true;
            auto* const vals = new ParameterEnumerationValue[d.numChoices];
            for (int i = 0; i < d.numChoices; ++i)
            {
                vals[i].value = (float)i;
                vals[i].label = d.choices[i];
            }
            p.enumValues.values = vals; // DAF takes ownership
        }
    }

    float getParameterValue(uint32_t index) const override
    {
        return index < kParamCount ? values[index].load(std::memory_order_relaxed) : 0.0f;
    }

    void setParameterValue(uint32_t index, float value) override
    {
        if (index < kParamCount)
            values[index].store(value, std::memory_order_relaxed);
    }

    //--- programs (factory presets) --------------------------------------------
    // Program 0 = "Default" (all params to layout defaults); the rest are the
    // factory presets ported from MultiQPresets.h (see MultiQProgramPresets.hpp),
    // laid out contiguously as [Default][Digital..][British..][Tube..]. Each
    // British/Tube preset carries its eq_type in the sparse table, so applying its
    // pairs also switches the plugin into that character.
    void initProgramName(uint32_t index, String& programName) override
    {
        if (index == 0) { programName = "Default"; return; }
        uint32_t pi = index - 1;
        if (pi < (uint32_t)mqprog::kNumDigitalPrograms)
        { programName = mqprog::kDigitalPrograms[pi].name; return; }
        pi -= (uint32_t)mqprog::kNumDigitalPrograms;
        if (pi < (uint32_t)mqprog::kNumBritishPrograms)
        { programName = mqprog::kBritishPrograms[pi].name; return; }
        pi -= (uint32_t)mqprog::kNumBritishPrograms;
        if (pi < (uint32_t)mqprog::kNumTubePrograms)
            programName = mqprog::kTubePrograms[pi].name;
    }

    void loadProgram(uint32_t index) override
    {
        // Every program starts from layout defaults, then the selected preset
        // applies its sparse (paramIndex,value) overrides on top.
        for (uint32_t i = 0; i < kParamCount; ++i)
            values[i].store(kMqParams[i].def, std::memory_order_relaxed);
        if (index == 0)
            return;

        const mqprog::Program* prog = nullptr;
        uint32_t pi = index - 1;
        if (pi < (uint32_t)mqprog::kNumDigitalPrograms)
        {
            values[kParamEqType].store(0.0f, std::memory_order_relaxed); // Digital character
            prog = &mqprog::kDigitalPrograms[pi];                        // (Digital rows omit eq_type)
        }
        else if ((pi -= (uint32_t)mqprog::kNumDigitalPrograms) < (uint32_t)mqprog::kNumBritishPrograms)
        {
            prog = &mqprog::kBritishPrograms[pi]; // British rows carry eq_type=British
        }
        else if ((pi -= (uint32_t)mqprog::kNumBritishPrograms) < (uint32_t)mqprog::kNumTubePrograms)
        {
            prog = &mqprog::kTubePrograms[pi];    // Tube rows carry eq_type=Tube
        }
        if (prog == nullptr)
            return;
        for (int i = 0; i < prog->count; ++i)
        {
            const uint32_t idx = prog->pairs[i].idx;
            if (idx < kParamCount)  // guard: a malformed generated preset must not write OOB
                values[idx].store(prog->pairs[i].val, std::memory_order_relaxed);
        }
    }

    //--- state (Match learned spectra + correction FIR) ------------------------
    // One host-persisted state key: "matchData" (a base64 blob of the learned
    // current/reference spectra + correction curve + FIR). WANT_FULL_STATE lets
    // the host pull it via getState() on save. The blob is applied after the DSP
    // is prepared (activate()), so a restore that arrives before activate() is
    // cached and re-applied — MultiQMatch::deserialize rebuilds the FIR and
    // re-activates the convolver on the next processed block.
    void initState(uint32_t index, State& state) override
    {
        if (index == 0)
        {
            state.key          = "matchData";
            state.label        = "Match EQ Data";
            state.defaultValue = "";
            state.hints        = kStateIsHostReadable | kStateIsBase64Blob;
        }
        else if (index == 1)
        {
            // The UI dropdown selections (digital,british,tube preset indices) are
            // editor state, not host params. Persist them so the dropdown shows the
            // loaded preset again after the editor is closed and reopened. The UI
            // pushes it on apply (UI::setState) and reads it back via the bridge.
            state.key          = "uiPresets";
            state.label        = "UI Preset Selection";
            state.defaultValue = "";
            state.hints        = kStateIsHostReadable;
        }
    }

    String getState(const char* key) const override
    {
        const StateGuard guard(stateMutex);
        if (std::strcmp(key, "matchData") == 0)
            return String(dspPrepared ? dsp.matchProcessor().serialize().c_str() : matchStateStr.c_str());
        if (std::strcmp(key, "uiPresets") == 0)
            return String(uiPresetsStr.c_str());
        return String();
    }

    bool validateStateValue(const char* key, const char* value) const override
    {
        if (key == nullptr || value == nullptr) return false;
        if (std::strcmp(key, "uiPresets") == 0) return true;
        return std::strcmp(key, "matchData") == 0
            && (value[0] == '\0' || duskaudio::MultiQMatch::validateState(value));
    }

    void setState(const char* key, const char* value) override
    {
        if (value == nullptr) return;
        const StateGuard guard(stateMutex);
        if (std::strcmp(key, "uiPresets") == 0)
        {
            uiPresetsStr = value;
            return;
        }
        if (std::strcmp(key, "matchData") != 0)
            return;
        const std::string candidate = value[0] != '\0' ? value : duskaudio::MultiQMatch::emptyState();
        const bool accepted = dspPrepared ? dsp.matchProcessor().deserialize(candidate)
                                          : duskaudio::MultiQMatch::validateState(candidate);
        if (accepted) matchStateStr = candidate;
        // No setLatency() here (message thread). run() reports any FIR latency change.
    }

    //--- lifecycle -------------------------------------------------------------
    void activate() override
    {
        const StateGuard guard(stateMutex);
        prepareDsp(getSampleRate(), getBufferSize());
        // A CLAP host reads the latency here and nowhere else. It comes from the
        // parameters and the restored Match correction, so run() reports the
        // same value until they change: no restart request on a plain
        // activate/run cycle.
        MultiQDSP::Params p;
        fillParams(p);
        updateLatency(p);
    }

    void deactivate() override
    {
        const StateGuard guard(stateMutex);
        if (!dspPrepared) return;
        // DAF has stopped processing. Flush queued UI commands before saving,
        // so Clear or a just-loaded correction cannot be lost to the next prepare.
        cacheMatchState();
        // The editor remains usable while inactive. Keep its spectra/correction;
        // activate() prepares fresh processing buffers before audio can resume.
    }

    void sampleRateChanged(double newSampleRate) override
    {
        const StateGuard guard(stateMutex);
        if (dspPrepared) prepareDsp(newSampleRate, getBufferSize());
    }

    void bufferSizeChanged(uint32_t newBufferSize) override
    {
        const StateGuard guard(stateMutex);
        if (dspPrepared) prepareDsp(getSampleRate(), newBufferSize);
    }

    void ioChanged(uint16_t numInputs, uint16_t numOutputs) override
    {
        // DAF_PLUGIN_EXTRA_IO permits only matched mono or stereo layouts.
        // DAF calls this while deactivated, so the audio thread sees a stable
        // channel count when processing resumes.
        activeChannels = (numInputs == 1 && numOutputs == 1) ? 1 : 2;
    }

    //--- audio -----------------------------------------------------------------
    void run(const float** inputs, float** outputs, uint32_t frames) override
    {
        const duskaudio::ScopedFlushDenormals noDenormals;
        if (frames == 0) return;

        // Hard bypass: pass the input through, under the same input ceiling as the
        // DSP (DuskInputGuard.hpp), so a sample that is not audio is silence here too.
        // Bounded by activeChannels: a mono AU instance only owns outputs[0], and
        // touching outputs[1] there writes past the host's buffer list.
        if (values[kParamBypass].load(std::memory_order_relaxed) > 0.5f)
        {
            if (lastLatency != 0)
            {
                lastLatency = 0;
                setLatency(0);
            }
            for (int c = 0; c < activeChannels; ++c)
                duskaudio::copyWithoutNonAudio(inputs[c], outputs[c], (int)frames);
            dsp.interrupted();   // what the DSP holds is stale when processing resumes
            return;
        }

        MultiQDSP::Params p;
        fillParams(p);
        dsp.process(inputs, outputs, activeChannels, (int)frames, p);
        updateLatency(p); // a settings change moves it; DAF has the host restart once
    }

private:
    using MultiQDSP = duskaudio::MultiQDSP;
    using EQType    = duskaudio::EQType;
    using StateGuard = std::lock_guard<std::mutex>;

    // Lifecycle callbacks run with audio stopped. All callers hold stateMutex;
    // it also excludes non-RT UI/core accesses while prepare/reset replaces data.
    void cacheMatchState()
    {
        dsp.matchProcessor().audioThreadSync();
        dsp.matchProcessor().requestStopLearning();
        dsp.matchProcessor().audioThreadSync();
        matchStateStr = dsp.matchProcessor().serialize();
    }
    void prepareDsp(double sampleRate, uint32_t bufferSize)
    {
        if (dspPrepared) cacheMatchState();
        dsp.prepare(sampleRate, static_cast<int>(bufferSize));
        dspPrepared = true;
        dsp.matchProcessor().deserialize(matchStateStr);
    }

    // A parameter's value, held to its declared range. A host need not keep values in range (an
    // LV2 host's control ports, for one; DAF drops only non-finite values), and one block of a
    // Tube input gain of 800 dB overflowed the Tube path and left it silent for good.
    float param(uint32_t i) const noexcept
    {
        return std::clamp(values[i].load(std::memory_order_relaxed), kMqParams[i].min, kMqParams[i].max);
    }

    // Snapshot the atomic value cache into the core's per-block Params struct.
    void fillParams(MultiQDSP::Params& p) const
    {
        auto f  = [this](int i) { return param((uint32_t)i); };
        auto bl = [&](int i)    { return f(i) > 0.5f; };
        auto ci = [&](int i)    { return (int)std::lround(f(i)); };
        auto lut = [](const float* a, int n, int i)
                   { return a[i < 0 ? 0 : (i >= n ? n - 1 : i)]; };

        for (int band = 0; band < 8; ++band)
        {
            p.bandEnabled[band]     = bl(mqidx::enabled(band));
            p.bandFreq[band]        = f(mqidx::freq(band));
            p.bandQ[band]           = f(mqidx::q(band));
            p.bandRouting[band]     = ci(mqidx::routing(band)); // raw 0=Global..5=Side
            p.bandInvert[band]      = bl(mqidx::invert(band));
            p.bandPhaseInvert[band] = bl(mqidx::phaseInvert(band));
            p.bandPan[band]         = f(mqidx::pan(band));

            if (mqidx::isEdge(band))
            {
                p.bandSlope[band]   = ci(mqidx::slope(band)); // only [0]/[7] meaningful
            }
            else
            {
                p.bandGain[band]     = f(mqidx::gain(band));
                p.bandShape[band]    = ci(mqidx::shape(band));
                p.bandSatType[band]  = ci(mqidx::satType(band));
                p.bandSatDrive[band] = f(mqidx::satDrive(band));
            }

            p.bandDynEnabled[band]   = bl(mqidx::dynEnabled(band));
            p.bandDynThreshold[band] = f(mqidx::dynThreshold(band));
            p.bandDynAttack[band]    = f(mqidx::dynAttack(band));
            p.bandDynRelease[band]   = f(mqidx::dynRelease(band));
            p.bandDynRange[band]     = f(mqidx::dynRange(band));
            p.bandDynRatio[band]     = f(mqidx::dynRatio(band));
        }
        p.dynDetectionRms = ci(kParamDynDetectionMode) == 1;   // Peak=0, RMS=1

        p.masterGain     = f(kParamMasterGain);
        p.processingMode = ci(kParamProcessingMode);
        p.qCoupleMode    = ci(kParamQCoupleMode);
        p.eqType         = ci(kParamEqType);
        p.oversampling   = ci(kParamHqEnabled); // 0=Off,1=2x,2=4x

        // Master-bus utilities (auto_gain_enabled / limiter_enabled / ceiling).
        p.autoGainEnabled = bl(kParamAutoGainEnabled);
        p.limiterEnabled  = bl(kParamLimiterEnabled);
        p.limiterCeiling  = f(kParamLimiterCeiling);

        // Solo / delta-solo come from the UI write-bridge (transient editor state,
        // not host-automatable params) — see multiQSetSolo() in MultiQAccess.hpp.
        p.soloBand  = soloBand.load(std::memory_order_relaxed);
        p.deltaSolo = deltaSolo.load(std::memory_order_relaxed);

        auto& br = p.british;
        br.hpfFreq = f(kParamBritishHpfFreq);  br.hpfEnabled = bl(kParamBritishHpfEnabled);
        br.lpfFreq = f(kParamBritishLpfFreq);  br.lpfEnabled = bl(kParamBritishLpfEnabled);
        br.lfGain  = f(kParamBritishLfGain);   br.lfFreq = f(kParamBritishLfFreq);  br.lfBell = bl(kParamBritishLfBell);
        br.lmGain  = f(kParamBritishLmGain);   br.lmFreq = f(kParamBritishLmFreq);  br.lmQ    = f(kParamBritishLmQ);
        br.hmGain  = f(kParamBritishHmGain);   br.hmFreq = f(kParamBritishHmFreq);  br.hmQ    = f(kParamBritishHmQ);
        br.hfGain  = f(kParamBritishHfGain);   br.hfFreq = f(kParamBritishHfFreq);  br.hfBell = bl(kParamBritishHfBell);
        br.blackMode  = bl(kParamBritishMode); // Brown=0/Black=1
        br.saturation = f(kParamBritishSaturation);
        br.inputGain  = f(kParamBritishInputGain);
        br.outputGain = f(kParamBritishOutputGain);

        // Tube: resolve the 6 stepped choice freqs via the LUTs (MultiQ.cpp:784-842).
        auto& t = p.tube;
        t.lfBoostGain      = f(kParamTubeEqLfBoostGain);
        t.lfBoostFreq      = lut(mqp::kLfBoostHz, 4, ci(kParamTubeEqLfBoostFreq));
        t.lfAttenGain      = f(kParamTubeEqLfAttenGain);
        t.hfBoostGain      = f(kParamTubeEqHfBoostGain);
        t.hfBoostFreq      = lut(mqp::kHfBoostHz, 7, ci(kParamTubeEqHfBoostFreq));
        t.hfBoostBandwidth = f(kParamTubeEqHfBoostBandwidth);
        t.hfAttenGain      = f(kParamTubeEqHfAttenGain);
        t.hfAttenFreq      = lut(mqp::kHfAttenHz, 3, ci(kParamTubeEqHfAttenFreq));
        t.programIn        = bl(kParamTubeEqProgramIn);
        t.midEnabled       = bl(kParamTubeEqMidEnabled);
        t.midIn            = bl(kParamTubeEqMidIn);
        t.midLowFreq       = lut(mqp::kMidLowHz, 5, ci(kParamTubeEqMidLowFreq));
        t.midLowPeak       = f(kParamTubeEqMidLowPeak);
        t.midDipFreq       = lut(mqp::kMidDipHz, 11, ci(kParamTubeEqMidDipFreq));
        t.midDip           = f(kParamTubeEqMidDip);
        t.midHighFreq      = lut(mqp::kMidHighHz, 5, ci(kParamTubeEqMidHighFreq));
        t.midHighPeak      = f(kParamTubeEqMidHighPeak);
        t.inputGain        = f(kParamTubeEqInputGain);
        t.outputGain       = f(kParamTubeEqOutputGain);
        t.tubeDrive        = f(kParamTubeEqTubeDrive);
    }

    // The latency these parameters render; 0 under hard bypass, which passes the
    // input through undelayed (run() reports that directly).
    void updateLatency(const MultiQDSP::Params& p)
    {
        const bool bypassed = values[kParamBypass].load(std::memory_order_relaxed) > 0.5f;
        const int lat = bypassed ? 0 : dsp.getLatencySamples(p);
        if (lat != lastLatency)
        {
            lastLatency = lat;
            setLatency((uint32_t)(lat < 0 ? 0 : lat));
        }
    }

    MultiQDSP dsp;
    // Host-negotiated channel count (AU mono instances); see ioChanged().
    int activeChannels = DAF_PLUGIN_NUM_INPUTS;
    int lastLatency = -1;
    std::atomic<float> values[kParamCount] = {};
    std::atomic<int>  soloBand{-1};    // -1 = no solo (UI-driven, see setSoloForUI)
    std::atomic<bool> deltaSolo{false};
    // Non-RT host/UI/lifecycle only. run() never acquires this mutex.
    mutable std::mutex stateMutex;
    std::string matchStateStr = duskaudio::MultiQMatch::emptyState();
    std::string uiPresetsStr;          // persisted UI dropdown selection "d,b,t" (see initState)
    bool dspPrepared = false;

    DAF_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(MultiQPlugin)
};

Plugin* createPlugin()
{
    return new MultiQPlugin();
}

END_NAMESPACE_DAF

// same-process UI accessors (see MultiQAccess.hpp). Read straight off the live
// DSP instance's lock-free atomics / analyzer ring; null-safe for the split UI.
static DAF_NAMESPACE::MultiQPlugin* asMq(void* p) noexcept
{
    return static_cast<DAF_NAMESPACE::MultiQPlugin*>(p);
}
float multiQGetInputPeakL(void* p)  noexcept { return p ? asMq(p)->inPeakLForUI()  : 0.0f; }
float multiQGetInputPeakR(void* p)  noexcept { return p ? asMq(p)->inPeakRForUI()  : 0.0f; }
float multiQGetOutputPeakL(void* p) noexcept { return p ? asMq(p)->outPeakLForUI() : 0.0f; }
float multiQGetOutputPeakR(void* p) noexcept { return p ? asMq(p)->outPeakRForUI() : 0.0f; }
const duskaudio::SpectrumRing* multiQGetOutputSpectrum(void* p) noexcept
{
    return p ? asMq(p)->outSpecForUI() : nullptr;
}
const duskaudio::SpectrumRing* multiQGetInputSpectrum(void* p) noexcept
{
    return p ? asMq(p)->inSpecForUI() : nullptr;
}
float multiQGetBandDynGain(void* p, int band) noexcept
{
    return p ? asMq(p)->bandDynGainForUI(band) : 0.0f;
}
float multiQGetLimiterGR(void* p) noexcept
{
    return p ? asMq(p)->limiterGrForUI() : 0.0f;
}

// Solo write-bridge (UI → DSP). band = -1 clears solo; delta engages delta-solo.
void multiQSetSolo(void* p, int band, bool delta) noexcept
{
    if (p) asMq(p)->setSoloForUI(band, delta);
}
int  multiQGetSoloBand(void* p)  noexcept { return p ? asMq(p)->soloBandForUI()  : -1; }
bool multiQGetSoloDelta(void* p) noexcept { return p ? asMq(p)->soloDeltaForUI() : false; }

// Match spectrum-EQ write/read bridge (UI → DSP). See MultiQAccess.hpp.
void multiQMatchStartLearnCurrent(void* p, bool on) noexcept   { if (p) asMq(p)->matchStartLearnCurrentForUI(on); }
void multiQMatchStartLearnReference(void* p, bool on) noexcept { if (p) asMq(p)->matchStartLearnReferenceForUI(on); }
bool multiQMatchCompute(void* p) noexcept                       { return p ? asMq(p)->matchComputeForUI() : false; }
void multiQMatchClear(void* p) noexcept                         { if (p) asMq(p)->matchClearForUI(); }
bool multiQMatchIsLearning(void* p) noexcept                    { return p ? asMq(p)->matchIsLearningForUI() : false; }
bool multiQMatchIsLearningCurrent(void* p) noexcept            { return p ? asMq(p)->matchIsLearningCurrentForUI() : false; }
bool multiQMatchIsLearningReference(void* p) noexcept          { return p ? asMq(p)->matchIsLearningReferenceForUI() : false; }
int  multiQMatchFrameCount(void* p) noexcept                    { return p ? asMq(p)->matchFrameCountForUI() : 0; }
bool multiQMatchHasCurrent(void* p) noexcept                    { return p ? asMq(p)->matchHasCurrentForUI() : false; }
bool multiQMatchHasReference(void* p) noexcept                  { return p ? asMq(p)->matchHasReferenceForUI() : false; }
bool multiQMatchHasCorrection(void* p) noexcept                 { return p ? asMq(p)->matchHasCorrectionForUI() : false; }
void multiQMatchGetCurrentDb(void* p, float* out, int n) noexcept    { if (p) asMq(p)->matchGetCurrentDbForUI(out, n); }
void multiQMatchGetReferenceDb(void* p, float* out, int n) noexcept  { if (p) asMq(p)->matchGetReferenceDbForUI(out, n); }
void multiQMatchGetCorrectionDb(void* p, float* out, int n) noexcept { if (p) asMq(p)->matchGetCorrectionDbForUI(out, n); }

// Persisted UI preset-dropdown selection ("d,b,t"), read by the editor on open.
std::string multiQGetUiPresets(void* p) noexcept { return p ? asMq(p)->uiPresetsForUI() : std::string{}; }
