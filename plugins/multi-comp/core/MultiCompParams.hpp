// Copyright (C) 2026 Dusk Audio , GNU GPL v3.0 or later (see repository LICENSE).
// Framework-free parameter and enum definitions for Multi-Comp.
#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>

#include "MultiCompVcaLaw.hpp"
#include "../../shared-daf/dsp/DuskFilters.hpp"

namespace duskaudio
{

// FET is FET BLACK and FetBlue FET BLUE (until 2026-10-27 mode 4 was a generic Studio FET); the host labels are in
// daf-plugin/MultiCompParams.hpp kModes.
enum class MultiCompMode : int { Opto = 0, FET, VCA, Bus, FetBlue, StudioVCA, Digital, Multiband };
enum class DistortionType : int { Off = 0, Soft, Hard, Clip };

constexpr int kMultiCompModes = 8;

// Whether True Peak acts in a mode. It reads the key between the host's samples ahead of a detector that sees only
// those: any external key, and the track in Opto, VCA and Digital. The FETs, Bus and Studio VCA detect the track
// inside their own loops, and Multiband detects each band of its split, where the reading of the whole key, with its
// steps, would open the bands above it.
constexpr bool truePeakApplies(MultiCompMode mode, bool externalKey) noexcept
{
    return mode != MultiCompMode::Multiband
        && (externalKey || mode == MultiCompMode::Opto || mode == MultiCompMode::VCA || mode == MultiCompMode::Digital);
}
constexpr int kMultiCompBands = 4;

inline float clampFinite(float value, float lo, float hi, float fallback) noexcept
{
    return std::isfinite(value) ? std::clamp(value, lo, hi) : fallback;
}

// The FET Attack control's legacy plain domain (ms) and skew; daf-plugin's fet_attack descriptor carries them.
inline constexpr float kFetAttackMinMs = 0.02f, kFetAttackMaxMs = 80.0f, kFetAttackSkew = 0.3f;

// The FET Attack knob's position (0 at the counter-clockwise stop to 1) from its plain value: the descriptor's skew
// inverted, so the saved-state and automation domain stay as they were. The one law the DSP and the face both read.
inline float fetAttackPositionFromMilliseconds(float milliseconds) noexcept
{
    const float proportion = std::clamp(
        (milliseconds - kFetAttackMinMs) / (kFetAttackMaxMs - kFetAttackMinMs), 0.0f, 1.0f);
    return std::pow(proportion, kFetAttackSkew);
}

// FET BLUE's SLO detent: the first half per cent of Attack's travel. The reference puts out the stop's own signal, bit for
// bit, up to .0045 of the travel and the pot's from .005 on.
inline constexpr float kFetBlueSloEnd = 0.005f;
inline bool fetBlueAttackAtSlo(float position) noexcept { return position < kFetBlueSloEnd; }

// The FET Release control's legacy plain domain: milliseconds in name only. Its minimum is the knob's slow,
// counter-clockwise stop and its maximum the fast one, the reverse of a time.
inline constexpr float kFetReleaseMinMs = 50.0f, kFetReleaseMaxMs = 1100.0f;

// The FET Release knob's position (0 at the slow stop to 1 at the fast one) from its plain value. The one law the DSP
// and the factory presets read; the face's dial reads 1 + 6 * position, as for Attack.
inline float fetReleasePositionFromMilliseconds(float milliseconds) noexcept
{
    return std::clamp((milliseconds - kFetReleaseMinMs) / (kFetReleaseMaxMs - kFetReleaseMinMs), 0.0f, 1.0f);
}

struct OptoGainPoint
{
    float knob;
    float gainDb;
};

// Native reference opto leveler Gain, 2026-09-16: 23 nodes at .958333 + 4.458333*k,
// 0.1 dB values. linear-path-20260916/opto-gain-taper-nodes-solved.json and
// make_opto_linear_core.py: 65 captures fit within .0008 dB; rendered residual
// rounds to .002 dB. Node 0 is silent; store nodes 1..22, mute through node 1.
inline constexpr float kOptoGainSilentKnobMax = 5.416667f;
inline constexpr float kOptoGainMuteDb = -462.5f;
// Unity is 23.25 + (.1 / 2.8) * 4.458333333, rounded as in the lab core.
inline constexpr float kOptoGainUnityKnob = 23.409226f;
inline constexpr std::array<OptoGainPoint, 22> kOptoGainTaper{{
    {5.416667f, -462.5f},
    {9.875000f, -22.3f},
    {14.333333f, -9.6f},
    {18.791667f, -4.1f},
    {23.250000f, -0.1f},
    {27.708333f, 2.7f},
    {32.166667f, 5.6f},
    {36.625000f, 9.1f},
    {41.083333f, 11.1f},
    {45.541667f, 12.7f},
    {50.000000f, 14.5f},
    {54.458333f, 16.6f},
    {58.916667f, 18.4f},
    {63.375000f, 20.1f},
    {67.833333f, 24.8f},
    {72.291667f, 28.6f},
    {76.750000f, 31.3f},
    {81.208333f, 34.0f},
    {85.666667f, 36.2f},
    {90.125000f, 37.3f},
    {94.583333f, 37.7f},
    {99.041667f, 37.7f}
}};

// Interpolate in dB; the native +37.7 dB plateau begins at knob 94.583333.
// The inverse below uses this same table so factory presets keep their dB gain.
inline float optoKnobToGainDb(float knob) noexcept
{
    const float clamped = clampFinite(knob, 0.0f, 100.0f, kOptoGainUnityKnob);
    if (clamped <= kOptoGainSilentKnobMax) return kOptoGainMuteDb;
    for (size_t upper = 1; upper < kOptoGainTaper.size(); ++upper)
    {
        if (clamped > kOptoGainTaper[upper].knob) continue;
        const auto& lo = kOptoGainTaper[upper - 1];
        const auto& hi = kOptoGainTaper[upper];
        const float fraction = (clamped - lo.knob) / (hi.knob - lo.knob);
        return lo.gainDb + fraction * (hi.gainDb - lo.gainDb);
    }
    return kOptoGainTaper.back().gainDb;
}

inline float optoKnobToLinearGain(float knob) noexcept
{
    if (clampFinite(knob, 0.0f, 100.0f, kOptoGainUnityKnob)
        <= kOptoGainSilentKnobMax)
        return 0.0f;
    return decibelsToGain(optoKnobToGainDb(knob));
}

inline float optoGainDbToKnob(float db) noexcept
{
    const float clamped = clampFinite(db, kOptoGainMuteDb,
        kOptoGainTaper.back().gainDb, 0.0f);
    if (clamped <= kOptoGainMuteDb) return 0.0f;
    for (size_t upper = 1; upper < kOptoGainTaper.size(); ++upper)
    {
        if (clamped > kOptoGainTaper[upper].gainDb) continue;
        const auto& lo = kOptoGainTaper[upper - 1];
        const auto& hi = kOptoGainTaper[upper];
        const float range = hi.gainDb - lo.gainDb;
        if (range <= 0.0f) return hi.knob;
        const float fraction = (clamped - lo.gainDb) / range;
        return lo.knob + fraction * (hi.knob - lo.knob);
    }
    return 100.0f;
}

class LinearRamp
{
public:
    void prepare(double sampleRate, float seconds) noexcept
    {
        steps = std::max(1, static_cast<int>(seconds * sampleRate));
        countdown = 0;
        current = target;
    }
    void snap(float value) noexcept { current = target = value; countdown = 0; }
    void setTarget(float value) noexcept
    {
        if (value == target) return;
        target = value;
        countdown = steps;
        increment = (target - current) / static_cast<float>(steps);
    }
    float next() noexcept
    {
        if (countdown <= 0) return target;
        current += increment;
        if (--countdown == 0) current = target;
        return current;
    }
    float value() const noexcept { return current; }
    // At the target: next() returns it and changes nothing.
    bool arrived() const noexcept { return countdown <= 0; }

private:
    float current = 0.0f, target = 0.0f, increment = 0.0f;
    int countdown = 0, steps = 1;
};

struct MultiCompParameterState
{
    std::atomic<int> mode{0};
    std::atomic<bool> bypass{false};
    std::atomic<float> stereoLink{100.0f};
    std::atomic<float> mix{100.0f};
    std::atomic<float> sidechainHP{0.0f};
    std::atomic<int> envelopeCurve{0};
    std::atomic<bool> globalSidechainListen{false};
    std::atomic<float> mbMix{100.0f}, mbOutput{0.0f};
    std::atomic<bool> noiseEnable{false};
    std::atomic<int> saturationMode{0};
    std::atomic<float> scLowFreq{100.0f}, scLowGain{0.0f}, scHighFreq{8000.0f}, scHighGain{0.0f};
    std::atomic<int> stereoLinkMode{0};
    std::atomic<bool> truePeakEnable{false};
    std::atomic<int> truePeakQuality{0};
    std::atomic<bool> externalSidechain{false};
    std::atomic<bool> autoMakeup{false};
    std::atomic<int> distortion{0};
    std::atomic<float> distortionAmount{50.0f};
    std::atomic<int> oversampling{1}; // 0=off, 1=2x, 2=4x
    std::atomic<float> globalLookahead{0.0f};

