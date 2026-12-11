// Copyright (C) 2026 Dusk Audio - GNU GPL v3.0 or later (see repository LICENSE).
// Third-party components in the built plugins (DAF - ISC; Dear ImGui - MIT; and
// others) are attributed in plugins/shared-daf/THIRD_PARTY_LICENSES.md.
//
// DeEsserParams.hpp - host parameter ids and the one table (symbol / range /
// default) shared by initParameter, the UI mirror and the user preset files.
// Every control reaches the host in its physical unit (dB, Hz, ms) with a
// linear range; the frequency and ATTACK tapers live in the editor only.

#pragma once

#include "DeEsserDSP.hpp"

#include <cstdint>

enum DeEsserParamId
{
    kParamThreshold = 0,   // dBFS the sibilance band must exceed
    kParamEssDepth,        // dB cut of the band from ESS FREQ to HI FREQ
    kParamEssFreq,         // Hz, bottom of the sibilance band
    kParamHiEnabled,       // the band above HI FREQ is cut as well
    kParamHiDepth,         // dB cut above HI FREQ
    kParamHiFreq,          // Hz, top of the sibilance band
    kParamAttack,          // ms, the gate's time constant (both ways)
    kParamListenEss,       // monitor the sibilance band
    kParamListenHi,        // monitor the band above HI FREQ
    kParamBypass,          // host-designated bypass
    kParamInLevel,         // output parameter: input peak, dBFS
    kParamOutLevel,        // output parameter: output peak, dBFS
    kParamEssReduction,    // output parameter: cut in the sibilance band, dB
    kParamHiReduction,     // output parameter: cut above HI FREQ, dB
    kParamCount
};

// These indices are the saved-session ABI from the first release on. Append
// new parameters after kParamHiReduction; never reorder.
static_assert(kParamThreshold == 0 && kParamBypass == 9 && kParamHiReduction == 13 && kParamCount == 14,
              "De-Esser parameter layout is append-only");

struct DeParam
{
    enum Kind { kFloat, kBool, kBypass, kOutput };
    const char* id;      // DAF symbol and user-preset file key
    const char* name;
    const char* unit;
    float min, max, def;
    Kind kind;
};

static constexpr DeParam kDeParams[kParamCount] =
{
    { "threshold",     "Threshold",     "dB", duskaudio::deesser::kThresholdMinDb, duskaudio::deesser::kThresholdMaxDb, duskaudio::deesser::kThresholdDefaultDb, DeParam::kFloat },
    { "ess_depth",     "Ess Depth",     "dB", duskaudio::deesser::kDepthMinDb,     duskaudio::deesser::kDepthMaxDb,     duskaudio::deesser::kEssDepthDefaultDb,  DeParam::kFloat },
    { "ess_freq",      "Ess Frequency", "Hz", duskaudio::deesser::kEssFreqMinHz,   duskaudio::deesser::kEssFreqMaxHz,   duskaudio::deesser::kEssFreqDefaultHz,   DeParam::kFloat },
    { "hi_enabled",    "Hi Band",       "",   0.0f, 1.0f, 1.0f, DeParam::kBool },
    { "hi_depth",      "Hi Depth",      "dB", duskaudio::deesser::kDepthMinDb,     duskaudio::deesser::kDepthMaxDb,     duskaudio::deesser::kHiDepthDefaultDb,   DeParam::kFloat },
    { "hi_freq",       "Hi Frequency",  "Hz", duskaudio::deesser::kHiFreqMinHz,    duskaudio::deesser::kHiFreqMaxHz,    duskaudio::deesser::kHiFreqDefaultHz,    DeParam::kFloat },
    { "attack",        "Attack",        "ms", duskaudio::deesser::kAttackMinMs,    duskaudio::deesser::kAttackMaxMs,    duskaudio::deesser::kAttackDefaultMs,    DeParam::kFloat },
    { "listen_ess",    "Listen Ess",    "",   0.0f, 1.0f, 0.0f, DeParam::kBool },
    { "listen_hi",     "Listen Hi",     "",   0.0f, 1.0f, 0.0f, DeParam::kBool },
    { "bypass",        "Bypass",        "",   0.0f, 1.0f, 0.0f, DeParam::kBypass },
    { "in_level",      "Input Level",   "dB", -120.0f, 6.0f, -120.0f, DeParam::kOutput },
    { "out_level",     "Output Level",  "dB", -120.0f, 6.0f, -120.0f, DeParam::kOutput },
    { "ess_reduction", "Ess Reduction", "dB", 0.0f, duskaudio::deesser::kDepthMaxDb, 0.0f, DeParam::kOutput },
    { "hi_reduction",  "Hi Reduction",  "dB", 0.0f, duskaudio::deesser::kDepthMaxDb, 0.0f, DeParam::kOutput },
};

// What a preset (factory or user) carries: the sound-shaping controls. The
// listen switches are monitoring, and bypass and the meters are not settings.
inline bool deIsPresetParam(uint32_t index) noexcept
{
    return index < (uint32_t)kParamCount && kDeParams[index].kind != DeParam::kOutput
        && index != kParamListenEss && index != kParamListenHi && index != kParamBypass;
}

inline bool deIsOutputParam(uint32_t index) noexcept
{
    return index < (uint32_t)kParamCount && kDeParams[index].kind == DeParam::kOutput;
}

// Clamp + quantise exactly as the plugin applies the value, so the UI cache can
// never disagree with what the DSP acts on.
inline float deNormalizeParamValue(uint32_t index, float v) noexcept
{
    if (index >= (uint32_t)kParamCount) return v;
    const DeParam& p = kDeParams[index];
    v = v < p.min ? p.min : (v > p.max ? p.max : v);
    switch (p.kind)
    {
    case DeParam::kBool:
    case DeParam::kBypass:
        return v >= 0.5f ? 1.0f : 0.0f;
    default:
        return v;
    }
}

static constexpr const char* kDeFactoryPresetNames[] = { "Default" };
static constexpr int kDeNumFactoryPresets = 1;
