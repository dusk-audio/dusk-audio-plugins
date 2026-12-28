// Copyright (C) 2026 Dusk Audio - GNU GPL v3.0 or later (see repository LICENSE).
// Third-party components in the built plugins (DAF - ISC; Dear ImGui - MIT; and
// others) are attributed in plugins/shared-daf/THIRD_PARTY_LICENSES.md.
//
// DeEsserPlugin.cpp - DAF shell around the framework-free DeEsserDSP engine.
// Every control is a host parameter (DeEsserParams.hpp), cached in relaxed
// atomics and forwarded to the engine's atomic setters; the four meters are
// output parameters read back from the engine.

#include "DafPlugin.hpp"
#include "DeEsserAccess.hpp"
#include "DeEsserDSP.hpp"
#include "DeEsserParams.hpp"
#include "DeEsserVersion.hpp"
#include "util/CrashLog.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>

START_NAMESPACE_DAF

class DeEsserPlugin : public Plugin
{
    DuskCrashLog::ScopedRegistration crashLog_ { "De-Esser", DE_VERSION_STRING };

public:
    DeEsserPlugin()
        : Plugin(kParamCount, kDeNumFactoryPresets, 0)
    {
        for (uint32_t i = 0; i < kParamCount; ++i)
            values[i].store(kDeParams[i].def, std::memory_order_relaxed);
        pushAllParams();
        // Prepared here as well as in activate(), so the latency a host reads
        // before activating is already the one it will get.
        dsp.prepare(getSampleRate());
        updateLatency();
    }

    // Same-process UI bridge (DeEsserAccess.hpp).
    const duskaudio::DeEsserDSP* dspForUI() const noexcept { return &dsp; }

protected:
    //--- metadata --------------------------------------------------------------
    const char* getLabel() const override       { return "DeEsser"; }
    const char* getDescription() const override
    {
        // No raw ampersand or angle brackets here: DAF writes this verbatim into the AU plist.
        return "De-esser: a split-band detector catches sibilance and a steep shelf "
               "cuts it, with an optional cut of the air band above it.";
    }
    const char* getMaker() const override       { return "Dusk Audio"; }
    const char* getHomePage() const override    { return "https://dusk-audio.github.io/"; }
    const char* getLicense() const override     { return "GPL-3.0-or-later"; }
    uint32_t    getVersion() const override
    { return d_version(DE_VERSION_MAJOR, DE_VERSION_MINOR, DE_VERSION_PATCH); }
    int64_t     getUniqueId() const override    { return d_cconst('D', 's', 'E', 's'); } // must match DAF_PLUGIN_UNIQUE_ID

    //--- parameters ------------------------------------------------------------
    void initParameter(uint32_t index, Parameter& p) override
    {
        if (index >= kParamCount)
            return;
        const DeParam& d = kDeParams[index];
        p.name = d.name;
        p.symbol = d.id;
        p.unit = d.unit;
        p.ranges.def = d.def;
        p.ranges.min = d.min;
        p.ranges.max = d.max;
        switch (d.kind)
        {
        case DeParam::kFloat:
            p.hints = kParameterIsAutomatable;
            break;
        case DeParam::kBool:
            p.hints = kParameterIsAutomatable | kParameterIsBoolean | kParameterIsInteger;
            break;
        case DeParam::kBypass:
            p.initDesignation(kParameterDesignationBypass);
            break;
        case DeParam::kOutput:
            p.hints = kParameterIsAutomatable | kParameterIsOutput;
            break;
        }
    }

    float getParameterValue(uint32_t index) const override
    {
        // Meters are clamped to their declared range: wrappers normalise output
        // values by it, and a hot signal can peak above the +6 dB advertised.
        switch (index)
        {
        case kParamInLevel:
            return std::min(kDeParams[index].max, std::max(dsp.inputPeakDb(0), dsp.inputPeakDb(1)));
        case kParamOutLevel:
            return std::min(kDeParams[index].max, std::max(dsp.outputPeakDb(0), dsp.outputPeakDb(1)));
        case kParamEssReduction:
        case kParamHiReduction:
        {
            using duskaudio::DeEsserDSP;
            const float gate = dsp.gateAmount();
            if (gate <= 0.0f || values[kParamBypass].load(std::memory_order_relaxed) >= 0.5f)
                return 0.0f;
            duskaudio::deesser::MainPathSettings m;
            m.essFreqHz  = values[kParamEssFreq].load(std::memory_order_relaxed);
            m.hiFreqHz   = values[kParamHiFreq].load(std::memory_order_relaxed);
            m.essDepthDb = values[kParamEssDepth].load(std::memory_order_relaxed);
            m.hiCutDb    = values[kParamHiEnabled].load(std::memory_order_relaxed) >= 0.5f
                               ? values[kParamHiDepth].load(std::memory_order_relaxed) : 0.0f;
            float db = 0.0f;
            if (index == kParamHiReduction)
                db = DeEsserDSP::hiReductionDb(m, gate);
            else
            {
                const double rate = getSampleRate() * DeEsserDSP::processingFactorFor(getSampleRate());
                duskaudio::BiquadCoeffsDouble sections[duskaudio::deesser::kMainSections];
                DeEsserDSP::designMainPath(m, rate, sections);
                db = DeEsserDSP::essReductionDb(sections, m, rate, gate);
            }
            return std::clamp(db, kDeParams[index].min, kDeParams[index].max);
        }
        default:
            return index < kParamCount ? values[index].load(std::memory_order_relaxed) : 0.0f;
        }
    }