    std::atomic<float> optoPeakReduction{0.0f}, optoGain{kOptoGainUnityKnob};
    std::atomic<bool> optoLimit{false};

    std::atomic<float> fetInput{0.0f}, fetOutput{0.0f}, fetAttack{0.2f}, fetRelease{400.0f};
    std::atomic<int> fetRatio{0}, fetCurve{0};
    std::atomic<float> fetTransient{0.0f}, fetThreshold{-10.0f};
    // FET BLUE shares Input, Output, Attack and Release with FET BLACK and has its own Ratio (FetBlueVoice positions,
    // 1 = 2:1, the reference's default), side-chain filter and Headroom (4..28 dB in 4 dB steps; 3 = 16 dB).
    std::atomic<int> fetBlueRatio{1};
    std::atomic<bool> fetBlueScFilter{false};
    std::atomic<int> fetBlueHeadroom{3};

    // vcaRatio retains its core identifier; its value is the measured
    // compression knob position, shared with the host parameter descriptor.
    std::atomic<float> vcaThreshold{vcaLaw::kThresholdDefaultDb},
        vcaRatio{vcaLaw::kCompressDefaultPosition}, vcaAttack{1.0f},
        vcaRelease{100.0f}, vcaOutput{0.0f};
    std::atomic<bool> vcaOverEasy{false}, vcaClassicDetector{false};

