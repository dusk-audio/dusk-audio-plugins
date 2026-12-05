// Copyright (C) 2026 Dusk Audio — GNU GPL v3.0 or later (see repository LICENSE).
//
// TapeMachineDSP.cpp — orchestration layer (port of PluginProcessor.cpp's
// prepareToPlay / processBlock / updateFilters). See TapeMachineDSP.hpp.

#include "TapeMachineDSP.hpp"

#include <cstring>
#include <iterator>

namespace duskaudio
{

//==============================================================================
// Tunable smoothing time-constants (exponential one-pole SmoothedValue replaces
// juce::SmoothedValue<Linear>). Chosen to settle in a similar time to the JUCE
// linear ramps (~3*tau ≈ ramp length); the ramp shape differs, the settle time does not.
//==============================================================================
static constexpr float kGainTau  = 0.0067f; // ~20 ms settle (juce::dsp::Gain 20 ms ramp)
static constexpr float kSatTau   = 0.05f;   // ~150 ms settle (smoothedSaturation 150 ms)
static constexpr float kParamTau = 0.0067f; // ~20 ms settle (wow / flutter / noise 20 ms)
// A preset-sized change starts from a clean state (see processBlock).
static constexpr float kCleanGainHoldSec  = 0.1f;   // minimum time between gain-triggered clean starts
static constexpr float kCleanSettleSec    = 0.05f;  // what arrives this soon after is part of the change,
static constexpr int   kCleanSettleRestarts = 2;    // ...at most this many times (a preset over three blocks)
static constexpr float kCleanFadeSec      = 0.002f; // the input comes back in over this long
static constexpr float kCleanTailSec      = 0.001f; // what was playing runs out with this tau
// A landing (landOutput) goes at this rate, however much there is to take back: 12 dB in a
// millisecond. See landOutput for where the figure comes from.
static constexpr float kLandDbPerSec = 12000.0f;

//==============================================================================
// Signal-level FR compensation (Phase B). The tape core's FR drifts with record
// flux (level+inGain+cal+bias): deep LF thickens above the -12 dBFS reference (the
// LF-cut terms below), and the shaper compresses HF. kRampPow shapes the -12..0 dBFS
// window (gamma so -6 dBFS lands near 40% of full). Zero at/below -12 dBFS flux, so
// the shelves are neutral at the -12 preset-validation anchor by construction.
//
// BRIGHTNESS FIX (2026-07-12): the HF-restore gains were originally fit to the
// private calibration analysis SINGLE-TONE delta surface (HF ~+5 dB @8-15k @0 dBFS). That target was an
// artifact: a lone loud HF *tone* self-compresses in the shaper (~5 dB @0 dBFS) and the
// shelf restored it -> good single-tone match. But on BROADBAND program the HF partials
// ride LOW on dominant LF/mid energy, are NOT self-compressed, yet this shelf (keyed on
// the loud broadband peak) still boosted them -> the audible +2.8..+4.3 dB rising
// 10-16k tilt on loud sustained material (falsified by the control: forcing these to 0
// collapsed the tilt to <=0.6 dB, and the "dull drums" the shelf supposedly fixed were
// not dull without it). private calibration analysis measured the TRUE broadband HF loss vs reference:
// FLAT and tiny across all levels -- Swiss ~+0.4 dB (already slightly bright -> no
// restore), American ~-0.5..-0.9 dB (slightly dark -> a small level-keyed lift).
// Swiss set to 0; Classic to a small value (a broad 6k high-shelf can't flatten the
// residual S-tilt fully -- 2.50 minimises the worst band while keeping the top octave
// safe). See private comparison harness memory (brightness campaign) for the full tables.
static constexpr float kRampPow        = 1.30f;  // flux->factor gamma over the -12..0 window
static constexpr float kLevelHfSwiss   = 0.00f;  // Swiss  level-keyed HF restore (broadband HF loss ~0)
static constexpr float kLevelHfAmerican = 2.50f;  // American level-keyed HF restore (small; Classic runs ~0.5 dB dark)
static constexpr float kLevelLfSwiss   = 2.90f;  // Swiss  LF-cut peak dB at full flux (@32 Hz Q1.4)
static constexpr float kLevelLfAmerican = 5.60f;  // American LF-cut peak dB at full flux (@30 Hz Q1.6)

// Below-anchor decay of the KNOB-keyed driveHfComp (the "crest sizzle" fix). The static
// driveHfComp restores the HF the shaper compresses AT the -12 dBFS operating flux, but it
// is CONSTANT with signal level: below the anchor the shaper stops compressing HF (linear
// regime) yet the static restore stays fully bright, so on quiet passages / the tail of a
// drum hit mine reads +3-4 dB brighter @8-15k than the reference (whose record brightness FADES,
// and actually DARKENS the HF, as flux drops below -12). This multiplies driveHfCompDb by a
// signal-flux-keyed factor that is EXACTLY 1.0 at/above the anchor (neutrality: every preset
// FR fit was validated at the -12 dBFS gate, and driveHfComp is ~0 for all reference/Classic/
// low-drive presets, so those are untouched either way) and decays below it, crossing 0 into
// a small negative floor so the shelf actively CUTS HF at low flux to follow the reference's
// measured low-level darkening. Fit to the private calibration analysis below-anchor drift on Drum Bus + Old
// Tape (both Swiss, drift ~+2.8/-6, +3.6/-12, +3.9/-18 dB below anchor @10k). tau in dB.
static constexpr float kDriveDecayDepth = 1.75f; // floor depth: factor -> (1-depth) as flux drops far below anchor
static constexpr float kDriveDecayTau   = 5.0f;  // dB below anchor for the decay's e-fold

// Calibration trim in dB, indexed by the Calibration choice (matches the reference
// Cal Level labels +3/+6/+7.5/+9). Was a uniform pCalibration*3; the +7.5 rung
// breaks the arithmetic progression, so it is a table now.
static inline float calibrationDbFromIndex (int idx) noexcept
{
    static constexpr float kCalDb[4] = { 3.0f, 6.0f, 7.5f, 9.0f };
    return kCalDb[idx < 0 ? 0 : (idx > 3 ? 3 : idx)];
}

// Auto-Cal optimal bias from tape type + speed (the calibrated operating point). Shared by
// the prepare() snap and the per-block processBlock target so both start from the same value
// (snapping to a fixed 0.5 mismatched the real target and ramped on the first block).
static inline float autoCalBiasFromTypeSpeed (TapeCore::TapeType type, TapeCore::TapeSpeed speed) noexcept
{
    float optimalBias = 0.5f;
    switch (type)
    {
        case TapeCore::FormulaClassic: optimalBias = 0.50f; break;
        case TapeCore::FormulaHighOutput: optimalBias = 0.55f; break;
        case TapeCore::FormulaModern: optimalBias = 0.54f; break;
        case TapeCore::FormulaVintage: optimalBias = 0.45f; break;
    }
    switch (speed)
    {
        case TapeCore::Speed_7_5_IPS:  optimalBias *= 1.05f; break;
        case TapeCore::Speed_15_IPS: break;
        case TapeCore::Speed_30_IPS:   optimalBias *= 0.95f; break;
        case TapeCore::Speed_3_75_IPS: optimalBias *= 1.08f; break;
    }
    return std::clamp (optimalBias, 0.0f, 1.0f);
}


//==============================================================================
void TapeMachineDSP::prepare (double sampleRate, int maxBlockSize, Transitions mode)
{
    if (! std::isfinite (sampleRate) || sampleRate <= 0.0) sampleRate = 44100.0;
    if (maxBlockSize <= 0) maxBlockSize = 512;

    baseSampleRate = sampleRate;
    maxBlock       = maxBlockSize;
    maxOsRate      = baseSampleRate * 4.0;

    // Scratch buffers (allocated here; never on the audio thread).
    inGainArr.assign  (static_cast<size_t> (maxBlock), 0.0f);
    const size_t osCap = static_cast<size_t> (maxBlock) * 4u;
    playbackGainArr.assign (osCap, 1.0f);
    biasArr.assign      (osCap, 0.0f);
    wowFlutArr.assign   (osCap, 0.0f);
    noiseArr.assign     (osCap, 0.0f);
    sharedModArr.assign (osCap, 0.0f);
    outGainArr.assign   (osCap, 0.0f);

    cleanStartOnInputDrop = mode == Transitions::Standalone;
    monitorRamp.clear();
    if (mode == Transitions::Switcher)
    {
        constexpr double kMonitorFadeSec = 0.045;
        const int length = std::max (1, static_cast<int> (kMonitorFadeSec * sampleRate * factorFromChoice (0)));
        monitorRamp.resize (static_cast<size_t> (length) + 1);
        for (int i = 0; i <= length; ++i)
            monitorRamp[static_cast<size_t> (i)] = static_cast<float> (0.5 - 0.5 * std::cos (3.14159265358979323846 * i / length));
    }

    restart();
}

// The state prepare() leaves, for the settings as they stand now, without allocating: the
// path empty, every smoother at its target, the generators at their seeds. A render after
// restart() is the render of an instance prepared afresh with these settings, bit for bit.
// It is what a path that has been idle is given before it is switched to. Rate and block
// size are those of the last prepare(), and there must have been one: the delay lines were
// sized there and are only cleared here (WowFlutterProcessor::prepare keeps its buffer when
// the size is unchanged; on an instance never prepared it would allocate it).
void TapeMachineDSP::restart() noexcept
{
    monitor = {};
    currentFactor = factorFromChoice (pOversampling.load (std::memory_order_relaxed));
    currentOsRate = baseSampleRate * static_cast<double> (currentFactor);
    lastFactor    = currentFactor;

    // Deterministic RNG streams: distinct constant seeds per channel.
    coreL.setSeeds (1000u);
    coreR.setSeeds (2000u);
    sharedWowFlutter.setSeed (1u);

    osL.setFactor (currentFactor);
    osR.setFactor (currentFactor);
    osL.reset();
    osR.reset();

    coreL.prepare (currentOsRate, currentFactor, maxOsRate);
    coreR.prepare (currentOsRate, currentFactor, maxOsRate);
    sharedWowFlutter.prepare (currentOsRate, currentFactor, maxOsRate);

    const float hpFreq = pHighpassHz.load (std::memory_order_relaxed);
    const float lpFreq = pLowpassHz.load (std::memory_order_relaxed);
    const float lpQ    = pLpQ.load (std::memory_order_relaxed);   // preset LP resonance (0.707 = historic fixed Q)
    hpL.prepare (currentOsRate, hpFreq, 0.707f); hpL.setType (DuskSVF::Type::highpass); hpL.reset();
    hpR.prepare (currentOsRate, hpFreq, 0.707f); hpR.setType (DuskSVF::Type::highpass); hpR.reset();
    lpL.prepare (currentOsRate, lpFreq, lpQ);   lpL.setType (DuskSVF::Type::lowpass);  lpL.reset();
    lpR.prepare (currentOsRate, lpFreq, lpQ);   lpR.setType (DuskSVF::Type::lowpass);  lpR.reset();
    bypassLowpass = (lpFreq >= kLowpassOpenHz);
    lastHpFreq = hpFreq;
    lastLpFreq = lpFreq;
    lastLpQ    = lpQ;

    // Smoothers: param smoothers configured at BASE rate but advanced at the
    // oversampled rate (matches the JUCE structure). Output gain
    // is advanced at the oversampled rate so it is configured there.
    inGain.prepare  (baseSampleRate, kGainTau);
    outGain.prepare (currentOsRate,  kGainTau);
    playbackGain.prepare (currentOsRate, kGainTau);
    playbackGain.snap (dbToGain (pPlaybackTrim.load (std::memory_order_relaxed)));
    smSat.prepare     (baseSampleRate, kSatTau);
    smBias.prepare    (baseSampleRate, kSatTau);
    smWow.prepare     (baseSampleRate, kParamTau);
    smFlutter.prepare (baseSampleRate, kParamTau);
    smNoise.prepare   (baseSampleRate, kParamTau);

    // Initial (snap) values matching PluginProcessor::prepareToPlay. inGain/outGain
    // hold dB (converted per sample in processBlock — see the smoothing note there).
    const BlockSettings now = readBlockSettings();
    const float inGainDb = now.inputGainDb;
    inGain.snap  (inGainDb);
    startInGainHeard (inGainDb);
    lastInputGainDb = inGainDb;
    lastTopologyKey = now.topologyKey();
    lastSettingsPrint = settingsPrint (now);
    wasPassthrough = false;
    cleanFadeLeft = 0;
    cleanSettleLeft = 0;
    cleanSettleRestartsLeft = 0;
    cleanRunL = cleanRunR = exitRunL = exitRunR = RunOut{};
    lastOsOutL = lastOsOutR = lastOutL = lastOutR = 0.0f;
    {
        outGain.snap (isGainLinked() ? -inGainDb : outputGainDb());
        // Output is where it is asked to be, and that is no move of it: the first block reads
        // a move only when Output (or the link) moves after this. Left at the last block's (or
        // at 0 after the first prepare()), a first block with Output anywhere else read as a
        // move, and an Input move in that block as one Output had answered for, so a later
        // Output landed none of it (found by the automated review).
        lastOutTargetDb = outGainRampFrom = outGain.value();
    }
    const float initSat = std::clamp (((inGainDb + 12.0f) / 24.0f) * 100.0f, 0.0f, 100.0f);
    smSat.snap     (initSat);
    {
        const auto initType    = static_cast<TapeCore::TapeType>    (clampI (pType.load  (std::memory_order_relaxed), 0, 3));
        // The speed the core runs at, as processBlock takes it (the Swiss has no 3.75 IPS;
        // readBlockSettings). With the stored speed the snap would use the 3.75 target
        // and smBias would ramp on the first block for a Swiss+3.75 preset/automation
        // recall.
        const auto initSpeed = static_cast<TapeCore::TapeSpeed> (now.speed);
        smBias.snap    (pAutoCal.load (std::memory_order_relaxed)
                            ? autoCalBiasFromTypeSpeed (initType, initSpeed)
                            : std::clamp (pBias.load (std::memory_order_relaxed) * 0.01f, 0.0f, 1.0f));
    }
    smWow.snap     (pWow.load (std::memory_order_relaxed));
    smFlutter.snap (pFlutter.load (std::memory_order_relaxed));
    smNoise.snap   (pNoiseAmount.load (std::memory_order_relaxed) * 0.01f);

    // VU: standard ANSI C16.5 ballistics — a mean-abs (rectified) one-pole integrator.
    // tau = 300ms / ln(100) = 65.14 ms gives 99% of final deflection in 300 ms on tone
    // onset (and the same fall time), the accepted digital approximation of a VU meter.
    // Symmetric attack/release: state += (|x| - state) * alpha per sample at the base rate.
    // (Old ballistic was a peak-hold with 300 ms release, which read/responded too slowly.)
    {
        const float vuTau = 0.3f / std::log (100.0f);   // 65.14 ms
        vuBallisticAlpha = 1.0f - std::exp (-1.0f / (vuTau * static_cast<float> (baseSampleRate)));
    }
    // Clip-lamp peak hold: instant attack, 300 ms release (unchanged ballistic).
    peakDecayCoeff = std::exp (-1.0f / (0.3f * static_cast<float> (baseSampleRate)));
    cleanFadeSamples = std::max (1, static_cast<int> (kCleanFadeSec * static_cast<float> (baseSampleRate)));
    cleanGainHoldSamples = static_cast<int> (kCleanGainHoldSec * static_cast<float> (baseSampleRate));
    cleanSettleSamples = static_cast<int> (kCleanSettleSec * static_cast<float> (baseSampleRate));
    inputStandSamples = std::max (1, static_cast<int> (kStandSec * static_cast<float> (baseSampleRate)));
    inputStoodSamples = inputStandSamples;      // prepared, the levels are a setting
    {
        const float tau = std::max (1.0f, kCleanTailSec * static_cast<float> (baseSampleRate));
        exitTailDecay = std::exp (-1.0f / tau);
        exitTailSlope = RunOut::slopeFor (exitTailDecay);
    }
    sinceCleanStart = cleanGainHoldSamples;

    // Signal-level envelope detector: instant attack, ~30 ms release (base rate).
    // Fast enough to track drum transients (the level-keyed EQ must shift tone on the
    // hit, not a block later) while smoothing the |x| ripple of low tones.
    m_levelRelCoeff = std::exp (-1.0f / (0.030f * static_cast<float> (baseSampleRate)));
    m_levelEnv = 0.0f;
    // Program-band envelope LP (Phase C): 500 Hz 2-pole Butterworth per channel, base rate.
    // Corner chosen so the hottest THD step (-3 dBFS 1 kHz) reads ~-15 dBFS after the LP,
    // a >3 dB margin below the -12 anchor => progFactor floored to 0 => byte-identical THD.
    m_progLpL.setCoeffs (DBiquad::lowPass (baseSampleRate, 500.0, 0.70710678));
    m_progLpR.setCoeffs (DBiquad::lowPass (baseSampleRate, 500.0, 0.70710678));
    m_progLpL.reset(); m_progLpR.reset();
    m_progEnv = 0.0f;
    // Level-comp factor smoother: fast attack (~4 ms) so tone shifts ON a transient, slower
    // release (~30 ms) tracking the detector. Per-sample coeffs (1-exp form); the block-rate
    // update raises (1-coeff) to nSamples so the effective TC is block-size-independent.
    m_levelFactAtkCoeff = 1.0f - std::exp (-1.0f / (0.004f * static_cast<float> (baseSampleRate)));
    m_levelFactRelCoeff = 1.0f - std::exp (-1.0f / (0.030f * static_cast<float> (baseSampleRate)));
    m_levelFactorSm = 0.0f;
    m_progFactorSm = 0.0f;    // program-band factor starts neutral (bypassed until sub-500 Hz program engages)
    m_progToneMix = 0.0f;
    m_programEnergy = m_programDifferenceEnergy = 0.0;
    m_tonePrevious.fill (0.0f);
    m_driveDecaySm  = 1.0f;   // neutral (no below-anchor decay until the signal drops below -12)
    vuStateL = vuStateR = inVuStateL = inVuStateR = 0.0f;
    inPeakStateL = inPeakStateR = 0.0f;
    inputPeakUsesRawInput = false;
    outPeakStateL = outPeakStateR = 0.0f;
    vuL.store (0.0f, std::memory_order_relaxed);
    vuR.store (0.0f, std::memory_order_relaxed);
    inVuL.store (0.0f, std::memory_order_relaxed);
    inVuR.store (0.0f, std::memory_order_relaxed);
    inPeakL.store (0.0f, std::memory_order_relaxed);
    inPeakR.store (0.0f, std::memory_order_relaxed);
    outPeakL.store (0.0f, std::memory_order_relaxed);
    outPeakR.store (0.0f, std::memory_order_relaxed);
}

//==============================================================================
// Clears what the audio path remembers: tape and filter state, the interpolators and the
// wow/flutter line. With keepOutputTail (a change in running programme) the decimators keep
// their history and the last value they were fed runs out (RunOut), so the output leaves
// what it was playing instead of being cut. Without it the decimators go too: for a path
// whose memory is not what was last heard (after bypass or Thru), and for reset().
// The level followers are not the path's memory but the programme's. Across a change in
// running programme they stay (starting them over makes quiet treble overshoot by up to
// 3.6 dB). After a passthrough they hold the level of the moment it was switched on, which
// may be long gone, so they are cleared; a follower a non-finite sample got into is cleared
// too. Returns whether they were: the caller then starts them at this block's targets.
bool TapeMachineDSP::clearSignalState (bool keepOutputTail) noexcept
{
    if (keepOutputTail)
    {
        osL.resetInterpolators(); osR.resetInterpolators();
        cleanRunL.start (lastOsOutL);
        cleanRunR.start (lastOsOutR);
    }
    else
    {
        osL.reset(); osR.reset();
        cleanRunL = cleanRunR = RunOut{};
        lastOsOutL = lastOsOutR = 0.0f;
    }
    {
        const float tau = std::max (1.0f, kCleanTailSec * static_cast<float> (currentOsRate));
        cleanTailDecay = std::exp (-1.0f / tau);
        cleanTailSlope = RunOut::slopeFor (cleanTailDecay);
    }
    coreL.reset(); coreR.reset();
    // sharedWowFlutter has no dedicated reset(); re-zero its consumed state.
    if (! sharedWowFlutter.delayBuffer.empty())
        std::fill (sharedWowFlutter.delayBuffer.begin(), sharedWowFlutter.delayBuffer.end(), 0.0f);
    sharedWowFlutter.writeIndex = 0;
    sharedWowFlutter.wowRandCounter = 0;
    sharedWowFlutter.wowRandCurrent = sharedWowFlutter.wowRandTarget = 0.0f;
    sharedWowFlutter.wowPhase = 0.0;
    sharedWowFlutter.flutterPhase = 0.0;
    sharedWowFlutter.randomCurrent = 0.0f;
    sharedWowFlutter.randomCurrent2 = 0.0f;
    sharedWowFlutter.randomTarget = 0.0f;
    sharedWowFlutter.randomUpdateCounter = 0;

    hpL.reset(); hpR.reset(); lpL.reset(); lpR.reset();
    m_progLpL.reset(); m_progLpR.reset();
    const bool followersUsable = std::isfinite (m_levelEnv) && std::isfinite (m_levelFactorSm)
                                 && std::isfinite (m_progEnv) && std::isfinite (m_progFactorSm)
                                 && std::isfinite (m_progToneMix)
                                 && std::isfinite (m_programEnergy) && std::isfinite (m_programDifferenceEnergy)
                                 && std::isfinite (m_driveDecaySm);
    if (keepOutputTail && followersUsable)
        return false;
    clearLevelFollowers();
    return true;
}

void TapeMachineDSP::clearLevelFollowers() noexcept
{
    m_levelEnv = 0.0f;
    m_levelFactorSm = 0.0f;
    m_progEnv = 0.0f;
    m_progFactorSm = 0.0f;
    m_progToneMix = 0.0f;
    m_programEnergy = m_programDifferenceEnergy = 0.0;
    m_tonePrevious.fill (0.0f);
    m_driveDecaySm  = 1.0f;
}

// A first difference measures high-frequency activity without another filter.
// Normalize its energy to the input energy and to the chosen corner in Hz.
void TapeMachineDSP::followHarmonicContent (const float* const* inputs, int nCh, int nSamples,
                                            float lowBandDb, bool enabled, bool snap) noexcept
{
    if (enabled)
    {
        double energy = 0.0, differenceEnergy = 0.0;
        for (int ch = 0; ch < nCh; ++ch)
        {
            double previous = m_tonePrevious[static_cast<std::size_t> (ch)];
            for (int i = 0; i < nSamples; ++i)
            {
                const double sample = inputs[ch][i];
                const double difference = sample - previous;
                energy += sample * sample;
                differenceEnergy += difference * difference;
                previous = sample;
            }
        }
        const double attack = 1.0 - std::pow (double (1.0f - m_levelFactAtkCoeff), nSamples);
        const double frameWeight = 1.0 / (static_cast<double> (nSamples) * nCh);
        m_programEnergy += attack * (energy * frameWeight - m_programEnergy);
        m_programDifferenceEnergy += attack * (differenceEnergy * frameWeight - m_programDifferenceEnergy);

        const double derivativeScale = baseSampleRate / (kTwoPiD * 900.0);
        const double activity = m_programDifferenceEnergy * derivativeScale * derivativeScale
                              / std::max (m_programEnergy, 1.0e-20);
        float target = 0.0f;
        if (std::isfinite (activity))
        {
            const float lowTone = std::clamp (static_cast<float> ((1.0 - activity) / 0.48), 0.0f, 1.0f);
            target = lowTone * std::clamp ((lowBandDb + 45.0f) / 12.0f, 0.0f, 1.0f);
        }
        else
            m_programEnergy = m_programDifferenceEnergy = 0.0;

        if (snap)
            m_progToneMix = target;
        else
        {
            const double smoothing = target > m_progToneMix ? attack
                : 1.0 - std::pow (double (1.0f - m_levelFactRelCoeff), nSamples);
            m_progToneMix += static_cast<float> (smoothing * (target - m_progToneMix));
            if (m_progToneMix < 1.0e-6f) m_progToneMix = 0.0f;
        }
    }
    else
    {
        m_progToneMix = 0.0f;
        m_programEnergy = m_programDifferenceEnergy = 0.0;
    }
    m_tonePrevious[0] = inputs[0][nSamples - 1];
    m_tonePrevious[1] = inputs[nCh - 1][nSamples - 1];
}

void TapeMachineDSP::reset()
{
    monitor = {};
    clearSignalState (false);
    vuStateL = vuStateR = inVuStateL = inVuStateR = 0.0f;
    inPeakStateL = inPeakStateR = 0.0f;
    inputPeakUsesRawInput = false;
    const BlockSettings now = readBlockSettings();
    lastInputGainDb = now.inputGainDb;
    lastTopologyKey = now.topologyKey();
    lastSettingsPrint = settingsPrint (now);
    wasPassthrough = false;
    cleanFadeLeft = 0;
    cleanSettleLeft = 0;
    cleanSettleRestartsLeft = 0;
    pairedOutputWait = 0;
    outGainRampFrom = outGain.value();
    playbackGain.snap (dbToGain (pPlaybackTrim.load (std::memory_order_relaxed)));
    exitRunL = exitRunR = RunOut{};
    lastOutL = lastOutR = 0.0f;
    sinceCleanStart = cleanGainHoldSamples;
    outPeakStateL = outPeakStateR = 0.0f;
    vuL.store (0.0f, std::memory_order_relaxed);
    vuR.store (0.0f, std::memory_order_relaxed);
    inVuL.store (0.0f, std::memory_order_relaxed);
    inVuR.store (0.0f, std::memory_order_relaxed);
    inPeakL.store (0.0f, std::memory_order_relaxed);
    inPeakR.store (0.0f, std::memory_order_relaxed);
    outPeakL.store (0.0f, std::memory_order_relaxed);
    outPeakR.store (0.0f, std::memory_order_relaxed);
}

//==============================================================================
int TapeMachineDSP::activeLatencySamples() const noexcept
{
    // osL::latency() = global up/down FIR round trip (base-rate samples). Add the two
    // LocalAAStage nonlinearity oversamplers (soft-limit + shaper) that run INSIDE the
    // core at the OS rate: each contributes LocalAAStage::latency() surrounding-rate
    // samples, so 2*that / factor in base-rate samples. Both always run (shaper no longer
    // gated), so the reported latency is constant — no drive-dependent PDC drift.
    // And the wow and flutter line, which is in the path at its base delay whether anything
    // modulates it or not: the same on every path, since the Input path is delayed by as much.
    // And kPathDelaySec, by which the path's own filters put the programme later still.
    const float localAaBase = 2.0f * duskaudio::LocalAAStage::latency()
                            / static_cast<float> (currentFactor > 0 ? currentFactor : 1);
    return static_cast<int> (std::lround (osL.latency() + localAaBase)) + WowFlutterProcessor::kBaseDelay
         + static_cast<int> (std::lround (static_cast<double> (TapeCore::kPathDelaySec) * baseSampleRate));
}

// The history of inGain is `db` throughout, and no landing is under way. Its length is the
// delay from the input gain to the output gain in base samples: half the oversampler's round
// trip (its two filters are the same), the two stages inside the core, and the wow and
// flutter line. The ramp of Input that Output answered for goes on from the same history.
void TapeMachineDSP::fillInGainHeard (float db) noexcept
{
    const float localAaBase = 2.0f * duskaudio::LocalAAStage::latency()
                            / static_cast<float> (currentFactor > 0 ? currentFactor : 1);
    inToOutSamples = std::clamp (static_cast<int> (std::lround (0.5f * osL.latency() + localAaBase))
                                     + WowFlutterProcessor::kBaseDelay, 1, kInGainHeardMost);
    inGainHeard.fill (db);
    inGainHeardAt = 0;
    pairedOutputWait = 0;
    outLandingDb = 0.0f;
    outLandingStep = kLandDbPerSec / static_cast<float> (currentOsRate);
    answerInput (inAnswered.targetValue());
}

// And the smoothers were set to their targets (restart(), a clean start): Input is `db`,
// and there is nothing to take back.
void TapeMachineDSP::startInGainHeard (float db) noexcept
{
    fillInGainHeard (db);
    inGainFrom = inHeardThen = db;
    answerInput (db);
}

// Output answers for Input from here: for the ramp inGain is on now, aimed at `inputTarget`.
// inAnswered goes on as inGain would had Input stayed at that target, bit for bit (a copy of
// it, run on the same arithmetic), and moves once the output hears it: what is in front of
// the output gain now (inGainHeard) is what inGain was before, and goes through first.
void TapeMachineDSP::answerInput (float inputTarget) noexcept
{
    inAnswered = inGain;
    inAnswered.setTarget (inputTarget);
    inAnsweredWait = inToOutSamples - 1;
}

// What the output would hear of Input now, had Input not moved since Output answered for it.
float TapeMachineDSP::inAnsweredHeard() const noexcept
{
    return inAnsweredWait > 0 ? inGainHeard[static_cast<size_t> (inGainHeardAt)] : inAnswered.value();
}

// What Output has answered for, brought up to what the output hears now and to the Input
// that is asked for now (`inputTarget`). processBlock calls it, and so does landOutput, which
// runs before the block and so sees the Input that block will read.
// - What the output has heard of the stretch is done with: its near end moves along to what
//   the output hears, as far as the Input that was asked for then. Settled, the stretch is
//   that Input and nothing else.
// - A level of Input that has stood for kStandSec is a setting. Moved from there, Input
//   starts a new run, and what Output answers for is Input staying where it stood, not the
//   Input that Output was last set against. Counted from that Input, a level Input had been
//   moved to and left at stayed part of the move: moved back from it to the same Input, Input
//   read as not moved at all, and a landing took nothing of the move back; moved back only
//   part of the way, the level it had stood at read as heard Input to take back, and a
//   landing put it back (found in review). As at Output's move, the run starts from the
//   Input that was asked for, and the stretch from what the output hears. (Counted from what
//   the output heard, which the ramp stops short of on the side it came from, a return to
//   the level Input had stood at read as a move of that much, and whether a landing took
//   Input's way out back hung on which side that was: found in review.)
void TapeMachineDSP::followInput (float inputTarget) noexcept
{
    const float heard = inGainHeard[static_cast<size_t> (inGainHeardAt)];
    inHeardThen = inHeardThen < inGainFrom ? std::clamp (heard, inHeardThen, inGainFrom)
                                           : std::clamp (heard, inGainFrom, inHeardThen);
    if (inputTarget != inGain.targetValue() && inputStoodSamples >= inputStandSamples)
    {
        inGainFrom = inGain.targetValue();
        inHeardThen = heard;
        answerInput (inGain.targetValue());
    }
}

// A path is kept on its settings by the switcher while Input, Output and the link reach it
// as they are set (TapeMachineSwitcher::giveLevels). Unlinked, Input and Output are a pair,
// and a host may set them blocks apart: Input first, and the path is louder by the part of
// Input's ramp the output has heard by the time Output follows. Left to the output gain's
// own ramp that error would take as long as the ramp to go (20 ms; +6.3 dB at first for a
// pair of +20 / -20 dB set 4 ms apart), under the fade to the next path.
// So Output lands: the output gain is put where it and the Input the output hears add up
// to what is asked for (with the link on, where it is minus that Input). Both ramps are
// one-poles in dB with the same time constant, so from there on their sum stays there,
// whatever is left of Input's ramp. The step this takes is not made at once (a click): it
// is carried by outLandingDb and goes at kLandDbPerSec.
//
// A landing takes back and never adds. Output's last move answered for a stretch of Input:
// from what the output was hearing then to what was asked for then (inGainFrom). Its ramp
// and Input's go together over that stretch, whether the output has heard all of it yet or
// not. What the output has heard of it since is done with (followInput), so that once both
// have settled the stretch is the Input that was asked for then, and a later move of Input
// back over the same ground is a move like any other. And the stretch always holds the ramp
// of Input that Output answered for, where the output hears it now (inAnswered). Without
// it, Input moved on past that ramp and back read as heard Input to take back while the
// output was still on the side that had been answered for, and a landing stepped the way
// Input had moved, by up to 0.9 dB; and what was still in front of the output gain when
// Output moved was left out of what it answered for, and a landing took up to 1.3 dB of it
// back (both found in review). What there is to take back is what the output hears of
// Input OUTSIDE that stretch, on the side Input has been moved to since; the step is no
// larger than that, against it, and never past the sum that is asked for. Since the stretch
// holds the ramp answered for, a step is against Input's moves since Output's and never
// larger than how far they have taken what the output hears from that ramp. A level Input
// has stood at for kStandSec since is a setting, and the stretch is that level from Input's
// next move on (followInput). So an Output that arrives with no move of Input to take back
// (Output first, Input to follow) stays on its ramp, and so does a rise of Input that
// Output has answered for and the output has yet to hear, whatever is asked of Input next.
//
// The rate. Slower, the error is heard for longer: at 9.5 dB per ms a kept path reads
// 3.2 dB over a single path (Input, then the deck and Output three blocks later, the worst
// of 16 places in the programme), at 12 it reads 2.7. Faster, the move is a click on low
// programme: on an 80 Hz tone the largest jump from one sample to the next, the worst of
// 16 places, reads 13.3 dB over the tone's own at 12 dB per ms and 16.7 at 18.9, where a
// single path's clean start reads 15.8 at its worst place. (The output gain's own ramp
// reads 5.7 there. Place by place the landing's jump is the larger of the two at 2 to 5
// of the 16, by up to 4 dB: worse than no landing everywhere, and than the single path
// at some places.)
void TapeMachineDSP::landOutput() noexcept
{
    const float inTarget = pInputGainDb.load (std::memory_order_relaxed);
    followInput (inTarget);
    const float outTarget = isGainLinked() ? -inTarget : outputGainDb();
    const float heard = inGainHeard[static_cast<size_t> (inGainHeardAt)];
    const float answered = inAnsweredHeard();
    const float low  = std::min ({ inHeardThen, answered, inGainFrom });
    const float high = std::max ({ inHeardThen, answered, inGainFrom });
    const float outside = heard > high ? heard - high : heard < low ? heard - low : 0.0f;    // of what Output answered for
    const float moved = inTarget - inGainFrom;       // Input's moves since Output was last asked to move
    const float whole = outTarget + (inTarget - heard) - outGain.value();
    if (! std::isfinite (outside) || ! std::isfinite (moved) || ! std::isfinite (whole)) return;
    const float toTake = (outside > 0.0f && moved > 0.0f) || (outside < 0.0f && moved < 0.0f) ? -outside : 0.0f;
    const float step = toTake < 0.0f ? std::clamp (whole, toTake, 0.0f) : std::clamp (whole, 0.0f, toTake);
    outLandingDb -= step;
    outGain.snap (outGain.value() + step);
}

int TapeMachineDSP::latencySamples() const noexcept
{
    // A single path's bypass is a true zero-delay passthrough (processBlock copies
    // input->output with no oversampling round trip), so it reports ZERO latency: reporting
    // the active-path latency while bypassed would make a host's PDC shift the (undelayed)
    // bypassed track by the latency relative to the rest of the mix. (The plugin runs
    // TapeMachineSwitcher, whose bypass and Thru path are the input delayed by the latency,
    // as on the reference decks, and which reports processingLatencySamples() in every state.)
    if (pBypass.load (std::memory_order_relaxed))
        return 0;

    // Thru is the same true zero-delay passthrough: its branch in processBlock copies
    // input->output and returns before the oversampler ever runs. Reporting the active-path
    // latency here would make the host compensate for a delay that is not present, placing a
    // Thru'd track early by the latency against the rest of the mix.
    if (static_cast<TapeCore::SignalPath> (
            clampI (pSignalPath.load (std::memory_order_relaxed), 0, 3)) == TapeCore::Thru)
        return 0;

    return activeLatencySamples();
}

// Every setting of `a` with the same one of `b`: the one list of them.
template <class A, class B, class Fn>
void TapeMachineSettings::eachSetting (A& a, B& b, Fn&& fn) noexcept
{
    fn (a.pMachine, b.pMachine);
    fn (a.pSpeed, b.pSpeed);
    fn (a.pType, b.pType);
    fn (a.pSignalPath, b.pSignalPath);
    fn (a.pEqStandard, b.pEqStandard);
    fn (a.pCalibration, b.pCalibration);
    fn (a.pOversampling, b.pOversampling);
    fn (a.pHeadWidth, b.pHeadWidth);
    fn (a.pInputGainDb, b.pInputGainDb);
    fn (a.pSaturation, b.pSaturation);
    fn (a.pBias, b.pBias);
    fn (a.pHighpassHz, b.pHighpassHz);
    fn (a.pLowpassHz, b.pLowpassHz);
    fn (a.pNoiseAmount, b.pNoiseAmount);
    fn (a.pWow, b.pWow);
    fn (a.pFlutter, b.pFlutter);
    fn (a.pOutputGainDb, b.pOutputGainDb);
    fn (a.pReproLf, b.pReproLf);
    fn (a.pReproLmf, b.pReproLmf);
    fn (a.pReproHmf, b.pReproHmf);
    fn (a.pReproHf, b.pReproHf);
    fn (a.pReproSubBell, b.pReproSubBell);
    fn (a.pLevelHmfTrim, b.pLevelHmfTrim);
    fn (a.pLevelHfTrim, b.pLevelHfTrim);
    fn (a.pProgHmfTrim, b.pProgHmfTrim);
    fn (a.pProgHfTrim, b.pProgHfTrim);
    fn (a.pProgLfTrim, b.pProgLfTrim);
    fn (a.pPlaybackTrim, b.pPlaybackTrim);
    fn (a.pSustainPresence, b.pSustainPresence);
    fn (a.pSustainUpperMid, b.pSustainUpperMid);
    fn (a.pSustainAir, b.pSustainAir);
    fn (a.pLpQ, b.pLpQ);
    fn (a.pAutoCal, b.pAutoCal);
    fn (a.pNoiseEnabled, b.pNoiseEnabled);
    fn (a.pAutoComp, b.pAutoComp);
    fn (a.pBypass, b.pBypass);
    fn (a.pCrosstalk, b.pCrosstalk);
    fn (a.pWowFlutterOn, b.pWowFlutterOn);
    fn (a.pTransformer, b.pTransformer);
}

void TapeMachineSettings::copySettingsFrom (const TapeMachineSettings& other) noexcept
{
    eachSetting (*this, other, [] (auto& to, const auto& from) noexcept
    {
        to.store (from.load (std::memory_order_relaxed), std::memory_order_relaxed);
    });
}

bool TapeMachineSettings::sameSettingsAs (const TapeMachineSettings& other) const noexcept
{
    bool same = true;
    eachSetting (*this, other, [&same] (const auto& mine, const auto& theirs) noexcept
    {
        const auto x = mine.load (std::memory_order_relaxed), y = theirs.load (std::memory_order_relaxed);
        same = same && std::memcmp (&x, &y, sizeof (x)) == 0;
    });
    return same;
}

// The settings whose change alone makes the path burst if its state is kept. Measured on the
// 20 factory presets with nothing else changed, on a four-sine chord, peak over the louder
// of before and after: machine 26 dB, speed 23 dB, calibration 2.6 dB. Tape type (1.2 dB at
// worst), EQ standard, signal path other than Thru and head width (0.0 dB on the chord, up
// to 1 dB on a bass note alone) are not here: they switch as they always did, without a gap.
uint32_t TapeMachineDSP::BlockSettings::topologyKey() const noexcept
{
    return packTopology (machine, speed, calibration);
}

uint32_t TapeMachineSettings::topologyKey() const noexcept
{
    const int machine = clampI (pMachine.load (std::memory_order_relaxed), 0, 1);
    return packTopology (machine, effectiveSpeedIndex (machine, pSpeed.load (std::memory_order_relaxed)),
                         clampI (pCalibration.load (std::memory_order_relaxed), 0, 3));
}

bool TapeMachineSettings::isPassthrough() const noexcept
{
    return pBypass.load (std::memory_order_relaxed)
        || clampI (pSignalPath.load (std::memory_order_relaxed), 0, 3) == 3;     // TapeCore::Thru
}

void TapeMachineDSP::copyMeterStateFrom (const TapeMachineDSP& other) noexcept
{
    vuStateL = other.vuStateL; vuStateR = other.vuStateR;
    inVuStateL = other.inVuStateL; inVuStateR = other.inVuStateR;
    inPeakStateL = other.inPeakStateL; inPeakStateR = other.inPeakStateR;
    outPeakStateL = other.outPeakStateL; outPeakStateR = other.outPeakStateR;
    inputPeakUsesRawInput = other.inputPeakUsesRawInput;
    const auto copy = [] (std::atomic<float>& to, const std::atomic<float>& from) noexcept
    {
        to.store (from.load (std::memory_order_relaxed), std::memory_order_relaxed);
    };
    copy (vuL, other.vuL); copy (vuR, other.vuR); copy (inVuL, other.inVuL); copy (inVuR, other.inVuR);
    copy (inPeakL, other.inPeakL); copy (inPeakR, other.inPeakR); copy (outPeakL, other.outPeakL); copy (outPeakR, other.outPeakR);
}

// Machine, speed, calibration and signal path in range, the speed being the one the core
// runs at, and Input as stored. The one place they are read for a block: processBlock
// decides the clean start on these and runs the block on them, and prepare() and reset()
// store the Input, the key and the print of one such reading, so the first block after
// either is not a clean start.
TapeMachineDSP::BlockSettings TapeMachineDSP::readBlockSettings() const noexcept
{
    BlockSettings now;
    now.machine = clampI (pMachine.load (std::memory_order_relaxed), 0, 1);
    now.speed = effectiveSpeedIndex (now.machine, pSpeed.load (std::memory_order_relaxed));
    now.calibration = clampI (pCalibration.load (std::memory_order_relaxed), 0, 3);
    now.signalPath = clampI (pSignalPath.load (std::memory_order_relaxed), 0, 3);
    now.inputGainDb = pInputGainDb.load (std::memory_order_relaxed);
    return now;
}

// The Swiss deck has no 3.75 IPS and runs it at 15. A block's speed is this one, in the key
// and in the print too, so that choosing between the two on that deck, which changes nothing
// in the path, is not a change.
int TapeMachineSettings::effectiveSpeedIndex (int machine, int speed) noexcept
{
    speed = clampI (speed, 0, 3);
    return (machine == TapeCore::Swiss && speed == TapeCore::Speed_3_75_IPS) ? static_cast<int> (TapeCore::Speed_15_IPS)
                                                                             : speed;
}

// Everything a preset sets in the audio path, value by value: has anything moved since the
// last block? Gain Link and Output are left out: they act after the tape, and a linked and
// an unlinked instance must go through the same clean starts.
// The values themselves are kept, to the bit, and not a sum of them: in the 32-bit sum this
// used to be, two settings whose signs turn in the same block (a reproduce EQ of +3 and
// +2 dB set to -3 and -2) left the same number behind, and that part of a preset was not seen.
// Machine, speed, calibration, signal path and Input come from the block's own reading, not
// from a second load: the block runs on that reading, and a print that had already seen an
// Input set a moment later would find nothing new in the next block, when that Input takes
// effect. Everything else here is loaded for the processing only after this print.
TapeMachineDSP::SettingsPrint TapeMachineDSP::settingsPrint (const BlockSettings& now) const noexcept
{
    // Every word is written from one of these lists, and their lengths are the record's.
    const int blockChoices[] = { now.machine, now.speed, now.calibration, now.signalPath };
    const float blockValues[] = { now.inputGainDb };
    const std::atomic<int>* const choices[] = { &pType, &pEqStandard, &pHeadWidth };
    const std::atomic<float>* const values[] = { &pBias, &pHighpassHz, &pLowpassHz, &pLpQ, &pNoiseAmount, &pWow,
                                                 &pFlutter, &pReproLf, &pReproLmf, &pReproHmf, &pReproHf, &pReproSubBell,
                                                 &pLevelHmfTrim, &pLevelHfTrim, &pProgHmfTrim, &pProgHfTrim, &pProgLfTrim,
                                                 &pPlaybackTrim, &pSustainPresence, &pSustainUpperMid, &pSustainAir };
    const std::atomic<bool>* const switches[] = { &pAutoCal, &pCrosstalk, &pWowFlutterOn, &pTransformer };
    static_assert (std::size (blockChoices) + std::size (blockValues) + std::size (choices) + std::size (values)
                       + std::size (switches) == kSettingsPrintWords,
                   "a setting added to the print needs its word in SettingsPrint");

    SettingsPrint print {};
    size_t at = 0;
    const auto put = [&print, &at] (uint32_t v) noexcept { print[at++] = v; };
    const auto putFloat = [&put] (float v) noexcept
    {
        uint32_t bits;
        std::memcpy (&bits, &v, sizeof (bits));
        put (bits);
    };
    for (const int v : blockChoices)
        put (static_cast<uint32_t> (v));
    for (const float v : blockValues)
        putFloat (v);
    for (const std::atomic<int>* a : choices)
        put (static_cast<uint32_t> (a->load (std::memory_order_relaxed)));
    for (const std::atomic<float>* a : values)
        putFloat (a->load (std::memory_order_relaxed));
    for (const std::atomic<bool>* a : switches)
        put (a->load (std::memory_order_relaxed) ? 1u : 0u);
    return print;
}

//==============================================================================
void TapeMachineDSP::applyFactor (int newFactor)
{
    currentFactor = newFactor;
    currentOsRate = baseSampleRate * static_cast<double> (newFactor);

    osL.setFactor (newFactor); osR.setFactor (newFactor);
    osL.reset();               osR.reset();

    // No reallocation: wow/flutter buffers are pre-sized for the max factor.
    coreL.prepare (currentOsRate, newFactor, maxOsRate);
    coreR.prepare (currentOsRate, newFactor, maxOsRate);
    sharedWowFlutter.prepare (currentOsRate, newFactor, maxOsRate);

    const float hpFreq = pHighpassHz.load (std::memory_order_relaxed);
    const float lpFreq = pLowpassHz.load (std::memory_order_relaxed);
    const float lpQ    = pLpQ.load (std::memory_order_relaxed);
    hpL.prepare (currentOsRate, hpFreq, 0.707f); hpL.setType (DuskSVF::Type::highpass);
    hpR.prepare (currentOsRate, hpFreq, 0.707f); hpR.setType (DuskSVF::Type::highpass);
    lpL.prepare (currentOsRate, lpFreq, lpQ);   lpL.setType (DuskSVF::Type::lowpass);
    lpR.prepare (currentOsRate, lpFreq, lpQ);   lpR.setType (DuskSVF::Type::lowpass);

    outGain.prepare (currentOsRate, kGainTau);   // re-config OS-rate ramp coeff
    playbackGain.prepare (currentOsRate, kGainTau);
    fillInGainHeard (inGain.value());            // its length and the landing's rate follow the factor

    lastHpFreq = -1.0f;   // force SVF cutoff refresh below
    lastLpFreq = -1.0f;
    lastLpQ    = -1.0f;
    lastFactor = newFactor;
}

//==============================================================================
void TapeMachineDSP::processBlock (const float* const* inputs, float* const* outputs,
                                   int nCh, int nSamples) noexcept
{
    ScopedFlushDenormals denormalGuard;

    if (nSamples <= 0) return;
    nCh = clampI (nCh, 1, 2);

    // A block larger than the one prepare() sized the scratch buffers for (a host or a direct
    // caller may deliver one) is worked through in pieces of the prepared size, as the
    // switcher already does one level up. Every write below then stays inside its allocation.
    // A block that fits is untouched: the plugin's own path still takes the same one reading
    // and one clean-start decision as before, because the switcher hands it prepared-size
    // pieces already. An oversized direct call reads the settings again for each piece,
    // so a concurrent setter can take effect between pieces.
    if (nSamples > maxBlock)
    {
        for (int done = 0; done < nSamples; )
        {
            const int n = std::min (nSamples - done, maxBlock);
            const float* in[2] = { inputs[0] + done, nCh > 1 ? inputs[1] + done : inputs[0] + done };
            float* out[2] = { outputs[0] + done, nCh > 1 ? outputs[1] + done : outputs[0] + done };
            processBlock (in, out, nCh, n);
            done += n;
        }
        return;
    }

    // --- oversampling factor change (RT-safe reconfigure, no allocation) ------
    const int reqFactor = factorFromChoice (pOversampling.load (std::memory_order_relaxed));
    if (reqFactor != currentFactor)
        applyFactor (reqFactor);

    const bool hardBypass = pBypass.load (std::memory_order_relaxed);
    const bool gainLinked = pAutoComp.load (std::memory_order_relaxed);
    // Machine, speed, calibration, signal path and Input: read once, here, for the whole
    // block (the passthrough test below, the clean-start decision and the processing).
    const BlockSettings now = readBlockSettings();
    const auto signalPath = static_cast<TapeCore::SignalPath> (now.signalPath);
    const bool useRawInputPeak = hardBypass || signalPath == TapeCore::Thru;

    // A preset-sized change starts from a clean state. The tape path is full of filters, and
    // a filter that keeps its state while its coefficients jump can put out tens of dB more
    // than the programme for a tenth of a second (the worst factory preset switch: 46 dB).
    // So does the path's memory after bypass or Thru: it is the programme of the moment the
    // passthrough was switched on. Rather than catch that at the output, the state is
    // cleared where it would start:
    //   - on a change of machine, speed or calibration (the topology key): the path is
    //     cleared behind the decimators, which run out what was playing;
    //   - on the first processed block after bypass or Thru: everything is cleared, the
    //     level followers start at this block's targets like the smoothers, and what runs
    //     out is the dry signal that was playing;
    //   - on anything else a preset sets that changes within kCleanSettleSec of a topology
    //     change (and in any case in the block after it): a host may deliver a preset's parameters
    //     over two or three blocks, and the later ones belong to the same change. At most
    //     kCleanSettleRestarts times, because a parameter under automation changes on every
    //     block too, and must not hold the path empty for the whole of that time;
    //   - for standalone paths, on Input dropping by more than kLargeInputDropDb in one
    //     block, once per kCleanGainHoldSec. Input going up never overshoots; a drop of 6 dB
    //     from a factory preset's Input overshoots by 0.9 dB on a chord (more on a bass note alone, and
    //     more when it ends at a hot preset's Input), so smaller steps and upward ones are
    //     left to the smoother, as they always were. The hold keeps a fast downward sweep
    //     at a large host block from being a clean start on every block.
    // The smoothers that would otherwise ramp from the old setting into the empty path are
    // set to their targets (further down), and the input comes back in over kCleanFadeSec.
    // The decision is taken on the block's one reading (`now`, top of the block), and the
    // processing further down runs on the same values. Read a second time down there, a
    // setter on another thread could land between the two reads, and the block would run on
    // a deck this decision had not seen: one block of the new deck on the old state before
    // the clean start. (The reading is still five loads, not a snapshot, and the print loads
    // the other settings itself: a preset that lands in between is taken as a preset
    // delivered in two parts.)
    const float inputGainDb = now.inputGainDb;
    const uint32_t topologyKey = now.topologyKey();
    const SettingsPrint print = settingsPrint (now);
    const bool topologyChanged = topologyKey != lastTopologyKey;
    const bool largeInputDrop = lastInputGainDb - inputGainDb > kLargeInputDropDb;
    const bool inputDropped = cleanStartOnInputDrop && largeInputDrop && sinceCleanStart >= cleanGainHoldSamples;
    const bool laterPart = cleanSettleLeft > 0 && cleanSettleRestartsLeft > 0
                           && print != lastSettingsPrint;
    lastTopologyKey = topologyKey;
    lastSettingsPrint = print;
    lastInputGainDb = inputGainDb;
    bool cleanStart = false;
    bool followersAtTargets = false;
    if (! useRawInputPeak)
    {
        if (wasPassthrough || topologyChanged || laterPart || inputDropped)
        {
            followersAtTargets = clearSignalState (! wasPassthrough);
            if (wasPassthrough)
            {
                exitRunL.start (lastOutL);
                exitRunR.start (lastOutR);
            }
            cleanFadeLeft = cleanFadeSamples;
            cleanStart = true;
            sinceCleanStart = 0;
            // The settling time runs from the first clean start of a change and is not
            // renewed by the ones inside it. Only a topology change opens one: that is how
            // a preset starts. A lone drop of Input and the way back from a passthrough
            // are complete in one block.
            if (cleanSettleLeft <= 0 && topologyChanged)
            {
                cleanSettleLeft = std::max (cleanSettleSamples, nSamples + 1);
                cleanSettleRestartsLeft = kCleanSettleRestarts;
            }
            else if (! (wasPassthrough || topologyChanged || inputDropped))
            {
                --cleanSettleRestartsLeft;      // this one was a later part and nothing else
            }
        }
        wasPassthrough = false;
        sinceCleanStart = std::min (sinceCleanStart + nSamples, cleanGainHoldSamples);
        cleanSettleLeft = std::max (0, cleanSettleLeft - nSamples);
    }

    // Normal processing meters post-input-gain; bypass and Thru meter raw input.
    // A held value cannot cross between those reference nodes without changing meaning.
    if (useRawInputPeak != inputPeakUsesRawInput)
    {
        inPeakStateL = inPeakStateR = 0.0f;
        inputPeakUsesRawInput = useRawInputPeak;
    }

    // --- bypass: pure passthrough + sample-peak refresh -----------------------
    if (hardBypass)
    {
        monitor = {};
        wasPassthrough = true;
        cleanSettleLeft = 0;            // whatever was settling is over: the way back starts clean
        cleanSettleRestartsLeft = 0;
        for (int ch = 0; ch < nCh; ++ch)
            if (inputs[ch] != outputs[ch])
                for (int n = 0; n < nSamples; ++n) outputs[ch][n] = inputs[ch][n];
        lastOutL = inputs[0][nSamples - 1];
        lastOutR = inputs[nCh >= 2 ? 1 : 0][nSamples - 1];

        // Input and output are identical while bypassed, but retain independent states:
        // raw input starts from the rebased value while the output diagnostic keeps decaying.
        float pL = inPeakStateL, pR = inPeakStateR;
        float pkOL = outPeakStateL, pkOR = outPeakStateR;
        for (int n = 0; n < nSamples; ++n)
        {
            const float aL = std::abs (inputs[0][n]);
            pL = aL > pL ? aL : pL * peakDecayCoeff;
            pkOL = aL > pkOL ? aL : pkOL * peakDecayCoeff;
            if (nCh >= 2)
            {
                const float aR = std::abs (inputs[1][n]);
                pR = aR > pR ? aR : pR * peakDecayCoeff;
                pkOR = aR > pkOR ? aR : pkOR * peakDecayCoeff;
            }
        }
        inPeakStateL = pL; inPeakStateR = (nCh >= 2) ? pR : pL;
        inPeakL.store (inPeakStateL, std::memory_order_relaxed);
        inPeakR.store (inPeakStateR, std::memory_order_relaxed);
        outPeakStateL = pkOL; outPeakStateR = (nCh >= 2) ? pkOR : pkOL;
        outPeakL.store (outPeakStateL, std::memory_order_relaxed);
        outPeakR.store (outPeakStateR, std::memory_order_relaxed);
        return;
    }

    // Input VU is metered POST-input-trim / PRE-saturation, inside the processing
    // loops below (see item B): it reflects record/tape-drive level, not the raw
    // incoming signal. Same 0 VU reference + ANSI mean-abs ballistics as the output VU.

    // --- Thru: passthrough + VU (input == output) ----------------------------
    if (signalPath == TapeCore::Thru)
    {
        monitor = {};
        wasPassthrough = true;
        cleanSettleLeft = 0;            // whatever was settling is over: the way back starts clean
        cleanSettleRestartsLeft = 0;
        for (int ch = 0; ch < nCh; ++ch)
            if (inputs[ch] != outputs[ch])
                for (int n = 0; n < nSamples; ++n) outputs[ch][n] = inputs[ch][n];
        lastOutL = inputs[0][nSamples - 1];
        lastOutR = inputs[nCh >= 2 ? 1 : 0][nSamples - 1];

        float sL = vuStateL, sR = vuStateR;
        float pL = inPeakStateL, pR = inPeakStateR;
        float pkOL = outPeakStateL, pkOR = outPeakStateR;   // Thru: output == input
        for (int n = 0; n < nSamples; ++n)
        {
            const float aL = std::abs (inputs[0][n]);
            sL += (aL - sL) * vuBallisticAlpha;
            pL = aL > pL ? aL : pL * peakDecayCoeff;
            pkOL = aL > pkOL ? aL : pkOL * peakDecayCoeff;
            if (nCh >= 2)
            {
                const float aR = std::abs (inputs[1][n]);
                sR += (aR - sR) * vuBallisticAlpha;
                pR = aR > pR ? aR : pR * peakDecayCoeff;
                pkOR = aR > pkOR ? aR : pkOR * peakDecayCoeff;
            }
        }
        vuStateL = sL; vuStateR = (nCh >= 2) ? sR : sL;
        inPeakStateL = pL; inPeakStateR = (nCh >= 2) ? pR : pL;
        inPeakL.store (inPeakStateL, std::memory_order_relaxed);
        inPeakR.store (inPeakStateR, std::memory_order_relaxed);
        outPeakStateL = pkOL; outPeakStateR = (nCh >= 2) ? pkOR : pkOL;
        outPeakL.store (outPeakStateL, std::memory_order_relaxed);
        outPeakR.store (outPeakStateR, std::memory_order_relaxed);
        vuL.store (vuStateL, std::memory_order_relaxed);
        vuR.store (vuStateR, std::memory_order_relaxed);
        inVuStateL = vuStateL; inVuStateR = vuStateR;   // Thru: input == output
        inVuL.store (inVuStateL, std::memory_order_relaxed);
        inVuR.store (inVuStateR, std::memory_order_relaxed);
        return;
    }

    // --- tone SVF coefficient refresh (dirty) --------------------------------
    const float hpFreq = pHighpassHz.load (std::memory_order_relaxed);
    const float lpFreq = pLowpassHz.load (std::memory_order_relaxed);
    const float lpQ    = pLpQ.load (std::memory_order_relaxed);   // preset LP resonance (HP stays fixed 0.707)
    // Open means the filter's output is dropped, not that the filter stops: it is still fed the
    // programme below, so its state is current when it is moved down into the path (a move from
    // the default 20 kHz to an engaged setting used to click, #428). The switcher's input delay
    // reads the same kLowpassOpenHz.
    bypassLowpass = (lpFreq >= kLowpassOpenHz);
    if (std::abs (hpFreq - lastHpFreq) > 0.01f || std::abs (lpFreq - lastLpFreq) > 0.01f
        || std::abs (lpQ - lastLpQ) > 0.0001f)
    {
        hpL.setType (DuskSVF::Type::highpass); hpL.setCutoff (hpFreq); hpL.setResonance (0.707f);
        hpR.setType (DuskSVF::Type::highpass); hpR.setCutoff (hpFreq); hpR.setResonance (0.707f);
        lpL.setType (DuskSVF::Type::lowpass);  lpL.setCutoff (lpFreq); lpL.setResonance (lpQ);
        lpR.setType (DuskSVF::Type::lowpass);  lpR.setCutoff (lpFreq); lpR.setResonance (lpQ);
        lastHpFreq = hpFreq;
        lastLpFreq = lpFreq;
        lastLpQ    = lpQ;
    }

    // --- block-constant parameter reads --------------------------------------
    // Machine, speed and calibration as read for the clean-start decision above.
    const auto machine = static_cast<TapeCore::TapeMachine> (now.machine);
    // 3.75 IPS is an American-only speed; the Swiss model has no 3.75. It runs at
    // 15 IPS on the Swiss (readBlockSettings) so preset/automation recall of Swiss+3.75
    // stays valid (the UI hard-hides 3.75 from the Swiss's dropdown).
    const auto speed   = static_cast<TapeCore::TapeSpeed> (now.speed);
    const auto type    = static_cast<TapeCore::TapeType>    (clampI (pType.load (std::memory_order_relaxed), 0, 3));
    // AES removed (neither reference deck has it); a stale AES(2) from an old preset -> NAB.
    int eqIdx = pEqStandard.load (std::memory_order_relaxed);
    if (eqIdx < 0 || eqIdx > 1) eqIdx = 0;
    const auto eq      = static_cast<TapeCore::EQStandard>  (eqIdx);

    // American front-panel toggles (American only; ignored on the Swiss so its whole
    // path stays byte-identical regardless of the stored values). All default On = current.
    const bool isClassic     = (machine == TapeCore::American);
    const bool crosstalkOn   = pCrosstalk.load (std::memory_order_relaxed);
    const bool wfEnabled     = pWowFlutterOn.load (std::memory_order_relaxed);
    const bool transformerOn = pTransformer.load (std::memory_order_relaxed);

    const float targetOutputGainDb = gainLinked ? -inputGainDb : outputGainDb();
    const float playbackTarget = dbToGain (pPlaybackTrim.load (std::memory_order_relaxed));
    playbackGain.setTarget (playbackTarget);

    // inGain/outGain smooth in the dB DOMAIN (dbToGain applied per sample in the ramp
    // loops below), NOT linear gain. With the gain link engaged the two one-poles share
    // the same tau, so their dB trajectories cancel term-for-term and the in*out product
    // remains at unity through the whole transition. Linear-domain smoothing
    // of g and 1/g does NOT cancel: the product bulges to 1 + (r-1)^2/(4r) mid-ramp
    // (r = gain-change ratio) — a 23.8 dB preset-switch input step transiently boosted
    // the OUTPUT by ~+13 dB (audible pop over 0 dBFS on every large preset change).
    // The paired ramps therefore cannot create their own gain bulge. After a clean start
    // there is nothing in the path for a ramp to carry over, and a ramp from the old gain
    // into the empty path would be a gain error for its length: both start at their targets.
    // Output is asked to move: it is set against the Input that is asked for now, all of it,
    // the part of its ramp the output has still to hear included (from what the output hears
    // now to what is asked for, and the ramp of Input that goes there: answerInput). A later
    // landing takes back what the output hears of Input outside that stretch. (Read against
    // what was asked for last, not against the smoother's target, which a landing moves.)
    // followInput keeps the stretch up to date.
    followInput (inputGainDb);
    const bool outputChanged = targetOutputGainDb != lastOutTargetDb;
    const bool inputChanged = inputGainDb != inGain.targetValue();
    // When a large Input drop follows or accompanies a rising Output (#397), Output
    // can amplify samples still at the old record level. Take back only the part of
    // the boost already applied, using the existing landing ramp, then let Input's
    // change reach this stage before resuming the Output ramp. Once Output is
    // within 0.1 dB of its target, an Input move leaves its ramp alone.
    const float outNow = outGain.value();
    // Retargeting a pending rise keeps its wait. If the rise is withdrawn, Output
    // can fall straight away.
    if (targetOutputGainDb <= outNow) pairedOutputWait = 0;
    if (! cleanStartOnInputDrop && largeInputDrop && targetOutputGainDb - outNow > 0.1f)
    {
        const float alreadyBoosted = std::max (0.0f, outNow - outGainRampFrom);
        const float heard = inGainHeard[static_cast<size_t> (inGainHeardAt)];
        const float aligned = targetOutputGainDb + inputGainDb - heard;
        const float correction = std::clamp (aligned - outNow, -alreadyBoosted, 0.0f);
        outGain.snap (outNow + correction);
        outLandingDb -= correction;
        pairedOutputWait = inToOutSamples * currentFactor;
    }
    if (outputChanged)
    {
        outGainRampFrom = outGain.value();
        lastOutTargetDb = targetOutputGainDb;
        inGainFrom = inputGainDb;
        inHeardThen = inGainHeard[static_cast<size_t> (inGainHeardAt)];
        answerInput (inputGainDb);
    }
    if (inputChanged) inputStoodSamples = 0;
    inputStoodSamples = std::min (inputStoodSamples + nSamples, inputStandSamples);
    inGain.setTarget (inputGainDb);
    outGain.setTarget (targetOutputGainDb);
    if (cleanStart)
    {
        inGain.snap (inputGainDb);
        outGain.snap (targetOutputGainDb);
        playbackGain.snap (playbackTarget);
        outGainRampFrom = targetOutputGainDb;
        startInGainHeard (inputGainDb);
    }

    const float saturationAmount = std::clamp (((inputGainDb + 12.0f) / 24.0f) * 100.0f, 0.0f, 100.0f);
    smSat.setTarget     (saturationAmount);
    if (cleanStart) smSat.snap (saturationAmount);
    // American Wow & Flutter master enable: when Off, zero the W&F depth (the
    // knobs are our superset control; the discrete reference toggle simply gates them). On (default)
    // or the Swiss => the knob values pass through unchanged (byte-identical).
    float wowPct = pWow.load (std::memory_order_relaxed);
    float flutPct = pFlutter.load (std::memory_order_relaxed);
    if (isClassic && ! wfEnabled) { wowPct = 0.0f; flutPct = 0.0f; }
    smWow.setTarget     (wowPct);
    smFlutter.setTarget (flutPct);
    smNoise.setTarget   (pNoiseAmount.load (std::memory_order_relaxed) * 0.01f);
    if (cleanStart)
    {
        // The wow/flutter line was cleared with the path: a depth still ramping down from
        // the old setting would modulate the new programme through an empty delay.
        smWow.snap     (wowPct);
        smFlutter.snap (flutPct);
        smNoise.snap   (pNoiseAmount.load (std::memory_order_relaxed) * 0.01f);
    }

    // JUCE derives the noise gate from the amount knob (>0.05 %); the boolean
    // noiseEnabled param is dead in the JUCE source, so we mirror that.
    const bool noiseEnabled = pNoiseAmount.load (std::memory_order_relaxed) > 0.05f;

    const float calibrationDb = calibrationDbFromIndex (now.calibration);
    // Head Width (American only; the DSP ignores it on the Swiss model). 1 = 1/2" reference.
    const int headWidth = clampI (pHeadWidth.load (std::memory_order_relaxed), 0, 2);

    // Bias: auto-cal (from type/speed) or manual — block target, matches JUCE. Auto-cal uses
    // the same shared helper as the prepare() snap so both agree on the operating point.
    float biasAmount;
    if (pAutoCal.load (std::memory_order_relaxed))
        biasAmount = autoCalBiasFromTypeSpeed (type, speed);
    else
        biasAmount = pBias.load (std::memory_order_relaxed) * 0.01f;
    // Smooth the bias: the per-sample smBias.next() ramp (written into biasArr in the OS loop
    // below) feeds processSample, so a bias-knob step ramps the tape core over ~kSatTau instead
    // of stepping per block; smBias.value() is the block-start value used for the HF-restore
    // shelf. Steady state is identical (the ramp converges to biasAmount).
    smBias.setTarget (biasAmount);
    if (cleanStart) smBias.snap (biasAmount);
    const float smBiasAmount = smBias.value();

    // --- signal-level envelope (shared max(L,R), PRE input gain) ----------------
    // Peak detector (instant attack, ~30 ms release) over the block's RAW input |x| — BEFORE
    // the input-gain multiply. The gain is NOT scaled onto |x| here; it is folded back in
    // analytically as smInGainDb (the same smoothed term knobFluxDb uses) so signal- and knob-
    // flux carry an identical gain term and cancel EXACTLY at the anchor, even mid-automation.
    // (The old detector scaled |x| by the raw per-block targetInputGain while knobFluxDb used
    // the smoothed gain, so a gain move broke the anchor and chirped the HF.) SHARED across
    // L/R (max of |L|,|R|): a per-channel detector would tilt the stereo image whenever one
    // channel is louder (mid/side spectral shift); the reference record path is mono-linked, so a
    // shared level for the tonal EQ keeps L/R spectrally matched. Representative = the peak the
    // detector reaches this block (persistent state carries the release tail across blocks),
    // so a drum hit shifts the tone ON the hit, not a block later.
    float envDbPre;
    {
        float e = m_levelEnv, blockPk = m_levelEnv;
        for (int n = 0; n < nSamples; ++n)
        {
            float a = std::abs (inputs[0][n]);
            if (nCh >= 2) { const float aR = std::abs (inputs[1][n]); if (aR > a) a = aR; }
            if (a > e) e = a; else e *= m_levelRelCoeff;
            if (e > blockPk) blockPk = e;
        }
        m_levelEnv = e;
        envDbPre = 20.0f * std::log10 (std::max (blockPk, 1e-9f));   // PRE-gain level in dBFS
    }

    // --- program-band envelope (Phase C: SAME pre-gain node, 500 Hz-LP'd per channel) --------
    // Each raw sample is 2-pole-LP'd at 500 Hz BEFORE rectification so the follower tracks
    // sub-500 Hz PROGRAM energy, not a lone HF/mid tone (filtering the already-rectified peak
    // would leak the tone's DC term and defeat the anchor). Keyed by the identical anchor law
    // below (progFluxDb), so a lone 1 kHz THD/alias tone reads below the -12 anchor and the
    // prog trims stay bypassed; sustained low-corner program pushes progFactor positive.
    float progEnvDbPre;
    {
        float pe = m_progEnv, progBlockPk = m_progEnv;
        for (int n = 0; n < nSamples; ++n)
        {
            float a = std::abs (static_cast<float> (m_progLpL.process (static_cast<double> (inputs[0][n]))));
            if (nCh >= 2)
            {
                const float aR = std::abs (static_cast<float> (m_progLpR.process (static_cast<double> (inputs[1][n]))));
                if (aR > a) a = aR;
            }
            if (a > pe) pe = a; else pe *= m_levelRelCoeff;
            if (pe > progBlockPk) progBlockPk = pe;
        }
        m_progEnv = pe;
        progEnvDbPre = 20.0f * std::log10 (std::max (progBlockPk, 1e-9f));   // PRE-gain program-band level
    }

    // Harmonic voicing takes over from the program EQ as the input becomes
    // bass-dominated. Applying both there would let the block-peak followers
    // change the generated harmonics as the host buffer size changes.
    const std::array<float, 3> sustainDb { pSustainPresence.load (std::memory_order_relaxed),
                                          pSustainUpperMid.load (std::memory_order_relaxed),
                                          pSustainAir.load (std::memory_order_relaxed) };
    const bool useSustainEq = sustainDb != std::array<float, 3>{};
    const float previousToneMix = m_progToneMix;
    followHarmonicContent (inputs, nCh, nSamples, progEnvDbPre, useSustainEq, followersAtTargets);
    const float toneMixStart = useSustainEq && ! followersAtTargets ? previousToneMix : m_progToneMix;
    const float harmonicMix = 0.5f * (toneMixStart + m_progToneMix);
    const float programMix = 1.0f - harmonicMix;

    // Drive-linked HF restore + signal-level FR compensation. The memoryless tape core's
    // FR drifts with RECORD FLUX (signal level + input-gain + cal + bias): above the
    // -12 dBFS reference operating level the HF droops (waveshaper HF compression) and the
    // deep lows thicken (rel-1k) MORE than the reference does; at/below -12 dBFS the deltas
    // vanish. `driveHfCompDb` (unchanged) is the KNOB-keyed static HF restore that keeps
    // every factory preset's FR valid at the -12 dBFS gate level. On top of that a
    // SIGNAL-level term (levelFactor) adds the level-dependent HF restore / LF cut the
    // static shelf can't, so the FR-vs-level surface matches the reference on real program.
    //
    // Track the SMOOTHED saturation (not the raw knob): the compression it cancels ramps
    // over ~kSatTau via smSat, so a shelf snapped from the instant inputGainDb would jump
    // ahead of the compression and chirp the HF on an input-gain step. Steady-state value
    // is identical (smSat converges to saturationAmount) so preset FR is unchanged.
    //
    // THREE gain time constants coexist by design, and this compensation keys off the SAME one
    // (smSat, ~150 ms) on both the detector side (envDbPre + smInGainDb) and the knob side
    // (knobFluxDb) so they cancel at the anchor. The audio path's actual gain ramps FASTER
    // (per-sample inGain.next(), ~20 ms via kGainTau) — a DELIBERATE difference: the shelf must
    // track the HF compression it cancels, and that compression follows the shaper's saturation
    // smoother (smSat), not the raw audio-level gain. Matching the 20 ms audio gain instead
    // would slide the shelf ahead of the compression during a gain move and chirp the HF.
    const float smInGainDb   = smSat.value() * 0.01f * 24.0f - 12.0f;   // undo saturationAmount mapping
    const float kCalFluxDb   = (machine == TapeCore::Swiss ? 0.58f : 1.30f) * (calibrationDb - 6.0f);
    // Under-bias flux: a low Bias knob (Auto Cal off) drives the shaper HOT (biasDrive>1),
    // which the memoryless curve compresses in HF — but the real decks BRIGHTEN when
    // under-biased. Fold the bias-drive dB into driveAboveRef so the HF-restore shelf tracks
    // it and flips the direction. Mirrors the core biasDrive (exp curve); 0 dB at bias 0.5 so
    // the reference/auto-cal path is unchanged. Over-bias (biasDrive<1) clamps to 0 below.
    const float biasDriveExp = (machine == TapeCore::Swiss)
                                   ? std::clamp (std::exp (4.0f * (0.5f - smBiasAmount)), 0.2f, 5.0f)
                                   : std::clamp (std::exp (6.5f * (0.5f - smBiasAmount)), 0.15f, 9.0f);
    const float biasFluxDb   = 20.0f * std::log10 (biasDriveExp);
    // Knob flux (the OLD static-restore key): inGain + cal + bias, no signal level. It is
    // ALSO the flux the signal reaches at exactly -12 dBFS input (see the anchor below).
    const float knobFluxDb    = smInGainDb + kCalFluxDb + biasFluxDb;
    const float driveAboveRef = std::max (0.0f, knobFluxDb);
    const float kDriveHfCoeff = (machine == TapeCore::Swiss) ? 0.040f : 0.020f;
    // Under-bias BRIGHTENING (measured on both reference decks: low bias => HF RISES +4..5 dB
    // @10k — less HF self-erasure): the quadratic drive term alone only cancels the
    // shaper's HF compression (nets ~flat at low bias), so a linear bias-flux term pushes
    // the response positive like the hardware. 0 at/above optimal bias => reference and
    // auto-cal paths unchanged.
    const float kBiasHf       = (machine == TapeCore::Swiss) ? 0.40f : 0.35f;
    const float driveHfCompDb = std::min (12.0f, kDriveHfCoeff * driveAboveRef * driveAboveRef
                                                 + kBiasHf * std::max (0.0f, biasFluxDb));

    // Signal-level term. ANCHOR / RECONCILIATION (keeps every preset FR fit valid by
    // construction): the reference spec operating level is -12 dBFS (= 0 VU). The record flux above
    // the -12 ref = the PRE-gain signal level (envDbPre) + the SMOOTHED input gain (smInGainDb)
    // + 12. Both signalFluxDb and knobFluxDb carry the SAME smInGainDb term, so the input gain
    // cancels by construction: a mid-automation gain move can NOT shift the anchor (the old
    // raw-gain detector could). At a -12 dBFS input sweep (preset_validate / joint4) envDbPre
    // == -12, so signalFluxDb == smInGainDb + kCal + bias == knobFluxDb and the increment below
    // is EXACTLY 0 -> the static-only compensation the fits were done against is reproduced
    // bit-for-bit. Above -12 dBFS the increment grows (and reaches "full" sooner for hot presets,
    // i.e. it slides along the flux axis with inGain, exactly as the private calibration analysis surface does).
    // ramp() = flux mapped 0..1 over the -12..0 dBFS window, gamma kRampPow so -6 dBFS lands at
    // ~40% of full (matches the measured surface).
    const float signalFluxDb = envDbPre + smInGainDb + 12.0f + kCalFluxDb + biasFluxDb;
    auto ramp = [] (float fluxAboveRef) noexcept
    {
        const float t = std::clamp (fluxAboveRef / 12.0f, 0.0f, 1.0f);
        return std::pow (t, kRampPow);
    };
    const float levelFactorTarget = std::max (0.0f, ramp (signalFluxDb) - ramp (knobFluxDb));
    // Program-band factor (Phase C): identical anchor construction as levelFactor, but keyed off
    // the 500 Hz-LP'd program envelope (progEnvDbPre). At/below the -12 anchor the increment is 0
    // (a lone 1 kHz THD tone lands there) so the prog trims stay bypassed; sustained sub-500 Hz
    // program pushes it positive and engages them. Reuses the SAME ramp/knobFluxDb, so the
    // input-gain/cal/bias terms cancel at the anchor exactly like the level-comp factor.
    const float progFluxDb = progEnvDbPre + smInGainDb + 12.0f + kCalFluxDb + biasFluxDb;
    const float progFactorTarget = std::max (0.0f, ramp (progFluxDb) - ramp (knobFluxDb));
    // Smooth the factor before it drives the shelf coeffs. A raw per-block factor jumps several
    // dB on a drum hit -> a biquad coeff discontinuity (zipper / click). One-pole with a FAST
    // (~4 ms) attack so the tone still shifts ON the hit (Phase A showed the transient window
    // dominates the tonal match — that responsiveness is the whole point) and a slower (~30 ms)
    // release tracking the detector's decay. Applied once per block: raise the per-sample coeff
    // to the block length so the effective time constant is block-size-independent, and at the
    // -12 dBFS gate the target is a steady 0 so the smoother sits at 0 -> presets untouched.
    if (followersAtTargets)
        m_levelFactorSm = levelFactorTarget;
    else
    {
        const float perSampleCoeff = (levelFactorTarget > m_levelFactorSm)
                                         ? m_levelFactAtkCoeff : m_levelFactRelCoeff;
        const float blockCoeff = 1.0f - std::pow (1.0f - perSampleCoeff, static_cast<float> (nSamples));
        m_levelFactorSm += blockCoeff * (levelFactorTarget - m_levelFactorSm);
    }
    const float levelFactor  = m_levelFactorSm;
    // Smooth the program-band factor with the SAME fast-attack/slow-release coeffs (block-size-
    // independent). At/below the -12 anchor the target is a steady 0, so it sits at 0 and the
    // prog crossfade stays exactly dry (byte-identical THD/sweep/alias).
    if (followersAtTargets)
        m_progFactorSm = progFactorTarget;
    else
    {
        const float perSampleCoeff = (progFactorTarget > m_progFactorSm)
                                         ? m_levelFactAtkCoeff : m_levelFactRelCoeff;
        const float blockCoeff = 1.0f - std::pow (1.0f - perSampleCoeff, static_cast<float> (nSamples));
        m_progFactorSm += blockCoeff * (progFactorTarget - m_progFactorSm);
    }
    const float progFactor = m_progFactorSm;
    const float kLevelHfGain = (machine == TapeCore::Swiss) ? kLevelHfSwiss   : kLevelHfAmerican;
    const float kLevelLfGain = (machine == TapeCore::Swiss) ? kLevelLfSwiss   : kLevelLfAmerican;
    const float levelHfDb    = std::min (9.0f, kLevelHfGain * levelFactor) * programMix;
    const float levelLfDb    = -kLevelLfGain * levelFactor * programMix;

    // Below-anchor decay of the knob-static driveHfComp (crest-sizzle fix). belowAnchorDb is
    // how far the SIGNAL flux sits below the -12 dBFS operating flux the static restore assumes.
    // It is signalFluxDb - knobFluxDb, which telescopes to envDbPre + 12: both flux terms carry
    // the SAME smInGainDb + kCalFluxDb + biasFluxDb, so the input-gain/cal/bias cancel and the
    // anchor is envDbPre = -12 dBFS EXACTLY, even mid-automation (identical construction to the
    // level-comp anchor above). NEUTRALITY PROOF: at/above the anchor belowAnchorDb >= 0 so
    // decayTarget == 1.0 and driveHfCompDb is unmultiplied -> every preset-FR fit (validated at
    // the -12 dBFS sweep) and the -6 dBFS THD step are reproduced bit-for-bit; and for every
    // reference / Classic / low-drive preset driveHfCompDb is ~0 (driveAboveRef == 0 + no under-bias),
    // so the factor multiplies zero and changes nothing regardless of level. The decay ONLY bites
    // BELOW -12 dBFS AND only on hot presets (Old Tape, Drum Bus, Thick Sat...) whose static
    // restore would otherwise stay fully bright while the reference's record brightness has faded. The
    // floor is NEGATIVE (factor -> 1 - kDriveDecayDepth ~= -0.75) so the shelf actively cuts HF at
    // low flux, matching the reference's measured low-level HF darkening (the shaper compression that
    // the restore cancels has itself vanished, so the residual is a real record-HF-loss deficit).
    const float belowAnchorDb  = signalFluxDb - knobFluxDb;   // = envDbPre + 12; <0 below the -12 anchor
    const float decayTarget    = (belowAnchorDb >= 0.0f)
                                     ? 1.0f
                                     : 1.0f - kDriveDecayDepth * (1.0f - std::exp (belowAnchorDb / kDriveDecayTau));
    // Smooth like the level factor (shared fast-attack/slow-release coeffs, block-size-independent):
    // a raw per-block jump on a drum hit would step the shelf coeff and click. Attack = factor
    // RISING toward 1.0 (brightness restored ON the transient); release = factor falling to the
    // floor as the tail decays. At a steady -12 sweep the target is a constant 1.0 so the smoother
    // sits at 1.0 -> byte-identical to the un-decayed path.
    if (followersAtTargets)
        m_driveDecaySm = decayTarget;
    else
    {
        const float perSampleCoeff = (decayTarget > m_driveDecaySm)
                                         ? m_levelFactAtkCoeff : m_levelFactRelCoeff;
        const float blockCoeff = 1.0f - std::pow (1.0f - perSampleCoeff, static_cast<float> (nSamples));
        m_driveDecaySm += blockCoeff * (decayTarget - m_driveDecaySm);
    }
    const float driveHfCompFinal = driveHfCompDb * (programMix * m_driveDecaySm + harmonicMix);

    // driveHfShelf keeps the knob-static restore, now with the below-anchor decay applied
    // (neutral at/above the -12 anchor -> presets byte-identical there); the signal-level HF/LF
    // ride separate shelves so the preset FR fits are untouched.
    coreL.setDriveHfComp (driveHfCompFinal);
    coreR.setDriveHfComp (driveHfCompFinal);
    coreL.setLevelComp (machine, levelHfDb, levelLfDb);
    coreR.setLevelComp (machine, levelHfDb, levelLfDb);
    const float presetLevelHmfDb = pLevelHmfTrim.load (std::memory_order_relaxed);
    const float presetLevelHfDb  = pLevelHfTrim.load  (std::memory_order_relaxed);
    const float presetLevelHmfMix = levelFactor * programMix;
    const float presetLevelHfMix = std::pow (levelFactor, 0.25f) * programMix;
    coreL.setPresetLevelEq (presetLevelHmfDb, presetLevelHfDb, presetLevelHmfMix, presetLevelHfMix);
    coreR.setPresetLevelEq (presetLevelHmfDb, presetLevelHfDb, presetLevelHmfMix, presetLevelHfMix);
    // Existing program-band trims address the broad response driven by LF energy.
    const float progHmfDb = pProgHmfTrim.load (std::memory_order_relaxed);
    const float progHfDb  = pProgHfTrim.load  (std::memory_order_relaxed);
    const float progMix = std::pow (progFactor, 0.25f) * programMix;
    coreL.setProgEq (progHmfDb, progHfDb, progMix, progMix);
    coreR.setProgEq (progHmfDb, progHfDb, progMix, progMix);

    coreL.setSustainedEq (sustainDb, toneMixStart, m_progToneMix, nSamples * currentFactor);
    coreR.setSustainedEq (sustainDb, toneMixStart, m_progToneMix, nSamples * currentFactor);
    // Program-level deep-sub bloom restore (EAR-GREEN): the reference decks thicken the deep sub
    // (25-50 Hz) on program above the -12 anchor (a tape LF enhancement mine lacked). Same progMix
    // crossfade => byte-null on the -12 sweep / 1 kHz THD tone. Per-preset gain (progLfTrim); 0 on
    // clean / 30-IPS presets => exact bypass.
    const float progLfDb = pProgLfTrim.load (std::memory_order_relaxed);
    coreL.setProgLf (progLfDb, progMix);
    coreR.setProgLf (progLfDb, progMix);

    // Advanced repro-head 4-band EQ (block-constant; 0 dB = neutral).
    const float rLf  = pReproLf.load  (std::memory_order_relaxed);
    const float rLmf = pReproLmf.load (std::memory_order_relaxed);
    const float rHmf = pReproHmf.load (std::memory_order_relaxed);
    const float rHf  = pReproHf.load  (std::memory_order_relaxed);
    const float rSub = pReproSubBell.load (std::memory_order_relaxed); // per-preset 31 Hz Q2.5 sub-bell (0 = exact bypass)
    coreL.setReproEq (rLf, rLmf, rHmf, rHf, rSub);
    coreR.setReproEq (rLf, rLmf, rHmf, rHf, rSub);

    // Classic Transformer switch (American only): Off bypasses the output transformer, which
    // EXTENDS the deep bass (measured Classic On->Off = +3.4/+1.0/+0.4 dB @30/60/100 Hz, flat
    // above ~200 Hz) and THINS the added 2nd harmonic (measured -8 dB). Modelled as an LF
    // low-shelf restore + an even-order scale (setTransformerOff). On (default) or the Swiss
    // 800 => both neutral (0 dB / scale 1) => byte-identical. IMD (the transformer's dynamic
    // LF-intermod, On 1.47% vs Off 0.20%) is NOT separately modelled — our memoryless shaper
    // under-produces it in both states (a documented residual; a faithful IMD match needs a
    // shaper re-fit, out of scope per the campaign rules).
    const bool transformerOff = isClassic && ! transformerOn;
    const float kTransformerLfDb = 4.0f;   // low-shelf restore gain when bypassed (tuned: OFF @30 Hz mine +6.4 vs reference +6.35)
    const float kTransformerEven = 0.08f;  // even (2nd) scale when bypassed (tuned: OFF 2f mine ~-64 vs reference -64.2)
    coreL.setTransformerOff (transformerOff ? kTransformerLfDb : 0.0f, transformerOff ? kTransformerEven : 1.0f);
    coreR.setTransformerOff (transformerOff ? kTransformerLfDb : 0.0f, transformerOff ? kTransformerEven : 1.0f);

    // Shared wow/flutter rates + per-speed DEPTH scale (block-constant, from speed).
    // The reference decks' W&F FM deviation at a fixed 1 kHz pitch scales strongly with tape
    // speed: measured American (W&F on, classic formulation/NAB/+6) FMdev = 0.117/0.065/0.036/0.026 Hz at
    // 3.75/7.5/15/30 IPS — slower tape means a given capstan wobble is a larger fraction of
    // the transport speed, so a larger pitch swing. wfDepthScale is that curve normalised to
    // 15 IPS = 1.0. The Swiss has NO W&F param (measured flat ~0.014 Hz = the demod floor),
    // so this universal tape-physics curve is applied to BOTH machines. kWowDepth/kFlutterDepth
    // (TapeMachineDSP.hpp) were re-anchored (÷3.25) so the Sunbaked preset (3.75 IPS, the depth
    // calibration anchor) still matches the reference (FMdev ~0.20 Hz) after the 3.25x scale here.
    float wowRate = 0.5f, flutterRate = 5.0f, wfDepthScale = 1.0f;
    switch (speed)
    {
        case TapeCore::Speed_7_5_IPS:  wowRate = 0.33f; flutterRate = 3.5f; wfDepthScale = 1.76f; break;
        case TapeCore::Speed_15_IPS:   wowRate = 0.5f;  flutterRate = 5.0f; wfDepthScale = 1.00f; break;
        case TapeCore::Speed_30_IPS:   wowRate = 0.8f;  flutterRate = 7.0f; wfDepthScale = 0.68f; break;
        case TapeCore::Speed_3_75_IPS: wowRate = 0.22f; flutterRate = 2.5f; wfDepthScale = 3.25f; break;
    }

    // --- precompute per-sample shared values ---------------------------------
    const int factor = currentFactor;
    const int osN = nSamples * factor;

    int monitorStart = 0, monitorStep = 0, monitorEnd = 0;
    if (! monitorRamp.empty())
    {
        monitorEnd = static_cast<int> (monitorRamp.size()) - 1;
        const int target = signalPath == TapeCore::Input ? 0 : monitorEnd;
        if (signalPath != TapeCore::Input)
            monitor.tapePath = signalPath;
        if (monitor.position < 0)
            monitor.position = target;
        monitorStart = monitor.position;
        if (monitorStart != target)
        {
            // Reversing automation changes only the direction, not the gain or the tape
            // state. Both channels read the same ramp from the start of the block.
            monitorStep = target > monitorStart ? 1 : -1;
            monitor.position = std::clamp (monitorStart + monitorStep * osN, 0, monitorEnd);
        }
    }

    for (int n = 0; n < nSamples; ++n)
    {
        const float db = inGain.next();   // dB-domain ramp (see smoothing note above)
        inGainHeard[static_cast<size_t> (inGainHeardAt)] = db;
        if (++inGainHeardAt >= inToOutSamples) inGainHeardAt = 0;
        inGainArr[static_cast<size_t> (n)] = dbToGain (db);
    }
    // The ramp Output answered for moves with inGain, once the output hears it (answerInput).
    for (int n = std::min (inAnsweredWait, nSamples); n < nSamples; ++n)
        inAnswered.next();
    inAnsweredWait = std::max (0, inAnsweredWait - nSamples);

    const bool playbackRamping = ! playbackGain.atRest();
    const float steadyPlaybackGain = playbackGain.value();
    if (playbackRamping)
        for (int i = 0; i < osN; ++i)
            playbackGainArr[static_cast<size_t> (i)] = playbackGain.next();

    if (! smSat.atRest())
        for (int i = 0; i < osN; ++i)
            smSat.next();

    for (int i = 0; i < osN; ++i)
    {
        const float bias = smBias.next();
        const float wv  = smWow.next();
        const float fv  = smFlutter.next();
        const float nv  = smNoise.next();
        const float combined = wv + fv;
        float sm = 0.0f;
        if (combined > 0.0f)
            sm = sharedWowFlutter.calculateModulation (wv * 0.01f * wfDepthScale, fv * 0.01f * wfDepthScale, wowRate, flutterRate, currentOsRate);

        const size_t si = static_cast<size_t> (i);
        biasArr[si]      = bias;
        wowFlutArr[si]   = combined * 0.01f;
        noiseArr[si]     = nv * 100.0f;
        sharedModArr[si] = sm;
    }

    const int heldOutSamples = std::min (osN, pairedOutputWait);
    pairedOutputWait -= heldOutSamples;
    if (heldOutSamples != 0)
        std::fill_n (outGainArr.begin(), heldOutSamples, dbToGain (outGain.value()));
    if (outGain.atRest())
        std::fill (outGainArr.begin() + heldOutSamples, outGainArr.begin() + osN, dbToGain (outGain.value()));
    else
        for (int i = heldOutSamples; i < osN; ++i)
            outGainArr[static_cast<size_t> (i)] = dbToGain (outGain.next());

    // The rest of a landing (landOutput), on top of the output gain until it is gone.
    for (int i = 0; i < osN && outLandingDb != 0.0f; ++i)
    {
        outGainArr[static_cast<size_t> (i)] *= dbToGain (outLandingDb);
        outLandingDb = outLandingDb > 0.0f ? std::max (0.0f, outLandingDb - outLandingStep)
                                           : std::min (0.0f, outLandingDb + outLandingStep);
    }

    // After a clean start the input comes back in over kCleanFadeSec, not in mid-wave.
    for (int n = 0; n < nSamples && cleanFadeLeft > 0; ++n, --cleanFadeLeft)
        inGainArr[static_cast<size_t> (n)] *=
            1.0f - static_cast<float> (cleanFadeLeft) / static_cast<float> (cleanFadeSamples);

    // What the decimators were last fed (lastL / lastR), and the run-out of what was playing
    // before a clean start (runL / runR), in locals for the loops below. The run-out is added
    // only while there is one, so the path without it is the path as it always was, bit for bit.
    RunOut runL = cleanRunL, runR = cleanRunR;
    float lastL = lastOsOutL, lastR = lastOsOutR;
    const float tailDecay = cleanTailDecay, tailSlope = cleanTailSlope;

    // --- per-channel oversampled processing ----------------------------------
    // Functor chain (at the oversampled rate): HP SVF -> tape core -> LP SVF ->
    // output gain. Input gain is applied at base rate before upsampling.
    float inSL = inVuStateL, inSR = inVuStateR;   // input VU: mean-abs of the post-trim record level
    // Input sample peak hold (instant attack, ~300 ms release) at the SAME record node the
    // input VU meters — post-input-gain, PRE-tape. Retained as a diagnostic separate from
    // the mean-abs VU integrator.
    float pkL = inPeakStateL, pkR = inPeakStateR;
    const auto tapeSample = [&] (TapeCore& core, float s, int osIdx) noexcept
    {
        auto tap = signalPath;
        float mix = 1.0f;
        if (monitorStep != 0)
        {
            const auto position = static_cast<size_t> (std::clamp (monitorStart + monitorStep * osIdx, 0, monitorEnd));
            mix = monitorRamp[position];
            tap = position == 0 ? TapeCore::Input : monitor.tapePath;
        }

        const auto si = static_cast<size_t> (osIdx);
        const float reproGain = playbackRamping ? playbackGainArr[si] : steadyPlaybackGain;
        return core.processSample (s, machine, speed, type, biasArr[si],
                                   wowFlutArr[si], noiseEnabled, noiseArr[si],
                                   &sharedModArr[si], calibrationDb, eq, tap, headWidth, reproGain, mix);
    };
    {
        int osIdx = 0;
        for (int n = 0; n < nSamples; ++n)
        {
            const float x = inputs[0][n] * inGainArr[static_cast<size_t> (n)];
            const float axL = std::abs (x); inSL += (axL - inSL) * vuBallisticAlpha;
            pkL = axL > pkL ? axL : pkL * peakDecayCoeff;
            outputs[0][n] = osL.processSample (x, [&] (float s) noexcept
            {
                const size_t si = static_cast<size_t> (osIdx);
                s = hpL.process (s);
                s = tapeSample (coreL, s, osIdx);
                const float lowpassed = lpL.process (s);   // fed even while open, its output dropped
                if (! bypassLowpass) s = lowpassed;
                s *= outGainArr[si];
                if (runL.running())
                    s += runL.next (tailDecay, tailSlope);
                lastL = s;
                ++osIdx;
                return s;
            });
        }
    }

    if (nCh >= 2)
    {
        int osIdx = 0;
        for (int n = 0; n < nSamples; ++n)
        {
            const float x = inputs[1][n] * inGainArr[static_cast<size_t> (n)];
            const float axR = std::abs (x); inSR += (axR - inSR) * vuBallisticAlpha;
            pkR = axR > pkR ? axR : pkR * peakDecayCoeff;
            outputs[1][n] = osR.processSample (x, [&] (float s) noexcept
            {
                const size_t si = static_cast<size_t> (osIdx);
                s = hpR.process (s);
                s = tapeSample (coreR, s, osIdx);
                const float lowpassed = lpR.process (s);   // fed even while open, its output dropped
                if (! bypassLowpass) s = lowpassed;
                s *= outGainArr[si];
                if (runR.running())
                    s += runR.next (tailDecay, tailSlope);
                lastR = s;
                ++osIdx;
                return s;
            });
        }
    }

    // input VU + input sample-peak store (post-trim / pre-sat record level)
    inVuStateL = inSL; inVuStateR = (nCh >= 2) ? inSR : inSL;
    inVuL.store (inVuStateL, std::memory_order_relaxed);
    inVuR.store (inVuStateR, std::memory_order_relaxed);
    inPeakStateL = pkL; inPeakStateR = (nCh >= 2) ? pkR : pkL;
    inPeakL.store (inPeakStateL, std::memory_order_relaxed);
    inPeakR.store (inPeakStateR, std::memory_order_relaxed);

    // --- crosstalk (base rate — deviation from JUCE's OS-rate placement) ------
    if (nCh >= 2 && isClassic && crosstalkOn)
    {
        // The American's slow transport measures about -55 dB of adjacent-track
        // bleed. The Swiss path has no bleed.
        const float crosstalkAmount = speed == TapeCore::Speed_3_75_IPS ? 0.00182f : 0.00224f;
        for (int n = 0; n < nSamples; ++n)
        {
            const float tempL = outputs[0][n];
            const float tempR = outputs[1][n];
            outputs[0][n] += tempR * crosstalkAmount;
            outputs[1][n] += tempL * crosstalkAmount;
        }
    }

    cleanRunL = runL;
    cleanRunR = (nCh >= 2) ? runR : RunOut{};
    lastOsOutL = lastL; lastOsOutR = (nCh >= 2) ? lastR : lastL;

    // Back from a passthrough the output was the dry signal one sample ago. It runs out too,
    // at the output, where it was.
    if (exitRunL.running() || exitRunR.running())
    {
        for (int n = 0; n < nSamples; ++n)
        {
            outputs[0][n] += exitRunL.next (exitTailDecay, exitTailSlope);
            if (nCh >= 2)
                outputs[1][n] += exitRunR.next (exitTailDecay, exitTailSlope);
        }
        if (nCh < 2)
            exitRunR = RunOut{};
    }
    lastOutL = outputs[0][nSamples - 1];
    lastOutR = outputs[nCh >= 2 ? 1 : 0][nSamples - 1];

    // --- VU meter (output; ANSI mean-abs one-pole, ~300 ms to 99%) + output sample peak ----
    // Retain the final-output sample peak as a diagnostic. This is post-tape /
    // post-output-gain / post-crosstalk, with instant attack and the ~300 ms
    // peakDecayCoeff release.
    float sL = vuStateL, sR = vuStateR;
    float pkOL = outPeakStateL, pkOR = outPeakStateR;
    for (int n = 0; n < nSamples; ++n)
    {
        const float aL = std::abs (outputs[0][n]);
        sL += (aL - sL) * vuBallisticAlpha;
        pkOL = aL > pkOL ? aL : pkOL * peakDecayCoeff;
        if (nCh >= 2)
        {
            const float aR = std::abs (outputs[1][n]);
            sR += (aR - sR) * vuBallisticAlpha;
            pkOR = aR > pkOR ? aR : pkOR * peakDecayCoeff;
        }
    }
    vuStateL = sL;
    vuStateR = (nCh >= 2) ? sR : sL;
    vuL.store (vuStateL, std::memory_order_relaxed);
    vuR.store (vuStateR, std::memory_order_relaxed);
    outPeakStateL = pkOL; outPeakStateR = (nCh >= 2) ? pkOR : pkOL;
    outPeakL.store (outPeakStateL, std::memory_order_relaxed);
    outPeakR.store (outPeakStateR, std::memory_order_relaxed);
}

} // namespace duskaudio