    // Every engine setter is an atomic store, so this is safe from whichever
    // thread the host uses.
    void setParameterValue(uint32_t index, float value) override
    {
        if (index >= kParamCount || deIsOutputParam(index) || !std::isfinite(value))
            return;
        value = deNormalizeParamValue(index, value);
        values[index].store(value, std::memory_order_relaxed);
        switch (index)
        {
        case kParamThreshold: dsp.setThresholdDb(value);       break;
        case kParamEssDepth:  dsp.setEssDepthDb(value);        break;
        case kParamEssFreq:   dsp.setEssFreqHz(value);         break;
        case kParamHiEnabled: dsp.setHiEnabled(value >= 0.5f); break;
        case kParamHiDepth:   dsp.setHiDepthDb(value);         break;
        case kParamHiFreq:    dsp.setHiFreqHz(value);          break;
        case kParamAttack:    dsp.setAttackMs(value);          break;
        case kParamListenEss: dsp.setListenEss(value >= 0.5f); break;
        case kParamListenHi:  dsp.setListenHi(value >= 0.5f);  break;
        case kParamBypass:    dsp.setBypass(value >= 0.5f);    break;
        default: break;
        }
    }

    //--- programs --------------------------------------------------------------
    void initProgramName(uint32_t index, String& programName) override
    {
        if (index < (uint32_t)kDeNumFactoryPresets)
            programName = kDeFactoryPresetNames[index];
    }

    // "Default": every setting at its default. The listen switches and the host
    // bypass are not preset content and are left alone.
    void loadProgram(uint32_t index) override
    {
        if (index >= (uint32_t)kDeNumFactoryPresets)
            return;
        for (uint32_t i = 0; i < kParamCount; ++i)
            if (deIsPresetParam(i))
                setParameterValue(i, kDeParams[i].def);
    }

    //--- lifecycle ---------------------------------------------------------------
    void activate() override
    {
        dsp.prepare(getSampleRate());
        updateLatency();
    }

    void deactivate() override { dsp.reset(); }

    // Host reset (CLAP on the audio thread between two process calls, AU while
    // render is held off): clears the filters, envelopes and oversampler in
    // place and puts every glide on its target, so the next block runs as after
    // activate(). Realtime-safe: DeEsserDSP::reset() zeroes state and redesigns
    // the filters, without allocating or locking.
    void reset() override { dsp.reset(); }

    void sampleRateChanged(double newSampleRate) override
    {
        dsp.prepare(newSampleRate);
        // No updateLatency() here: setLatency() is only valid in the constructor,
        // activate() and run() (DAF contract), and this fires while deactivated.
        // The host reactivates after a rate change; activate() refreshes it.
    }

    void ioChanged(uint16_t numInputs, uint16_t numOutputs) override
    {
        // DAF_PLUGIN_EXTRA_IO permits only matched mono or stereo layouts, and
        // DAF calls this while deactivated.
        activeChannels = (numInputs == 1 && numOutputs == 1) ? 1 : 2;
    }

    //--- audio -------------------------------------------------------------------
    void run(const float** inputs, float** outputs, uint32_t frames) override
    {
        dsp.processBlock(inputs, outputs, activeChannels, (int)frames);
    }

private:
    // The engine keeps its own copy of every control in atomics, so a freshly
    // prepared engine needs nothing replayed; this seeds it once at construction.
    void pushAllParams()
    {
        for (uint32_t i = 0; i < kParamCount; ++i)
            if (!deIsOutputParam(i))
                setParameterValue(i, values[i].load(std::memory_order_relaxed));
    }

    void updateLatency()
    {
        const uint32_t latency = (uint32_t)dsp.getLatencySamples();
        if (latency != lastLatency)
        {
            setLatency(latency);
            lastLatency = latency;
        }
    }

    duskaudio::DeEsserDSP dsp;
    int activeChannels = DAF_PLUGIN_NUM_INPUTS;
    // Written by setParameterValue() on whichever thread the host writes from
    // and read by getParameterValue() from any thread, so each entry is atomic.
    std::atomic<float> values[kParamCount] = {};
    static_assert(std::atomic<float>::is_always_lock_free,
                  "parameter values are written on the audio thread");
    uint32_t lastLatency = 0xffffffffu;

    DAF_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(DeEsserPlugin)
};

Plugin* createPlugin()
{
    return new DeEsserPlugin();
}

END_NAMESPACE_DAF

// Same-process UI accessor (see DeEsserAccess.hpp).
const duskaudio::DeEsserDSP* deEsserGetDSP(void* const pluginInstancePointer) noexcept
{
    auto* const plugin = static_cast<DAF_NAMESPACE::DeEsserPlugin*>(pluginInstancePointer);
    return plugin != nullptr ? plugin->dspForUI() : nullptr;
}