    std::atomic<float> busThreshold{0.0f}, busMakeup{0.0f}, busMix{100.0f};
    std::atomic<int> busRatio{0}, busAttack{2}, busRelease{1};
    std::atomic<int> busHeadroom{3};
    std::atomic<float> busFadeRate{24.8f};
    std::atomic<bool> busFade{false};

    std::atomic<float> studioVcaThreshold{-10.0f}, studioVcaRatio{1.5f}, studioVcaAttack{7.2305f}, studioVcaRelease{1000.0f}, studioVcaOutput{0.0f};
    std::atomic<float> studioVcaInput{0.0f};
    std::atomic<bool> studioVcaAutoRelease{true};

    std::atomic<float> digitalThreshold{-20.0f}, digitalRatio{4.0f}, digitalKnee{6.0f}, digitalAttack{10.0f}, digitalRelease{100.0f}, digitalLookahead{0.0f}, digitalMix{100.0f}, digitalOutput{0.0f};
    std::atomic<bool> digitalAdaptive{false};

    std::atomic<float> crossover1{200.0f}, crossover2{2000.0f}, crossover3{8000.0f};
    std::array<std::atomic<float>, kMultiCompBands> mbThreshold{{-20.0f, -20.0f, -20.0f, -20.0f}};
    std::array<std::atomic<float>, kMultiCompBands> mbRatio{{4.0f, 4.0f, 4.0f, 4.0f}};
    std::array<std::atomic<float>, kMultiCompBands> mbAttack{{10.0f, 10.0f, 10.0f, 10.0f}};
    std::array<std::atomic<float>, kMultiCompBands> mbRelease{{100.0f, 100.0f, 100.0f, 100.0f}};
    std::array<std::atomic<float>, kMultiCompBands> mbMakeup{{0.0f, 0.0f, 0.0f, 0.0f}};
    std::array<std::atomic<bool>, kMultiCompBands> mbBypass{{false, false, false, false}};
    std::array<std::atomic<bool>, kMultiCompBands> mbSolo{{false, false, false, false}};
    std::array<std::atomic<bool>, kMultiCompBands> mbEnabled{{true, true, true, true}};
};

} // namespace duskaudio
