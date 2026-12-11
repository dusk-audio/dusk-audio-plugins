// Copyright (C) 2026 Dusk Audio — GNU GPL v3.0 or later (see repository LICENSE).
// TapeMachineDSP.hpp — framework-free (no-JUCE) port of the TapeMachine DSP core.

#pragma once

#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <limits>
#include <random>
#include <vector>
#include <algorithm>

#include "DuskFilters.hpp"     // Biquad (float) + designers, OnePole etc.
#include "DuskSVF.hpp"         // DuskSVF (TPT SVF)
#include "DuskSmoothed.hpp"    // SmoothedValue (exp one-pole)
#include "DuskOversampler.hpp" // Oversampler
#include "DuskDenormals.hpp"   // ScopedFlushDenormals
#include "TapeMachineFloorPower.hpp"

namespace duskaudio
{

//==============================================================================
// Constants and helpers replacing juce::MathConstants / juce::Decibels.
//==============================================================================
constexpr double kPiD    = 3.14159265358979323846;
constexpr float  kPiF    = 3.14159265358979323846f;
constexpr double kTwoPiD = 6.28318530717958647692;
constexpr float  kTwoPiF = 6.28318530717958647692f;

// juce::Decibels::decibelsToGain (default minus-infinity dB = -100).
inline float  dbToGain (float db)  noexcept { return db > -100.0f ? std::pow (10.0f, db * 0.05f) : 0.0f; }
inline double dbToGainD(double db) noexcept { return db > -100.0  ? std::pow (10.0,  db * 0.05)  : 0.0;  }

//==============================================================================
// Nyquist guard for FIXED filter design frequencies.
//
// Every bilinear/RBJ design here maps the analogue corner through tan(pi*f/fs) or
// cos/sin(2*pi*f/fs), which are only meaningful for f < fs/2. Above Nyquist the
// prewarp wraps: sin(w0) goes negative, so alpha goes negative, so the RBJ
// denominator (1 + alpha/A) shrinks or changes sign and the resulting poles land
// OUTSIDE the unit circle. The filter then diverges geometrically until float
// overflow (+/-Inf), and the next transposed-direct-form-II update evaluates
// Inf - Inf = NaN. That is exactly what happened at low host sample rates: the
// core runs at 2x, so an 8 kHz host gives a 16 kHz internal rate with an 8 kHz
// Nyquist, and the hardcoded 12 kHz alias/gap-loss shelves designed poles at
// |z| ~ 2.4 (measured), blowing the output up inside ~70 samples.
//
// kTapeDesignFreqRatio is the SAME ceiling this file already used ad hoc, in two
// now-deleted places (safeFreq = nyquist * 0.9 in TapeCore::prepare; maxFilterFreq
// = fs * 0.45 in updateFilters). (osRate*0.5)*0.9 and osRate*0.45 agree bitwise in
// double, but safeFreq then narrowed to FLOAT, so the old effective ceiling was
// double(float(osRate*0.45)) and can differ from this one by an ulp. That only
// matters where the ceiling actually engages, which for the corners it wrapped
// means host rates below 17.8 kHz, outside the byte-compare matrix. This
// helper is now the SINGLE clamp mechanism for every DBiquad design in the file:
// centralising it in the designers means no call site can skip it. The shared
// duskaudio::Biquad designers (DuskFilters.hpp) carry their own internal clamp at
// their own ceiling, so the four Biquad sites here are covered too.
//
// The ceiling is NOT the 0.4998 used by the shared Biquad, and the two must not be
// "harmonized": that one sits behind user-facing EQs whose bands reach 20 kHz and
// has to stay above 0.4535 of fs, while this core runs at 2x the host rate where
// even its highest corner has enormous margin. See DuskFilters.hpp for that side.
//
// Where the clamp actually engages, given this core runs at osRate = 2 * host rate:
//   - fixed corners top out at 16 kHz (hfLossFilter1), which needs osRate < 35.6 kHz
//     to clamp, i.e. a host rate below 17.8 kHz;
//   - the COMPUTED hfCutoff (hfRolloffFreq * hfExt * hfLoss) reaches ~31.7 kHz, which
//     needs osRate < 70.4 kHz, i.e. a host rate below 35.2 kHz. That path keeps its
//     own float pre-clamp (see updateFilters) for bit-exactness reasons documented
//     there; this helper is its backstop, not its primary ceiling.
//   - recordHeadCutoff's 20 kHz likewise keeps an explicit 0.45 cap, because it feeds
//     the SHARED Biquad whose ceiling is 0.4998 and the cap is part of the voicing.
// Everything else is untouched at every standard rate, so renders at 22.05 kHz and
// above are bit-for-bit unaffected (verified by byte-compare, not by inspection).
//
// PRECONDITION: fs is positive and finite. prepare() coerces a non-positive rate to
// 44100 before any designer runs, and validating it here would be theatre anyway:
// fs is a divisor in every designer below, so a bad fs yields NaN coefficients no
// matter what frequency this returns.
constexpr double kTapeDesignFreqRatio = 0.45;

inline double nyquistSafeHz (double fs, double freq) noexcept
{
    // Thin alias over the shared primitive so there is ONE implementation of the
    // floor-first/ceiling-last ordering in the codebase. The ordering matters: the
    // reverse lets the 1 Hz floor win at absurdly low fs and hand back a corner at
    // or above Nyquist, the exact instability this guard exists to prevent.
    return nyquistSafeDesignHzD (fs, freq, kTapeDesignFreqRatio);
}

//==============================================================================
// DBiquad — DOUBLE-precision transposed-direct-form-II biquad (double for LF high-Q stability at 4x).
//==============================================================================
struct DBiquadCoeffs { double b0 = 1.0, b1 = 0.0, b2 = 0.0, a1 = 0.0, a2 = 0.0; };

class DBiquad
{
public:
    void setCoeffs (const DBiquadCoeffs& k) noexcept { c = k; }
    void reset() noexcept { z1 = z2 = 0.0; }

    double process (double x) noexcept
    {
        const double y = c.b0 * x + z1;
        z1 = c.b1 * x - c.a1 * y + z2;
        z2 = c.b2 * x - c.a2 * y;
        return y;
    }

    // juce::dsp::IIR makePeakFilter (RBJ peaking EQ, alpha = sin(w0)/(2Q)).
    static DBiquadCoeffs peak (double fs, double freq, double gainDb, double Q) noexcept
    {
        freq = nyquistSafeHz (fs, freq);
        const double A     = std::pow (10.0, gainDb / 40.0);
        const double w0    = kTwoPiD * freq / fs;
        const double cw    = std::cos (w0), sw = std::sin (w0);
        const double alpha = sw / (2.0 * Q);
        const double b0 = 1.0 + alpha * A;
        const double b1 = -2.0 * cw;
        const double b2 = 1.0 - alpha * A;
        const double a0 = 1.0 + alpha / A;
        const double a1 = -2.0 * cw;
        const double a2 = 1.0 - alpha / A;
        const double inv = 1.0 / a0;
        return { b0 * inv, b1 * inv, b2 * inv, a1 * inv, a2 * inv };
    }

    // juce::dsp::IIR makeLowPass(fs, freq, Q).
    static DBiquadCoeffs lowPass (double fs, double freq, double Q) noexcept
    {
        freq = nyquistSafeHz (fs, freq);
        const double n   = 1.0 / std::tan (kPiD * freq / fs);
        const double nSq = n * n;
        const double invQ = 1.0 / Q;
        const double c1  = 1.0 / (1.0 + invQ * n + nSq);
        return { c1, c1 * 2.0, c1, c1 * 2.0 * (1.0 - nSq), c1 * (1.0 - invQ * n + nSq) };
    }

    // juce::dsp::IIR makeHighPass(fs, freq, Q).
    static DBiquadCoeffs highPass (double fs, double freq, double Q) noexcept
    {
        freq = nyquistSafeHz (fs, freq);
        const double n   = std::tan (kPiD * freq / fs);
        const double nSq = n * n;
        const double invQ = 1.0 / Q;
        const double c1  = 1.0 / (1.0 + invQ * n + nSq);
        return { c1, c1 * -2.0, c1, c1 * 2.0 * (nSq - 1.0), c1 * (1.0 - invQ * n + nSq) };
    }

    // 1st-order (6 dB/oct) high-pass, bilinear. Gentle DC blocker whose passband
    // phase/group-delay is far lower than a 2nd-order Butterworth of the same corner —
    // matches the reference decks, which keep a broad LF bump nearly flat to ~10-15 Hz.
    static DBiquadCoeffs highPass1 (double fs, double freq) noexcept
    {
        freq = nyquistSafeHz (fs, freq);
        const double k = std::tan (kPiD * freq / fs);
        const double n = 1.0 / (1.0 + k);
        return { n, -n, 0.0, (k - 1.0) * n, 0.0 };
    }

    // juce::dsp::IIR makeHighShelf / makeLowShelf (RBJ, alpha = sin(w0)/(2Q)).
    static DBiquadCoeffs shelf (double fs, double freq, double gainDb, double Q, bool high) noexcept
    {
        freq = nyquistSafeHz (fs, freq);
        const double A     = std::pow (10.0, gainDb / 40.0);
        const double w0    = kTwoPiD * freq / fs;
        const double cw    = std::cos (w0), sw = std::sin (w0);
        const double alpha = sw / (2.0 * Q);
        const double sqA2a = 2.0 * std::sqrt (A) * alpha;
        double b0, b1, b2, a0, a1, a2;
        if (high)
        {
            b0 =  A * ((A + 1.0) + (A - 1.0) * cw + sqA2a);
            b1 = -2.0 * A * ((A - 1.0) + (A + 1.0) * cw);
            b2 =  A * ((A + 1.0) + (A - 1.0) * cw - sqA2a);
            a0 =      (A + 1.0) - (A - 1.0) * cw + sqA2a;
            a1 =  2.0 * ((A - 1.0) - (A + 1.0) * cw);
            a2 =      (A + 1.0) - (A - 1.0) * cw - sqA2a;
        }
        else
        {
            b0 =  A * ((A + 1.0) - (A - 1.0) * cw + sqA2a);
            b1 =  2.0 * A * ((A - 1.0) - (A + 1.0) * cw);
            b2 =  A * ((A + 1.0) - (A - 1.0) * cw - sqA2a);
            a0 =      (A + 1.0) + (A - 1.0) * cw + sqA2a;
            a1 = -2.0 * ((A - 1.0) + (A + 1.0) * cw);
            a2 =      (A + 1.0) + (A - 1.0) * cw - sqA2a;
        }
        const double inv = 1.0 / a0;
        return { b0 * inv, b1 * inv, b2 * inv, a1 * inv, a2 * inv };
    }

private:
    DBiquadCoeffs c;
    double z1 = 0.0, z2 = 0.0;
};

//==============================================================================
// 8th-order Chebyshev Type I Anti-Aliasing Filter (verbatim port).
//==============================================================================
class ChebyshevAntiAliasingFilter
{
public:
    static constexpr int NUM_SECTIONS = 4; // 4 biquads = 8th order

    struct BiquadState { float z1 = 0.0f, z2 = 0.0f; };
    struct BiquadCoeffs { float b0 = 1.0f, b1 = 0.0f, b2 = 0.0f; float a1 = 0.0f, a2 = 0.0f; };

    void prepare (double sampleRate, double cutoffHz)
    {
        // This class designs its own Chebyshev sections rather than going through
        // DBiquad, so it applies the shared ceiling itself. Floor first, ceiling
        // last (via the helper): the old order applied the 20 Hz floor AFTER the
        // ceiling, so below fs 44.4 Hz the floor won and handed the design a corner
        // above Nyquist. Identical at every rate at or above that.
        cutoffHz = nyquistSafeHz (sampleRate, std::max (cutoffHz, 20.0));

        constexpr int N = 8;
        constexpr double rippleDb = 0.5;

        const double epsilon = std::sqrt (std::pow (10.0, rippleDb / 10.0) - 1.0);
        const double a = std::asinh (1.0 / epsilon) / N;
        const double sinhA = std::sinh (a);
        const double coshA = std::cosh (a);

        const double C = 2.0 * sampleRate;
        const double Wa = C * std::tan (kPiD * cutoffHz / sampleRate);

        for (int k = 0; k < NUM_SECTIONS; ++k)
        {
            double theta = (2.0 * k + 1.0) * kPiD / (2.0 * N);
            double sigma = -sinhA * std::sin (theta);
            double omega = coshA * std::cos (theta);

            double poleMagSq = sigma * sigma + omega * omega;
            double A = Wa * Wa * poleMagSq;
            double B = 2.0 * (-sigma) * Wa * C;
            double a0 = C * C + B + A;
            double a0_inv = 1.0 / a0;

            coeffs[k].b0 = static_cast<float> (A * a0_inv);
            coeffs[k].b1 = static_cast<float> (2.0 * A * a0_inv);
            coeffs[k].b2 = coeffs[k].b0;
            coeffs[k].a1 = static_cast<float> (2.0 * (A - C * C) * a0_inv);
            coeffs[k].a2 = static_cast<float> ((C * C - B + A) * a0_inv);
        }

        reset();
    }

    void reset() { for (auto& state : states) state = BiquadState{}; }

    float process (float input)
    {
        float signal = input;
        for (int i = 0; i < NUM_SECTIONS; ++i)
            signal = processBiquad (signal, coeffs[i], states[i]);
        if (std::abs (signal) < 1e-15f) signal = 0.0f;
        return signal;
    }

private:
    std::array<BiquadCoeffs, NUM_SECTIONS> coeffs;
    std::array<BiquadState, NUM_SECTIONS> states;

    float processBiquad (float input, const BiquadCoeffs& c, BiquadState& s)
    {
        float output = c.b0 * input + s.z1;
        s.z1 = c.b1 * input - c.a1 * output + s.z2;
        s.z2 = c.b2 * input - c.a2 * output;
        return output;
    }
};

//==============================================================================
// Local2xStage now lives in shared DuskOversampler.hpp (resolves unqualified here).
//==============================================================================

//==============================================================================
// Saturation Split Filter — 2-pole Butterworth lowpass (verbatim).
//==============================================================================
class SaturationSplitFilter
{
public:
    void prepare (double sampleRate, double cutoffHz = 5000.0)
    {
        // Same Nyquist guard as the DBiquad designers: this RBJ lowpass has no
        // cancelling zeros, so an above-Nyquist corner puts both poles outside the
        // unit circle and the split filter diverges on its own (measured |z| = 1.73
        // at a 4 kHz host rate).
        cutoffHz = nyquistSafeHz (sampleRate, cutoffHz);
        const double w0 = 2.0 * kPiD * cutoffHz / sampleRate;
        const double cosw0 = std::cos (w0);
        const double sinw0 = std::sin (w0);
        const double alpha = sinw0 / (2.0 * 0.7071);
        const double a0 = 1.0 + alpha;

        b0 = static_cast<float> (((1.0 - cosw0) / 2.0) / a0);
        b1 = static_cast<float> ((1.0 - cosw0) / a0);
        b2 = b0;
        a1 = static_cast<float> ((-2.0 * cosw0) / a0);
        a2 = static_cast<float> ((1.0 - alpha) / a0);
        reset();
    }

    void reset() { z1 = z2 = 0.0f; }

    float process (float input)
    {
        float output = b0 * input + z1;
        z1 = b1 * input - a1 * output + z2;
        z2 = b2 * input - a2 * output;
        return output;
    }

private:
    float b0 = 1.0f, b1 = 0.0f, b2 = 0.0f;
    float a1 = 0.0f, a2 = 0.0f;
    float z1 = 0.0f, z2 = 0.0f;
};

//==============================================================================
// Tape EQ Filter — first-order time-constant network (verbatim).
//==============================================================================
class TapeEQFilter
{
public:
    void prepare (double sampleRate) { fs = sampleRate; reset(); }
    void reset() { z1 = 0.0f; }
    void setPreEmphasis (float tau_num_us, float tau_den_us) { computeCoefficients (tau_num_us, tau_den_us); }
    void setDeEmphasis  (float tau_num_us, float tau_den_us) { computeCoefficients (tau_num_us, tau_den_us); }

    float processSample (float input)
    {
        float output = b0 * input + z1;
        z1 = b1 * input - a1 * output;
        return output;
    }

private:
    double fs = 44100.0;
    float b0 = 1.0f, b1 = 0.0f, a1 = 0.0f, z1 = 0.0f;

    void computeCoefficients (float tau_num_us, float tau_den_us)
    {
        double tauNum = static_cast<double> (tau_num_us) * 1e-6;
        double tauDen = static_cast<double> (tau_den_us) * 1e-6;
        double T = 1.0 / fs;
        double wNum = 2.0 * tauNum / T;
        double wDen = 2.0 * tauDen / T;
        double num0 = 1.0 + wNum;
        double num1 = 1.0 - wNum;
        double den0 = 1.0 + wDen;
        double den1 = 1.0 - wDen;
        double invDen0 = 1.0 / den0;
        b0 = static_cast<float> (num0 * invDen0);
        b1 = static_cast<float> (num1 * invDen0);
        a1 = static_cast<float> (den1 * invDen0);
    }
};

//==============================================================================
// Phase Smearing Filter — 4 cascaded first-order allpass (verbatim).
//==============================================================================
class PhaseSmearingFilter
{
public:
    static constexpr int NUM_STAGES = 4;

    void prepare (double sampleRate) { currentSampleRate = sampleRate; reset(); }
    void reset() { for (auto& stage : stages) stage.state = 0.0f; }

    void setMachineCharacter (bool isPrecision)
    {
        // LF smear stages (old 60/250 Hz Swiss, 40/150 Hz Classic) are NEUTRALIZED (fully
        // bypassed — no coeff, no z^-1 state): their allpass dispersion put ~5 ms of extra
        // group delay at 30-125 Hz that the reference decks do not have (private calibration analysis GD; +8-14 dB
        // 32 Hz sustain ring on drums, private calibration analysis). Only the HF character stages remain.
        float breakFreqs[NUM_STAGES];
        if (isPrecision) { breakFreqs[0] = 2000.0f; breakFreqs[1] = 8000.0f; }
        else             { breakFreqs[0] = 1200.0f; breakFreqs[1] = 6000.0f; }
        breakFreqs[2] = breakFreqs[3] = 0.0f;   // sentinel: neutral stage

        for (int i = 0; i < NUM_STAGES; ++i)
        {
            if (breakFreqs[i] <= 0.0f)
            {
                stages[i].active = false;
                stages[i].coeff = 0.0f;
                stages[i].state = 0.0f;
                continue;
            }
            // Nyquist guard. tan(pi*f/fs) diverges AT f == fs/2, and the whole band
            // above it is unusable: the coefficient goes below -1, then at f ==
            // 0.75*fs the (tanVal + 1) divisor is exactly 0 (Inf/NaN), then it comes
            // back marginal. The hazard is the entire region past Nyquist, not a
            // narrow neighbourhood of fs/2, so do not relax the ceiling toward 0.49.
            const float bf = static_cast<float> (nyquistSafeHz (currentSampleRate, breakFreqs[i]));
            float tanVal = std::tan (kPiF * bf / static_cast<float> (currentSampleRate));
            stages[i].coeff = (tanVal - 1.0f) / (tanVal + 1.0f);
            stages[i].active = true;
        }
    }

    float processSample (float input)
    {
        float signal = input;
        for (auto& stage : stages)
        {
            if (! stage.active)
                continue;
            float y = stage.coeff * signal + stage.state;
            stage.state = signal - stage.coeff * y;
            signal = y;
        }
        return signal;
    }

private:
    struct AllpassStage { float coeff = 0.0f, state = 0.0f; bool active = false; };
    std::array<AllpassStage, NUM_STAGES> stages;
    double currentSampleRate = 44100.0;
};

//==============================================================================
// Improved Noise Generator (verbatim; RNG made deterministic).
//==============================================================================
struct ImprovedNoiseGenerator
{
    float b0 = 0.0f, b1 = 0.0f, b2 = 0.0f;
    float b3 = 0.0f, b4 = 0.0f, b5 = 0.0f, b6 = 0.0f;

    float scrapeBP_z1 = 0.0f, scrapeBP_z2 = 0.0f;
    float scrapeBP_b0 = 0.0f, scrapeBP_b1 = 0.0f, scrapeBP_b2 = 0.0f;
    float scrapeBP_a1 = 0.0f, scrapeBP_a2 = 0.0f;

    float envelope = 0.0f;
    float envelopeCoeff = 0.999f;
    float tiltState = 0.0f;
    float tiltCoeff = 0.5f;

    std::mt19937 rng;                                        // deterministic (fixed seed)
    std::uniform_real_distribution<float> whiteDist{ -1.0f, 1.0f };

    void setSeed (std::uint32_t s) { rng.seed (s); }

    void prepare (double sampleRate, int tapeSpeed)
    {
        float tiltFreq = (tapeSpeed == 3) ? 500.0f    // 3.75 IPS: darkest noise tilt
                       : (tapeSpeed == 0) ? 800.0f : (tapeSpeed == 1) ? 1500.0f : 3000.0f;
        tiltCoeff = 1.0f - std::exp (-2.0f * kPiF * tiltFreq / static_cast<float> (sampleRate));
        envelopeCoeff = 1.0f - std::exp (-2.0f * kPiF * 100.0f / static_cast<float> (sampleRate));

        // HF-rise "scrape" band; fills the reference hiss rise up to 10 kHz. Nyquist-
        // guarded like every other fixed corner: above Nyquist this RBJ bandpass has
        // unstable poles and the idle hiss would diverge instead of hissing.
        const float fc = static_cast<float> (nyquistSafeHz (sampleRate, 8500.0));
        const float Q  = 1.1f;
        float w0 = 2.0f * kPiF * fc / static_cast<float> (sampleRate);
        float cosw0 = std::cos (w0), sinw0 = std::sin (w0);
        float alpha = sinw0 / (2.0f * Q);
        float a0 = 1.0f + alpha;

        scrapeBP_b0 = (alpha) / a0;
        scrapeBP_b1 = 0.0f;
        scrapeBP_b2 = (-alpha) / a0;
        scrapeBP_a1 = (-2.0f * cosw0) / a0;
        scrapeBP_a2 = (1.0f - alpha) / a0;
        reset();
    }

    void reset()
    {
        b0 = b1 = b2 = b3 = b4 = b5 = b6 = 0.0f;
        scrapeBP_z1 = scrapeBP_z2 = 0.0f;
        envelope = 0.0f;
        tiltState = 0.0f;
    }

    // Signal-independent idle tape hiss (pink + scrape), ~unit RMS; caller scales it.
    float idleHiss() noexcept
    {
        float white = whiteDist (rng);
        b0 = 0.99886f * b0 + white * 0.0555179f;
        b1 = 0.99332f * b1 + white * 0.0750759f;
        b2 = 0.96900f * b2 + white * 0.1538520f;
        b3 = 0.86650f * b3 + white * 0.3104856f;
        b4 = 0.55000f * b4 + white * 0.5329522f;
        b5 = -0.7616f * b5 - white * 0.0168980f;
        float pink = (b0 + b1 + b2 + b3 + b4 + b5 + b6 + white * 0.5362f) * 0.11f;
        b6 = white * 0.115926f;
        tiltState += (pink - tiltState) * tiltCoeff;
        float tilted = pink - tiltState * 0.62f;    // de-emphasise the pink low-mid body; HF rise comes from the scrape band
        float sw = whiteDist (rng);
        float so = scrapeBP_b0 * sw + scrapeBP_z1;
        scrapeBP_z1 = scrapeBP_b1 * sw - scrapeBP_a1 * so + scrapeBP_z2;
        scrapeBP_z2 = scrapeBP_b2 * sw - scrapeBP_a2 * so;
        return tilted + so * 0.42f;                 // more 1-4 kHz scrape energy (worst reference deficit band)
    }
};

//==============================================================================
// Wow & Flutter processor — shared between channels for stereo coherence.
//==============================================================================
class WowFlutterProcessor
{
public:
    std::vector<float> delayBuffer;
    int writeIndex = 0;
    double wowPhase = 0.0;
    double flutterPhase = 0.0;
    float randomPhase = 0.0f;
    std::mt19937 rng;                                       // deterministic (fixed seed)
    std::uniform_real_distribution<float> dist{ -1.0f, 1.0f };

    float randomTarget = 0.0f;         // fast noise -> flutter/scrape band
    float randomCurrent = 0.0f;
    float randomCurrent2 = 0.0f;        // 2nd cascaded pole (steeper flutter->scrape rolloff)
    int randomUpdateCounter = 0;
    float wowRandTarget = 0.0f;         // slow noise -> wow drift band
    float wowRandCurrent = 0.0f;
    int wowRandCounter = 0;
    static constexpr int RANDOM_UPDATE_INTERVAL = 64;

    // Overall pitch-modulation depth per unit wow/flutter amount (in delay samples).
    // Calibrated so mine's 1 kHz FM deviation matches the reference American's Wow & Flutter
    // control AND its modulation *spectrum* (private calibration analysis): the Classic texture is a slow
    // deep smooth drift, so wow (0.1-4 Hz) dominates, flutter (4-30) is secondary, scrape
    // (30-200) is small. The absolute/spectral anchor is Sunbaked (3.75 IPS, wow18/flut12):
    // wow 1.09x / flutter 0.90x / scrape 1.37x of reference, wow peak 0.45 vs 0.50 Hz, FMdev in
    // private calibration analysis tol. TapeMachineDSP.cpp applies a per-speed wfDepthScale (Classic speed curve,
    // 3.25/1.76/1.0/0.68 at 3.75/7.5/15/30 IPS, 15 IPS = 1.0) ON TOP, so the effective depth
    // is speed-dependent like the reference. Re-anchored (2.49/0.389) after the 2026-07-11 spectral
    // RESHAPE (wow slowed to peak ~0.5 Hz; flutter given a steeper 2-pole rolloff so scrape is
    // no longer hot) dropped raw FMdev ~4.6x. NOTE: scale the OVERALL depth here, not the *4
    // random-walk boosts — the boosts set the noise:sine ratio that keeps the modulation
    // aperiodic (low AM "pulsing", periodicity ~0); shrinking them would let the sine dominate.
    static constexpr float kWowDepth     = 2.490f;   // re-anchored after spectral reshape
    static constexpr float kFlutterDepth = 0.389f;   // re-anchored after spectral reshape

    int oversamplingFactor = 1;
    float smoothingAlpha = 0.01f;      // 13 Hz, applied as 2 cascaded poles (flutter band; steep scrape rolloff)
    float wowSmoothingAlpha = 0.001f;  // ~2 Hz one-pole (wow band)

    void setSeed (std::uint32_t s) { rng.seed (s); }

    // maxSampleRate sizes the buffer once so OS-factor changes never reallocate (only re-zero).
    void prepare (double sampleRate, int osFactor, double maxSampleRate)
    {
        oversamplingFactor = std::max (1, osFactor);

        smoothingAlpha    = 1.0f - std::exp (-2.0f * kPiF * 13.0f / static_cast<float> (sampleRate));
        wowSmoothingAlpha = 1.0f - std::exp (-2.0f * kPiF *  2.0f / static_cast<float> (sampleRate));

        static constexpr double MIN_SAMPLE_RATE = 8000.0;
        static constexpr double MAX_SAMPLE_RATE = 768000.0;
        static constexpr double MAX_DELAY_SECONDS = 0.05;

        if (maxSampleRate <= 0.0 || !std::isfinite (maxSampleRate))
            maxSampleRate = 44100.0;

        maxSampleRate = std::clamp (maxSampleRate, MIN_SAMPLE_RATE, MAX_SAMPLE_RATE);

        double bufferSizeDouble = maxSampleRate * MAX_DELAY_SECONDS;

        static constexpr size_t MIN_BUFFER_SIZE = 64;
        static constexpr size_t MAX_BUFFER_SIZE = 65536;

        size_t bufferSize = static_cast<size_t> (bufferSizeDouble);
        bufferSize = std::clamp (bufferSize, MIN_BUFFER_SIZE, MAX_BUFFER_SIZE);

        if (delayBuffer.size() != bufferSize)
            delayBuffer.assign (bufferSize, 0.0f);          // (re)allocate — setup thread only
        else
            std::fill (delayBuffer.begin(), delayBuffer.end(), 0.0f);

        writeIndex = 0;
        wowRandCounter = 0;
        randomUpdateCounter = 0;
        wowPhase = 0.0;
        flutterPhase = 0.0;
        randomPhase = 0.0f;
        wowRandCurrent = wowRandTarget = 0.0f;
        randomCurrent = randomCurrent2 = randomTarget = 0.0f;
    }

    float calculateModulation (float wowAmount, float flutterAmount,
                               float wowRate, float flutterRate, double sampleRate)
    {
        if (! std::isfinite (sampleRate) || sampleRate <= 0.0) sampleRate = 44100.0;

        const float osScale = static_cast<float> (oversamplingFactor);
        const double safeSampleRate = std::max (1.0, sampleRate);

        // Real tape W&F is NOT a pure sine: wow is a quasi-periodic capstan drift and
        // flutter is random (scrape). A pure-sine modulation makes the pitch swing at one
        // fixed rate -> a visible periodic "pulse" on a test tone that the reference (random
        // wobble) doesn't have. So drive the delay mostly with band-limited NOISE (a random
        // walk), keeping only a small residual sine for the periodic capstan component.
        // The modulation SPECTRUM is shaped to the reference Classic (slow deep smooth drift):
        //   wow  band (0.1-4 Hz):  sample-hold @ ~wowRate*2.5 + a 2 Hz one-pole -> peak ~0.5 Hz.
        //   flut band (4-30 Hz):   randomCurrent2 = two cascaded 13 Hz poles -> populates 4-30
        //                          but rolls off -12 dB/oct so the scrape band (30-200) stays
        //                          low (a single one-pole was ~9x too hot in 30-200 Hz).
        // safeSampleRate is already the oversampled rate (caller passes currentOsRate and this
        // runs once per OS sample), so no extra oversamplingFactor scale here.
        const int wowInterval = std::max (1, (int) (safeSampleRate
                              / std::max (1.0, (double) wowRate * 2.5)));
        if (++wowRandCounter >= wowInterval) { wowRandCounter = 0; wowRandTarget = dist (rng); }
        wowRandCurrent += (wowRandTarget - wowRandCurrent) * wowSmoothingAlpha;

        const int scaledInterval = RANDOM_UPDATE_INTERVAL * oversamplingFactor;
        if (++randomUpdateCounter >= scaledInterval) { randomUpdateCounter = 0; randomTarget = dist (rng); }
        randomCurrent  += (randomTarget  - randomCurrent)  * smoothingAlpha;
        randomCurrent2 += (randomCurrent - randomCurrent2) * smoothingAlpha;

        // Random walks have a smaller RMS than a unit sine, so boost them to keep the same
        // overall depth (the wow/flutter AMOUNT still maps to the same pitch deviation).
        const float wowSine  = static_cast<float> (std::sin (wowPhase));
        const float flutSine = static_cast<float> (std::sin (flutterPhase));
        const float wowMod     = (0.65f * wowRandCurrent * 4.0f + 0.35f * wowSine)
                               * wowAmount * kWowDepth * osScale;
        const float flutterMod = (0.85f * randomCurrent2 * 4.0f + 0.15f * flutSine)
                               * flutterAmount * kFlutterDepth * osScale;

        wowPhase += 2.0 * kPiD * wowRate / safeSampleRate;
        if (wowPhase > 2.0 * kPiD) wowPhase -= 2.0 * kPiD;
        flutterPhase += 2.0 * kPiD * flutterRate / safeSampleRate;
        if (flutterPhase > 2.0 * kPiD) flutterPhase -= 2.0 * kPiD;

        return wowMod + flutterMod;
    }

    // What the line is late by with nothing modulating it, in samples at the host's rate:
    // the latency reported counts it, so the line is in the path with wow and flutter at 0
    // as well (delayOnly below).
    static constexpr int kBaseDelay = 20;

    // The line without modulation: the input of kBaseDelay host samples ago, to the bit.
    // Written the same way as below, so that wow and flutter turned up find the programme.
    float delayOnly (float input) noexcept
    {
        if (delayBuffer.empty()) return input;
        if (writeIndex < 0 || writeIndex >= static_cast<int> (delayBuffer.size())) writeIndex = 0;
        delayBuffer[writeIndex] = input;
        const int bufferSize = static_cast<int> (delayBuffer.size());
        const int delaySamples = std::max (2, std::min (kBaseDelay * oversamplingFactor, bufferSize - 3));
        const int readIndex = writeIndex - delaySamples;
        const float output = delayBuffer[readIndex < 0 ? readIndex + bufferSize : readIndex];
        if (++writeIndex >= bufferSize) writeIndex = 0;
        return output;
    }

    float processSample (float input, float modulationSamples)
    {
        if (delayBuffer.empty()) return input;
        const int bufferSize = static_cast<int> (delayBuffer.size());
        if (writeIndex < 0 || writeIndex >= bufferSize) writeIndex = 0;

        delayBuffer[writeIndex] = input;

        float baseDelay = static_cast<float> (kBaseDelay * oversamplingFactor);
        float totalDelay = baseDelay + modulationSamples;

        totalDelay = std::max (2.5f, std::min (totalDelay, static_cast<float> (bufferSize - 3)));

        int delaySamples = static_cast<int> (totalDelay);
        float frac = totalDelay - static_cast<float> (delaySamples);

        // 4-point cubic (Catmull-Rom) fractional-delay interpolation. The old first-order
        // allpass with a frac clamp of [0.1,0.9] could not represent fractional delays near
        // the integer boundaries, so as the wow/flutter swept the delay across each integer
        // sample the interpolation stuck then jumped — a PERIODIC amplitude ripple ("pulsing"
        // AM synced to the wow rate) that real tape W&F (pure pitch/FM) does not have. Cubic
        // is stateless, unclamped and continuous across integer crossings -> no AM artifact.
        // The delay clamp keeps all four indices at most one wrap away.
        const int readIndex = writeIndex - delaySamples;
        const int i1 = readIndex < 0 ? readIndex + bufferSize : readIndex; // t=0
        const int i0 = i1 + 1 == bufferSize ? 0 : i1 + 1;                  // newer neighbour
        const int i2 = i1 == 0 ? bufferSize - 1 : i1 - 1;                  // t=1 (older)
        const int i3 = i2 == 0 ? bufferSize - 1 : i2 - 1;                  // older neighbour
        const float p0 = delayBuffer[i0], p1 = delayBuffer[i1];
        const float p2 = delayBuffer[i2], p3 = delayBuffer[i3];
        const float t = frac;
        const float a = -0.5f * p0 + 1.5f * p1 - 1.5f * p2 + 0.5f * p3;
        const float b =  p0 - 2.5f * p1 + 2.0f * p2 - 0.5f * p3;
        const float c = -0.5f * p0 + 0.5f * p2;
        const float output = ((a * t + b) * t + c) * t + p1;

        if (++writeIndex == bufferSize) writeIndex = 0;
        return output;
    }
};

//==============================================================================
// Playback head frequency response.
//==============================================================================
class PlaybackHeadResponse
{
public:
    void prepare (double sampleRate)
    {
        currentSampleRate = sampleRate;
        constexpr float targetCutoff = 740.0f;
        resonanceCoeff = 1.0f - std::exp (-2.0f * kPiF * targetCutoff / static_cast<float> (sampleRate));
        reset();
    }

    void reset()
    {
        std::fill (gapDelayLine.begin(), gapDelayLine.end(), 0.0f);
        gapDelayIndex = 0;
        resonanceState1 = 0.0f;
        resonanceState2 = 0.0f;
    }

    int gapDelaySamples (float gapWidth, float speed) const noexcept
    {
        const float speedCmPerSec = speed >= 3.0f ? 9.525f       // 3.75 IPS
                            : (speed == 0 ? 19.05f : (speed == 1 ? 38.1f : 76.2f));
        const float delayMs = (gapWidth * 0.0001f) / speedCmPerSec * 1000.0f;
        const float samples = delayMs * 0.001f * static_cast<float> (currentSampleRate);
        return static_cast<int> (std::min (samples, static_cast<float> (gapDelayLine.size() - 1)));
    }

    float process (float input, int delaySamples) noexcept
    {
        gapDelayLine[static_cast<size_t> (gapDelayIndex)] = input;

        int readIndex = (gapDelayIndex - delaySamples + static_cast<int> (gapDelayLine.size())) % static_cast<int> (gapDelayLine.size());
        float delayedSignal = gapDelayLine[static_cast<size_t> (readIndex)];

        gapDelayIndex = (gapDelayIndex + 1) % static_cast<int> (gapDelayLine.size());

        float gapEffect = input * 0.98f + delayedSignal * 0.02f;

        resonanceState1 += (gapEffect - resonanceState1) * resonanceCoeff;
        resonanceState2 += (resonanceState1 - resonanceState2) * resonanceCoeff;

        float resonanceBoost = (resonanceState1 - resonanceState2) * 0.15f;
        return gapEffect + resonanceBoost;
    }

private:
    std::array<float, 64> gapDelayLine{};
    int gapDelayIndex = 0;
    float resonanceState1 = 0.0f;
    float resonanceState2 = 0.0f;
    float resonanceCoeff = 0.1f;
    double currentSampleRate = 44100.0;
};

//==============================================================================
// Fast sine approximation used by MotorFlutter.
//==============================================================================
inline float fastSin (float x)
{
    if (! std::isfinite (x)) return 0.0f;
    constexpr float pi = 3.14159265f;
    constexpr float twoPi = 6.28318530f;
    // MotorFlutter already wraps its phases; fmod only changes values at or
    // beyond a full turn (including a phase that rounded up to twoPi).
    if (std::abs (x) >= twoPi) x = std::fmod (x, twoPi);
    if (x > pi) x -= twoPi;
    else if (x < -pi) x += twoPi;
    constexpr float B = 4.0f / pi;
    constexpr float C = -4.0f / (pi * pi);
    return B * x + C * x * std::abs (x);
}

//==============================================================================
// Capstan/motor flutter (verbatim; deterministic RNG).
//==============================================================================
class MotorFlutter
{
public:
    void setSeed (std::uint32_t s) { rng.seed (s); }

    void prepare (double sr, int osFactor = 1)
    {
        sampleRate = sr;
        oversamplingFactor = std::max (1, osFactor);
        inc1 = phaseIncrement (50.0f, sampleRate);
        inc2 = phaseIncrement (15.0f, sampleRate);
        inc3 = phaseIncrement (3.0f, sampleRate);
        osScale = static_cast<float> (oversamplingFactor);
        sqrtOsScale = std::sqrt (osScale);
        reset();
    }

    void reset() { phase1 = 0.0; phase2 = 0.0; phase3 = 0.0; }

    float calculateFlutter (float motorQuality)
    {
        if (motorQuality < 0.001f) return 0.0f;

        phase1 += inc1; phase2 += inc2; phase3 += inc3;
        if (phase1 > kTwoPiF) phase1 -= kTwoPiF;
        if (phase2 > kTwoPiF) phase2 -= kTwoPiF;
        if (phase3 > kTwoPiF) phase3 -= kTwoPiF;

        float baseFlutter = motorQuality * 0.0004f * osScale;

        float motorComponent = fastSin (static_cast<float> (phase1)) * baseFlutter * 0.3f;
        float bearingComponent = fastSin (static_cast<float> (phase2)) * baseFlutter * 0.5f;
        float eccentricityComponent = fastSin (static_cast<float> (phase3)) * baseFlutter * 0.2f;

        float randomComponent = jitter (rng) * baseFlutter * 0.1f / sqrtOsScale;

        return motorComponent + bearingComponent + eccentricityComponent + randomComponent;
    }

private:
    // Phase advance per call of a component at `hz`.
    static float phaseIncrement (float hz, double rate) noexcept
    {
        return kTwoPiF * hz / static_cast<float> (rate);
    }

    double phase1 = 0.0, phase2 = 0.0, phase3 = 0.0;
    double sampleRate = 44100.0;
    int oversamplingFactor = 1;
    // Set by prepare(); until then they follow from the two defaults above.
    float inc1 = phaseIncrement (50.0f, sampleRate);
    float inc2 = phaseIncrement (15.0f, sampleRate);
    float inc3 = phaseIncrement (3.0f, sampleRate);
    float osScale = static_cast<float> (oversamplingFactor);
    float sqrtOsScale = std::sqrt (osScale);
    std::mt19937 rng;                                       // deterministic (fixed seed)
    std::uniform_real_distribution<float> jitter{ -1.0f, 1.0f };
};

//==============================================================================
// TapeCore — per-channel tape emulation (direct port of ImprovedTapeEmulation).
//==============================================================================
class TapeCore
{
public:
    enum TapeMachine { Swiss = 0, American };
    // 3.75 IPS appended (idx 3) NOT inserted — every switch(speed) and the harness
    // assume 0/1/2 = 7.5/15/30. American-only; non-standard on the Swiss.
    enum TapeSpeed   { Speed_7_5_IPS = 0, Speed_15_IPS, Speed_30_IPS, Speed_3_75_IPS };
    enum TapeType    { FormulaClassic = 0, FormulaHighOutput, FormulaModern, FormulaVintage };
    enum EQStandard  { NAB = 0, CCIR };   // both reference decks expose only NAB/CCIR (no AES)
    enum SignalPath  { Repro = 0, Sync, Input, Thru };

    // What the latency reported counts beyond the samples the path is late by: see
    // m_inputPathLine.
    static constexpr float kPathDelaySec = 0.000104f;
    static constexpr float kInputPathMoreSec = 0.00003f;

    TapeCore() { reset(); }

    // seedBase distinguishes L/R RNG streams so noise/flutter are decorrelated.
    void setSeeds (std::uint32_t seedBase)
    {
        improvedNoiseGen.setSeed (seedBase + 1u);
        perChannelWowFlutter.setSeed (seedBase + 2u);
        motorFlutter.setSeed (seedBase + 3u);
    }

    // osRate/osFactor = oversampled rate/factor; maxOsRate sizes the wow/flutter buffer.
    void prepare (double osRate, int osFactor, double maxOsRate)
    {
        if (! std::isfinite (osRate) || osRate <= 0.0) osRate = 44100.0;
        if (osFactor < 1) osFactor = 1;

        currentSampleRate = osRate;
        currentOversamplingFactor = osFactor;
        baseSampleRate = osRate / static_cast<double> (osFactor);
        const int factor = std::min (osFactor, kLargestFactor);
        m_inputPathDelay = kStagesDelay + WowFlutterProcessor::kBaseDelay * factor
                         + std::clamp (static_cast<int> (std::lround (static_cast<double> (kInputPathMoreSec) * baseSampleRate)) * factor,
                                       0, kInputPathMoreMost);
        m_humPhaseInc = 2.0f * kPiF * 60.0f / static_cast<float> (currentSampleRate);

        double antiAliasingCutoff = baseSampleRate * 0.45;
        antiAliasingFilter.prepare (osRate, antiAliasingCutoff);

        preEmphasisEQ.prepare (osRate);
        deEmphasisEQ.prepare (osRate);
        phaseSmear.prepare (osRate);
        improvedNoiseGen.prepare (osRate, 1);
        softClipSplitFilter.prepare (osRate, 5000.0);

        perChannelWowFlutter.prepare (osRate, osFactor, maxOsRate);

        playbackHead.prepare (osRate);
        motorFlutter.prepare (osRate, osFactor);

        reset();

        // The safeFreq lambda that used to wrap every corner below is gone: DBiquad's
        // designers now clamp internally at the same 0.45 ceiling, so wrapping the
        // call sites as well was a second ceiling that could drift out of step with
        // the first. The old lambda narrowed the ceiling to float before comparing,
        // so the two can differ by an ulp, but only at host rates below 17.8 kHz
        // where these corners actually reach the ceiling.
        headBumpFilter.setCoeffs (DBiquad::peak (osRate, 60.0, 3.0, 1.5));
        hfLossFilter1.setCoeffs  (DBiquad::lowPass (osRate, 16000.0, 0.707));
        hfLossFilter2.setCoeffs  (DBiquad::shelf (osRate, 10000.0, -2.0, 0.5, true));
        gapLossFilter.setCoeffs  (DBiquad::shelf (osRate, 12000.0, -1.5, 0.707, true));
        headWidthFilter.setCoeffs (DBiquad::peak (osRate, 7500.0, 0.0, 0.9)); // neutral until updateFilters
        driveHfShelf.setCoeffs   (DBiquad::shelf (osRate, 2500.0, 0.0, 0.5, true)); // neutral until setDriveHfComp
        levelHfShelf.setCoeffs   (DBiquad::shelf (osRate, 7900.0, 0.0, 0.45, true)); // neutral until setLevelComp
        levelLfShelf.setCoeffs   (DBiquad::peak  (osRate,   32.0, 0.0, 1.4)); // neutral until setLevelComp
        presetLevelHmfPeak.setCoeffs (DBiquad::peak  (osRate, 6300.0,  0.0, 1.0));
        presetLevelHfShelf.setCoeffs (DBiquad::shelf (osRate, 11000.0, 0.0, 0.7, true));
        // The two lines above reinstalled NEUTRAL preset-EQ coeffs. Invalidate the rebuild
        // cache so the next setPresetLevelEq() re-applies the active preset correction (at the
        // new fs) even when the preset params are unchanged — otherwise its "hmfDb/hfDb changed"
        // guard sees identical values against the stale cache and leaves the filters neutral,
        // silently dropping the correction until a parameter finally changes.
        presetLevelLastHmf = presetLevelLastHf = 999.0f;
        // Same lifecycle for the program-keyed pair: prepare() rebuilds at the new fs but does
        // NOT reinstall prog coeffs, so invalidate the rebuild cache too — otherwise the next
        // setProgEq()'s "hmfDb/hfDb changed" guard sees unchanged trims against the stale cache
        // and leaves progHmfPeak/progHfShelf on the OLD sample rate's coeffs.
        progLastHmf = progLastHf = 999.0f;
        reproLfShelf.setCoeffs   (DBiquad::shelf (osRate,   80.0, 0.0, 0.5, false)); // 4-band repro EQ, neutral until setReproEq
        reproLmfPeak.setCoeffs   (DBiquad::peak  (osRate,  160.0, 0.0, 0.9));
        reproHmfPeak.setCoeffs   (DBiquad::peak  (osRate, 5000.0, 0.0, 0.8));
        reproHfShelf.setCoeffs   (DBiquad::shelf (osRate, 9000.0, 0.0, 0.5, true));
        reproSubBellPeak.setCoeffs (DBiquad::peak (osRate, 31.0, 0.0, 2.5)); reproSubBellActive = false; // neutral until setReproEq
        reproSubBellLast = 999.0f;   // invalidate rebuild cache (same fs-staleness fix as progLast above)
        slowModernPresencePeak.setCoeffs (DBiquad::peak (osRate,
            2700.0, 0.0, 1.6));
        transformerLfShelf.setCoeffs (DBiquad::shelf (osRate, 48.0, 0.0, 0.7, false)); // neutral until setTransformerOff
        // Emphasis-rebalance G / 1-G pair — neutral defaults; updateFilters sets the per-machine values.
        emphLfPre.setCoeffs  (DBiquad::shelf (osRate, 150.0, 0.0, 0.5, false));
        emphHfPre.setCoeffs  (DBiquad::peak  (osRate, 5000.0, 0.0, 2.0));
        emphHfPost.setCoeffs (DBiquad::peak  (osRate, 5000.0, 0.0, 2.0));
        emphLfPost.setCoeffs (DBiquad::shelf (osRate, 150.0, 0.0, 0.5, false));
        aliasHfPre.setCoeffs  (DBiquad::shelf (osRate, 12000.0, 0.0, 0.7, true));
        aliasHfPost.setCoeffs (DBiquad::shelf (osRate, 12000.0, 0.0, 0.7, true));
        // Explicit 0.45 cap, same reason as recordHeadCutoff below: biasFilter is the
        // SHARED Biquad, whose ceiling is 0.4998, not this core's 0.45. Practical
        // impact is nil because updateFilters overwrites these coeffs on the first
        // processed block, but leaving it uncapped would make this file state a rule
        // (shared-Biquad sites keep an explicit cap) that it then breaks ten lines up.
        biasFilter.setCoeffs     (Biquad::shelf (osRate,
            std::min (8000.0f, static_cast<float> (osRate * kTapeDesignFreqRatio)),
            2.0f, 0.707f, true));
        dcBlocker.setCoeffs      (DBiquad::highPass1 (osRate, 18.0));

        // recordHeadCutoff keeps an EXPLICIT 0.45 cap rather than leaning on the
        // designer clamp, and that is deliberate, not a leftover: these two filters
        // are the SHARED duskaudio::Biquad, whose ceiling is 0.4998, not 0.45.
        // Dropping the cap here would raise the record-head corner from 0.45 to
        // 0.4998 of osRate wherever 20 kHz exceeds it (host rates below 22.2 kHz),
        // which changes the voicing at 22.05 kHz. The cap is part of the tuning; the
        // shared designer's clamp is only a stability backstop underneath it.
        recordHeadCutoff = std::min (20000.0f, static_cast<float> (osRate * kTapeDesignFreqRatio));
        recordHeadFilter1.setCoeffs (Biquad::lowPass (osRate, recordHeadCutoff, 1.3066f));
        recordHeadFilter2.setCoeffs (Biquad::lowPass (osRate, recordHeadCutoff, 0.5412f));

        preEmphasisEQ.setPreEmphasis (125.0f, 50.0f);
        deEmphasisEQ.setDeEmphasis   (50.0f, 125.0f);
        phaseSmear.setMachineCharacter (true);

        // Force a full updateFilters() next processSample so machine coefficients
        // replace these neutral defaults and the noise generator sees the new rate.
        m_filterCacheValid = false;
        m_noiseCacheValid = false;
    }

    void reset()
    {
        m_filterCacheValid = false;
        headBumpFilter.reset(); hfLossFilter1.reset(); hfLossFilter2.reset();
        gapLossFilter.reset(); biasFilter.reset(); dcBlocker.reset();
        headWidthFilter.reset(); driveHfShelf.reset(); levelHfShelf.reset(); levelLfShelf.reset();
        driveHfLastDb = levelHfLastDb = levelLfLastDb = 999.0f;
        reproEqLastDb.fill (999.0f);
        presetLevelHmfPeak.reset(); presetLevelHfShelf.reset();
        progHmfPeak.reset(); progHfShelf.reset();
        progLfShelf.reset(); progLfLastDb = 999.0f; progLfConfigured = false;
        for (auto& band : sustainedEq) band.reset();
        sustainedEqDb.fill (0.0f);
        sustainedEqActive = false;
        reproLfShelf.reset(); reproLmfPeak.reset(); reproHmfPeak.reset(); reproHfShelf.reset();
        reproSubBellPeak.reset();
        transformerLastDb = 999.0f;
        slowModernLowMid.reset(); slowModernPresencePeak.reset();
        transformerLfShelf.reset();
        emphLfPre.reset(); emphHfPre.reset(); emphHfPost.reset(); emphLfPost.reset();
        aliasHfPre.reset(); aliasHfPost.reset();
        recordHeadFilter1.reset(); recordHeadFilter2.reset();
        antiAliasingFilter.reset();
        softClipSplitFilter.reset();
        preEmphasisEQ.reset(); deEmphasisEQ.reset(); phaseSmear.reset();
        improvedNoiseGen.reset();

        if (! perChannelWowFlutter.delayBuffer.empty())
            std::fill (perChannelWowFlutter.delayBuffer.begin(), perChannelWowFlutter.delayBuffer.end(), 0.0f);
        perChannelWowFlutter.writeIndex = 0;
        perChannelWowFlutter.wowRandCounter = 0;
        perChannelWowFlutter.randomUpdateCounter = 0;
        perChannelWowFlutter.wowPhase = 0.0;
        perChannelWowFlutter.flutterPhase = 0.0;
        perChannelWowFlutter.randomPhase = 0.0f;
        perChannelWowFlutter.wowRandCurrent = perChannelWowFlutter.wowRandTarget = 0.0f;
        perChannelWowFlutter.randomCurrent = perChannelWowFlutter.randomCurrent2 = perChannelWowFlutter.randomTarget = 0.0f;

        playbackHead.reset(); motorFlutter.reset();
        m_reproGapDelay = m_syncGapDelay = 0;
        m_limPrev = 0.0f; m_shaperPrev = 0.0f;
        m_limAdValid = false; m_adSource = AdSource::None;
        m_lim2x.reset(); m_shaper2x.reset();
        m_inputPathLine.fill (0.0f);    // where it is written next does not matter in an empty line
        crosstalkBuffer = 0.0f;
        m_humPhase = 0.0f;
    }

    // Drive-linked HF restore. The memoryless waveshaper compresses HF as it is
    // driven (measured: ~-2.7 dB @10-15k at +8 dB drive, Swiss); the reference models the
    // opposite — a record HF EQ that BRIGHTENS with level. A post-shaper high-shelf
    // whose gain tracks drive^2 cancels the compression so hot presets stay bright.
    // gainDb 0 (reference drive: inGain 0 @ +6 cal) => neutral => reference unchanged.
    // Block-rate: set once per processBlock from the drive, then applied per sample.
    void setDriveHfComp (float gainDb) noexcept
    {
        if (gainDb == driveHfLastDb) return;
        driveHfLastDb = gainDb;
        const bool active = std::abs (gainDb) > 1.0e-6f;
        if (active != driveHfActive)
            driveHfShelf.reset();
        driveHfActive = active;
        if (active)
            driveHfShelf.setCoeffs (DBiquad::shelf (currentSampleRate, 2500.0, gainDb, 0.5, true));
    }

    // Signal-level FR compensation. Above the -12 dBFS reference operating level the
    // memoryless tape core's FR drifts vs the reference: the HF droops (waveshaper HF
    // compression) and the deep lows thicken (rel-1k). Measured mine-minus-reference at 0 dBFS
    // (~0 at/below -12): HF ~-5 dB @8-15k, LF ~+3 (Swiss)/+5 (Classic) dB @30 Hz. Two
    // level-keyed filters cancel it: an HF high-shelf RESTORE (~5.5 kHz corner — the droop
    // is small at 3-5 kHz but ~5 dB by 8 kHz, so a 5.5 kHz corner balances 3k..15k better
    // than the 2.5 kHz preset-restore shelf) and a narrow LF CUT peak (~32 Hz — the LF
    // excess is a narrow feature near 30 Hz, so a bell beats a low-shelf that would over-cut
    // 50-100 Hz). Kept SEPARATE from driveHfShelf so the preset-static HF restore (2.5 kHz)
    // is untouched and every factory-preset FR fit stays valid. hfDb 0 + lfDb 0 (flux <=
    // -12 dBFS) => both neutral => reference/preset FR unchanged. Block-rate; the caller
    // pre-smooths the gains (fast-attack one-pole) so the coeffs never step on a transient.
    void setLevelComp (TapeMachine machine, float hfDb, float lfDb) noexcept
    {
        if (machine == levelLastMachine && hfDb == levelHfLastDb && lfDb == levelLfLastDb) return;
        levelLastMachine = machine;
        levelHfLastDb = hfDb;
        levelLfLastDb = lfDb;
        // Per-machine shelf geometry selected HERE (block start), not in the lazy
        // updateFilters() inside processSample: after a machine change the first block's
        // coeffs would otherwise be built from the previous machine's geometry. The
        // American's HF droop is deeper at 8 kHz+ and near-flat at 3-5 kHz, so it uses
        // a steeper, higher-Q shelf than the Swiss's broad one; LF cut is slightly narrower.
        double hfFc, hfQ, lfFc, lfQ;
        if (machine == Swiss) { hfFc = 7900.0; hfQ = 0.45; lfFc = 32.0; lfQ = 1.4; }
        else                     { hfFc = 6000.0; hfQ = 0.55; lfFc = 30.0; lfQ = 1.6; }
        const double fs = currentSampleRate > 0.0 ? currentSampleRate : 96000.0;
        // Neutral HF compensation (0 dB — always so on the Swiss, where kLevelHfSwiss
        // == 0): a 0 dB shelf is an identity transfer function but a TDF-II biquad still
        // holds z1/z2, so a prior American shelf state would linger as a decaying
        // transient after a machine switch. Reset it so it can't remain active. Nonzero
        // HF keeps normal (stateful) shelf processing.
        const bool hfActive = std::abs (hfDb) > 1.0e-6f;
        const bool lfActive = std::abs (lfDb) > 1.0e-6f;
        if (hfActive != levelHfActive)
            levelHfShelf.reset();
        if (lfActive != levelLfActive)
            levelLfShelf.reset();
        levelHfActive = hfActive;
        levelLfActive = lfActive;
        if (hfActive) levelHfShelf.setCoeffs (DBiquad::shelf (fs, hfFc, hfDb, hfQ, true));
        if (lfActive) levelLfShelf.setCoeffs (DBiquad::peak  (fs, lfFc, lfDb, lfQ));
    }

    // Factory-preset correction for response changes above the -12 dBFS calibration
    // anchor. Keep the filter coefficients fixed at the preset's full correction and
    // crossfade dry/wet with levelFactor; modulating a cutting biquad's coefficients at
    // block rate stores release energy and can brighten decays instead of attenuating them.
    // A zero/zero preset bypasses both filters exactly, preserving the original path.
    void setPresetLevelEq (float hmfDb, float hfDb, float hmfMix, float hfMix) noexcept
    {
        presetLevelHmfMix = std::clamp (hmfMix, 0.0f, 1.0f);
        presetLevelHfMix = std::clamp (hfMix, 0.0f, 1.0f);
        const bool configured = (hmfDb != 0.0f || hfDb != 0.0f);
        if (! configured)
        {
            if (presetLevelEqConfigured)
            {
                presetLevelHmfPeak.reset();
                presetLevelHfShelf.reset();
                presetLevelLastHmf = presetLevelLastHf = 999.0f;
            }
            presetLevelEqConfigured = false;
            return;
        }
        if (hmfDb != presetLevelLastHmf || hfDb != presetLevelLastHf)
        {
            const double fs = currentSampleRate > 0.0 ? currentSampleRate : 96000.0;
            presetLevelHmfPeak.reset();
            presetLevelHfShelf.reset();
            presetLevelHmfPeak.setCoeffs (DBiquad::peak  (fs, 6300.0, static_cast<double> (hmfDb), 1.0));
            presetLevelHfShelf.setCoeffs (DBiquad::shelf (fs, 11000.0, static_cast<double> (hfDb), 0.7, true));
            presetLevelLastHmf = hmfDb;
            presetLevelLastHf = hfDb;
        }
        presetLevelEqConfigured = true;
    }

    // Program-keyed above-anchor correction (Phase C wall-breaker). SAME fixed-coeff /
    // level-crossfade idiom as setPresetLevelEq (identical 6.3 kHz peak + 11 kHz shelf
    // geometry), but the mix is driven by the PROGRAM-BAND (500 Hz low-corner) envelope
    // factor instead of the broadband one: a lone 1 kHz THD tone is LP-attenuated below the
    // -12 anchor => progFactor 0 => mix 0 => the crossfade is EXACTLY dry => THD byte-identical
    // BY CONSTRUCTION (the broadband trim ate the shaper-born harmonics; this cannot). A
    // zero/zero preset skips both filters exactly (progEqConfigured false), preserving the path.
    void setProgEq (float hmfDb, float hfDb, float hmfMix, float hfMix) noexcept
    {
        progHmfMix = std::clamp (hmfMix, 0.0f, 1.0f);
        progHfMix = std::clamp (hfMix, 0.0f, 1.0f);
        const bool configured = (hmfDb != 0.0f || hfDb != 0.0f);
        if (! configured)
        {
            if (progEqConfigured)
            {
                progHmfPeak.reset();
                progHfShelf.reset();
                progLastHmf = progLastHf = 999.0f;
            }
            progEqConfigured = false;
            return;
        }
        if (hmfDb != progLastHmf || hfDb != progLastHf)
        {
            const double fs = currentSampleRate > 0.0 ? currentSampleRate : 96000.0;
            progHmfPeak.reset();
            progHfShelf.reset();
            progHmfPeak.setCoeffs (DBiquad::peak  (fs, 6300.0, static_cast<double> (hmfDb), 1.0));
            progHfShelf.setCoeffs (DBiquad::shelf (fs, 11000.0, static_cast<double> (hfDb), 0.7, true));
            progLastHmf = hmfDb;
            progLastHf = hfDb;
        }
        progEqConfigured = true;
    }

    // Fixed deep-sub bloom shape (low-shelf); per-preset GAIN comes from progLfTrim (the reference
    // bloom magnitude varies per preset, not cleanly per speed).
    static constexpr double kProgLfFc = 33.0;   // low-shelf corner (Hz)
    static constexpr double kProgLfQ  = 0.5;    // shelf Q

    // Program-keyed deep-sub bloom band (EAR-GREEN campaign). The reference decks thicken the deep
    // sub (25-50 Hz) on program hotter than the -12 anchor (a tape LF enhancement mine lacked =>
    // hot presets read thin/bright; measured reference pink-minus-sweep @25 Hz ~= +5 dB @15 IPS,
    // +3.6 @7.5 IPS, ~0 @30 IPS). SAME fixed-coeff / progFactor-crossfade idiom as setProgEq: a lone
    // 1 kHz THD/alias tone and the -12 dBFS FR sweep read progFactor 0 => mix 0 => EXACTLY dry =>
    // THD/FR/alias byte-identical BY CONSTRUCTION. lfDb 0 (30 IPS, Thru, all clean presets) => exact
    // bypass. Gain is per-preset data (progLfTrim), fitted on program pink.
    void setProgLf (float lfDb, float lfMix) noexcept
    {
        progLfMix = std::clamp (lfMix, 0.0f, 1.0f);
        const bool configured = (lfDb != 0.0f);
        if (! configured)
        {
            if (progLfConfigured)
            {
                progLfShelf.reset();
                progLfLastDb = 999.0f;
            }
            progLfConfigured = false;
            return;
        }
        if (lfDb != progLfLastDb)
        {
            const double fs = currentSampleRate > 0.0 ? currentSampleRate : 96000.0;
            progLfShelf.reset();
            progLfShelf.setCoeffs (DBiquad::shelf (fs, kProgLfFc, static_cast<double> (lfDb), kProgLfQ, false));
            progLfLastDb = lfDb;
        }
        progLfConfigured = true;
    }

    // Playback contour for upper harmonics on bass and low-mid material.
    // Filter coefficients stay fixed while the dry/wet mix ramps.
    void setSustainedEq (const std::array<float, 3>& gainDb, float from, float to, int samples) noexcept
    {
        const bool active = from > 0.0f || to > 0.0f;
        const bool entering = active && ! sustainedEqActive;
        if (entering || gainDb != sustainedEqDb)
        {
            constexpr std::array<double, 3> frequencies { 7200.0, 8850.0, 12050.0 };
            constexpr std::array<double, 3> q { 0.65, 3.0, 1.4 };
            for (std::size_t band = 0; band < gainDb.size(); ++band)
            {
                const bool changed = gainDb[band] != sustainedEqDb[band];
                if (entering || changed)
                    sustainedEq[band].reset();
                if (changed && gainDb[band] != 0.0f)
                {
                    const auto coeffs = band < 2
                        ? DBiquad::peak (currentSampleRate, frequencies[band], gainDb[band], q[band])
                        : DBiquad::shelf (currentSampleRate, frequencies[band], gainDb[band], q[band], true);
                    sustainedEq[band].setCoeffs (coeffs);
                }
            }
            sustainedEqDb = gainDb;
        }
        sustainedEqActive = active;
        sustainedEqMix = from;
        sustainedEqStep = active ? (to - from) / static_cast<float> (samples) : 0.0f;
    }

    // Advanced repro-head EQ: a post-tape 4-band shaper (LF low-shelf 80 Hz, low-mid
    // peak 160 Hz, high-mid/presence peak 5 kHz, HF high-shelf 9 kHz) modelling the reference
    // decks' Repro EQ section. Per-preset trims that reproduce the factory presets'
    // baked repro EQ shape. 0 dB on all => neutral => reference unchanged. Block-rate.
    void setReproEq (float lfDb, float lmfDb, float hmfDb, float hfDb, float subBellDb) noexcept
    {
        const std::array<float, 4> eqDb { lfDb, lmfDb, hmfDb, hfDb };
        const double fs = currentSampleRate > 0.0 ? currentSampleRate : 96000.0;
        if (eqDb != reproEqLastDb)
        {
            const bool lfActive = std::abs (lfDb) > 1.0e-6f;
            const bool lmfActive = std::abs (lmfDb) > 1.0e-6f;
            const bool hmfActive = std::abs (hmfDb) > 1.0e-6f;
            const bool hfActive = std::abs (hfDb) > 1.0e-6f;
            if (lfActive != reproLfActive) reproLfShelf.reset();
            if (lmfActive != reproLmfActive) reproLmfPeak.reset();
            if (hmfActive != reproHmfActive) reproHmfPeak.reset();
            if (hfActive != reproHfActive) reproHfShelf.reset();
            reproLfActive = lfActive;
            reproLmfActive = lmfActive;
            reproHmfActive = hmfActive;
            reproHfActive = hfActive;
            if (lfActive)  reproLfShelf.setCoeffs (DBiquad::shelf (fs,   80.0, lfDb,  0.5, false));
            if (lmfActive) reproLmfPeak.setCoeffs (DBiquad::peak  (fs,  160.0, lmfDb, 0.9));
            if (hmfActive) reproHmfPeak.setCoeffs (DBiquad::peak  (fs, 5000.0, hmfDb, 0.8));
            if (hfActive)  reproHfShelf.setCoeffs (DBiquad::shelf (fs, 9000.0, hfDb,  0.5, true));
            reproEqLastDb = eqDb;
        }
        // A narrow repro trim around 31 Hz can shape the head bump without
        // changing the whole bass response. Bypassed exactly at 0 dB.
        const bool subBellActive = (subBellDb != 0.0f);
        if (subBellDb != reproSubBellLast)
        {
            reproSubBellPeak.reset();   // clear stale state across any change, incl. (de)activation transitions
            if (subBellActive)
                reproSubBellPeak.setCoeffs (DBiquad::peak (fs, 31.0, static_cast<double> (subBellDb), 2.5));
            reproSubBellLast = subBellDb;
        }
        reproSubBellActive = subBellActive;
    }

    // Transformer Off (American only): bypassing the American output transformer EXTENDS
    // the deep bass (the transformer rolls off the lows — measured On->Off = +3.4/+1.0/+0.4 dB
    // @30/60/100 Hz, flat above ~200 Hz) and THINS the 2nd harmonic (measured On->Off = -8 dB).
    // Modelled as a low-shelf LF restore + an even-order (2nd) scale. lfGainDb 0 + evenScale 1
    // = Transformer On (the fitted default) => both neutral => byte-identical reference.
    void setTransformerOff (float lfGainDb, float evenScale) noexcept
    {
        m_americanEvenScale = evenScale;
        if (lfGainDb == transformerLastDb) return;
        transformerLastDb = lfGainDb;
        // Skip the shelf entirely when the transformer is On (lfGainDb 0): a 0 dB shelf is only
        // an identity by pole/zero cancellation, not bit-exact, so gating the call (not just
        // zeroing the gain) is what keeps the default/reference render byte-identical.
        const bool transformerOff = (lfGainDb != 0.0f);
        if (transformerOff != m_transformerBypass)
            transformerLfShelf.reset();   // clear stale state left from the previous toggle state
        m_transformerBypass = transformerOff;
        if (transformerOff)
            transformerLfShelf.setCoeffs (DBiquad::shelf (currentSampleRate, 48.0, lfGainDb, 0.7, false));
    }

    // Constant idle noise: pink hiss + 60 Hz mains hum, scaled by Noise; hiss/humScale = per-machine floor (matched to reference at 100).
    // h1/h2/h3 = mains-hum harmonic weights: the Swiss hum is nearly pure fundamental + a little 3rd (symmetric
    // odd-harmonic waveform: 120 Hz absent, 180 Hz ~-20 dB); the Classic hum carries a strong 2nd (60 Hz ~= 120 Hz).
    float idleNoise (float noiseAmount, float hissScale, float humScale,
                     float h1, float h2, float h3) noexcept
    {
        const float frac = noiseAmount * 0.01f;                 // 0..1
        const float hiss = improvedNoiseGen.idleHiss() * hissScale;
        m_humPhase += m_humPhaseInc;
        if (m_humPhase > 2.0f * kPiF) m_humPhase -= 2.0f * kPiF;
        const float hum = (std::sin (m_humPhase) * h1
                         + std::sin (2.0f * m_humPhase) * h2
                         + std::sin (3.0f * m_humPhase) * h3) * humScale;
        return (hiss + hum) * frac;
    }
    // Swiss (reference tracking deck) idle floor — matched to Swiss noise-max; hum is odd-harmonic
    // (120 Hz absent, 180 Hz ~-20 dB) so h2~0, h3 small.
    float swissIdleNoise (float noiseAmount) noexcept { return idleNoise (noiseAmount, kSwissHiss, kSwissHum, 0.7f, 0.003f, 0.08f); }
    // American (reference mastering deck) "Hiss & Hum": brighter hiss + strong-2nd hum (60~=120 Hz), 180 Hz absent.
    float americanIdleNoise (float noiseAmount) noexcept { return idleNoise (noiseAmount, kAmericanHiss, kAmericanHum, 0.7f, 0.7f, 0.002f); }

    float processSample (float input,
                         TapeMachine machine, TapeSpeed speed, TapeType type,
                         float biasAmount, float wowFlutterAmount,
                         bool noiseEnabled, float noiseAmount,
                         float* sharedWowFlutterMod, float calibrationLevel,
                         EQStandard eqStandard, SignalPath signalPath, int headWidth,
                         float playbackGain, float tapeMix = 1.0f)
    {
        if (signalPath == Thru) return input;
        // Near-silent input: zero it but DON'T early-return. Falling through advances the
        // LocalAAStage FIR histories + ADAA previous-sample state (m_lim2x / m_shaper2x)
        // through the silence, so a frozen history no longer clicks when signal resumes —
        // the same reasoning that makes the shaper run unconditionally (Lines ~1012). Idle
        // tape noise still persists: it is added on the full path below (Lines ~1120),
        // under the identical processTape/noiseEnabled/amount gate.
        if (std::abs (input) < denormalPrevention)
            input = 0.0f;

        if (! m_filterCacheValid || machine != m_lastMachine || speed != m_lastSpeed || type != m_lastType ||
            std::abs (biasAmount - m_lastBias) > 0.01f || eqStandard != m_lastEqStandard ||
            headWidth != m_lastHeadWidth)
        {
            updateFilters (machine, speed, type, biasAmount, eqStandard, headWidth);
            m_lastMachine = machine; m_lastSpeed = speed; m_lastType = type;
            m_lastBias = biasAmount; m_lastEqStandard = eqStandard; m_lastHeadWidth = headWidth;
            m_filterCacheValid = true;

            m_cachedMachineChars = getMachineCharacteristics (machine);
            m_cachedSpeedChars = getSpeedCharacteristics (speed);
            const float gapWidth = machine == Swiss ? 2.5f : 3.5f;
            const float speedIndex = static_cast<float> (speed);
            m_reproGapDelay = playbackHead.gapDelaySamples (gapWidth, speedIndex);
            // Swiss Sync uses the Repro gap; American Sync uses twice that width.
            m_syncGapDelay = machine == Swiss ? m_reproGapDelay
                                             : playbackHead.gapDelaySamples (2.0f * gapWidth, speedIndex);
        }

        const auto& speedChars = m_cachedSpeedChars;

        const bool processTape = (signalPath == Repro || signalPath == Sync);
        if (sustainedEqActive) sustainedEqMix += sustainedEqStep;

        // Cal Level sets the tape's reference operating flux. Higher cal records the
        // tape HOTTER for the same 0 VU, so it saturates EARLIER (reference spec + measured:
        // reference THD RISES with cal). Model it as a flux scale RELATIVE to the +6 dB
        // reference at which the waveshapers were fitted, so +6 stays byte-identical and
        // cal moves saturation in the correct direction. kCalFlux (dB drive per dB cal)
        // tunes the slope to each deck's reference THD-vs-cal curve; calRestore inverts the
        // flux + baseline so the tape CORE stays level-neutral (cal changes saturation
        // onset, not output level).
        // The two gains depend only on the calibration level and the machine, so they are
        // kept until either changes (the key starts as NaN, which never compares equal).
        if (calibrationLevel != m_calKeyLevel || machine != m_calKeyMachine)
        {
            constexpr float kCalRefDb = 6.0f;
            const float kCalFlux    = (machine == Swiss) ? 0.58f : 1.30f;
            const float baseAtten   = dbToGain (kCalRefDb);
            const float fluxScale   = dbToGain ((calibrationLevel - kCalRefDb) * kCalFlux);
            m_calRestore = baseAtten / fluxScale;
            m_calFlux    = fluxScale / baseAtten;
            m_calKeyLevel = calibrationLevel; m_calKeyMachine = machine;
        }
        const float calRestore = m_calRestore;
        float signal = input * 0.95f * m_calFlux;

        signal = preEmphasisEQ.processSample (signal);

        // What goes into the tape block, as long ago as the block is late by: the Input
        // path's signal. Written on every path, so that the line holds the programme when
        // the path is switched to Input.
        if (m_inputPathAt >= m_inputPathDelay) m_inputPathAt = 0;
        const float beforeTheTape = m_inputPathLine[static_cast<size_t> (m_inputPathAt)];
        m_inputPathLine[static_cast<size_t> (m_inputPathAt)] = signal;
        ++m_inputPathAt;

        if (processTape)
        {
            if (biasAmount > 0.0f)
                signal = biasFilter.process (signal);

            // Smooth-knee soft limit (+-0.95 ceiling), ADAA inside a local 2x (~4x AA).
            signal = m_lim2x.process (signal, [this] (float v) noexcept { return adaaLimit (v); });

            if (currentOversamplingFactor > 1)
            {
                signal = recordHeadFilter1.process (signal);
                signal = recordHeadFilter2.process (signal);
            }

            // Measured transfer-curve waveshaper (ADAA inside LocalAAStage); m_swissDrive/
            // m_americanDrive set the operating point. Run UNCONDITIONALLY: gating it on a
            // drive threshold (old code) froze the LocalAAStage delay lines + ADAA prev-
            // state at the very bottom of the input-gain range, so crossing that boundary
            // flushed stale FIR history as a click. At tiny input the shaper is near-linear.
            // G (pre-shaper half of the emphasis-rebalance pair): LF-shelf boost + HF-peak
            // notch. Brackets ONLY the shaper (the harmonic source); the limiter above is
            // near-linear at these levels and stays OUTSIDE the pair so its safety behaviour
            // is untouched. 1-G below undoes this for the linear signal.
            signal = static_cast<float> (emphLfPre.process (static_cast<double> (signal)));
            signal = static_cast<float> (emphHfPre.process (static_cast<double> (signal)));
            signal = static_cast<float> (aliasHfPre.process (static_cast<double> (signal)));

            if (machine == Swiss)
                signal = m_shaper2x.process (signal, [this] (float v) noexcept { return adaaSatSwiss (v); });
            else
                signal = m_shaper2x.process (signal, [this] (float v) noexcept { return adaaSatAmerican (v); });

            // 1-G (post-shaper half): HF-peak boost + LF-shelf cut = exact inverse of G, so the
            // linear FR is preserved while the shaper-born 5th/IMD products are lifted.
            signal = static_cast<float> (aliasHfPost.process (static_cast<double> (signal)));
            signal = static_cast<float> (emphHfPost.process (static_cast<double> (signal)));
            signal = static_cast<float> (emphLfPost.process (static_cast<double> (signal)));

            {
                float lowFreq = softClipSplitFilter.process (signal);
                float highFreq = signal - lowFreq;
                lowFreq = softClip (lowFreq, 0.95f);
                signal = lowFreq + highFreq;
            }

            signal = static_cast<float> (gapLossFilter.process (static_cast<double> (signal)));

            if (wowFlutterAmount > 0.0f)
            {
                float motorQuality = (machine == Swiss) ? 0.2f : 0.6f;
                float motorFlutterMod = motorFlutter.calculateFlutter (motorQuality * wowFlutterAmount);

                if (sharedWowFlutterMod != nullptr)
                {
                    float totalModulation = *sharedWowFlutterMod + motorFlutterMod * 5.0f;
                    signal = perChannelWowFlutter.processSample (signal, totalModulation);
                }
                else
                {
                    float modulation = perChannelWowFlutter.calculateModulation (
                        wowFlutterAmount * 0.7f, wowFlutterAmount * 0.3f,
                        speedChars.wowRate, speedChars.flutterRate, currentSampleRate);
                    float totalModulation = modulation + motorFlutterMod * 5.0f;
                    signal = perChannelWowFlutter.processSample (signal, totalModulation);
                }
            }
            else
            {
                signal = perChannelWowFlutter.delayOnly (signal);
            }

            signal = static_cast<float> (headBumpFilter.process (static_cast<double> (signal)));

            signal = static_cast<float> (hfLossFilter1.process (static_cast<double> (signal)));
            signal = static_cast<float> (hfLossFilter2.process (static_cast<double> (signal)));

            // Drive-linked HF restore (neutral at reference drive; cancels the
            // waveshaper's HF compression so hot presets stay bright like the reference).
            if (driveHfActive)
                signal = static_cast<float> (driveHfShelf.process (static_cast<double> (signal)));

            // Signal-level FR compensation (HF restore + LF cut; both neutral at 0 dB =
            // flux <= -12 dBFS ref). Cancels the core's level-dependent HF droop / LF
            // thickening so the FR-vs-level surface matches the reference on real program.
            // At 0 dB each stage is bypassed exactly; pole/zero cancellation is not
            // bit-identity and can leave a deep-LF numerical residue at elevated rates.
            if (levelHfActive)
                signal = static_cast<float> (levelHfShelf.process (static_cast<double> (signal)));
            if (levelLfActive)
                signal = static_cast<float> (levelLfShelf.process (static_cast<double> (signal)));
            if (presetLevelEqConfigured)
            {
                const double hmfDry = static_cast<double> (signal);
                const double hmfWet = presetLevelHmfPeak.process (hmfDry);
                signal = static_cast<float> (hmfDry + static_cast<double> (presetLevelHmfMix) * (hmfWet - hmfDry));
                const double hfDry = static_cast<double> (signal);
                const double hfWet = presetLevelHfShelf.process (hfDry);
                signal = static_cast<float> (hfDry + static_cast<double> (presetLevelHfMix) * (hfWet - hfDry));
            }
            // Program-keyed above-anchor pair (Phase C). Parallel to the preset-level pair
            // above but crossfaded by the PROGRAM-BAND envelope factor (progHmfMix/progHfMix),
            // so it engages on sustained sub-500 Hz program yet stays EXACTLY dry (mix 0) on a
            // lone 1 kHz THD tone -> THD byte-identical. Same fixed-coeff idiom; a zero/zero
            // preset skips it entirely (progEqConfigured false).
            if (progEqConfigured)
            {
                const double phmfDry = static_cast<double> (signal);
                const double phmfWet = progHmfPeak.process (phmfDry);
                signal = static_cast<float> (phmfDry + static_cast<double> (progHmfMix) * (phmfWet - phmfDry));
                const double phfDry = static_cast<double> (signal);
                const double phfWet = progHfShelf.process (phfDry);
                signal = static_cast<float> (phfDry + static_cast<double> (progHfMix) * (phfWet - phfDry));
            }
            // Program-level deep-sub bloom restore (EAR-GREEN): adds the reference's speed-dependent
            // deep-sub thickening on program above the -12 anchor. Crossfaded by progLfMix (=progFactor)
            // so it is EXACTLY dry on the -12 sweep / 1 kHz THD tone => byte-identical there; 30 IPS /
            // Thru leave the gain 0 => progLfConfigured false => skipped entirely.
            if (progLfConfigured)
            {
                const double plfDry = static_cast<double> (signal);
                const double plfWet = progLfShelf.process (plfDry);
                signal = static_cast<float> (plfDry + static_cast<double> (progLfMix) * (plfWet - plfDry));
            }
            if (sustainedEqActive)
            {
                const double dry = signal;
                double wet = dry;
                for (std::size_t band = 0; band < sustainedEq.size(); ++band)
                    if (sustainedEqDb[band] != 0.0f)
                        wet = sustainedEq[band].process (wet);
                signal = static_cast<float> (dry + static_cast<double> (sustainedEqMix) * (wet - dry));
            }

            // Advanced repro-head EQ trims reproduce the reference factory presets'
            // baked Repro HF/LF EQ. Each 0 dB band is skipped exactly.
            if (reproLfActive)
                signal = static_cast<float> (reproLfShelf.process (static_cast<double> (signal)));
            if (reproLmfActive)
                signal = static_cast<float> (reproLmfPeak.process (static_cast<double> (signal)));
            if (reproHmfActive)
                signal = static_cast<float> (reproHmfPeak.process (static_cast<double> (signal)));
            if (reproHfActive)
                signal = static_cast<float> (reproHfShelf.process (static_cast<double> (signal)));
            // Per-preset 31 Hz head-bump trim, bypassed at 0 dB.
            if (reproSubBellActive)
                signal = static_cast<float> (reproSubBellPeak.process (static_cast<double> (signal)));

            // The American's 3.75 IPS / modern formulation has a narrow reproduce-head
            // presence resonance around 3 kHz before its steep 5 kHz shoulder. The
            // general 5 kHz HMF band cannot create that opposing peak/drop shape.
            if (m_slowModernPresence)
            {
                signal = static_cast<float> (slowModernLowMid.process (static_cast<double> (signal)));
                signal = static_cast<float> (slowModernPresencePeak.process (static_cast<double> (signal)));
            }

            // Transformer-Off LF restore (neutral unless Transformer switched Off on the
            // American): the output transformer rolls off the deep bass, so bypassing
            // it boosts the lows back. 0 dB (Transformer On, default) => identity => reference
            // and the whole Swiss path stay byte-identical (the call is skipped, not just
            // zeroed, since a 0 dB shelf is not bit-exact).
            if (m_transformerBypass)
                signal = static_cast<float> (transformerLfShelf.process (static_cast<double> (signal)));

            // American head-width HF peak. Only runs for American at a non-1/2" width,
            // so the tuned 1/2" reference and the whole Swiss path stay byte-identical.
            if (machine == American && headWidth != 1)
                signal = static_cast<float> (headWidthFilter.process (static_cast<double> (signal)));

            // Sync uses the record-head gap with the same playback filtering as Repro.
            // The old double-lowpass here over-darkened it (killed harmonic HF ->
            // THD collapsed), so the extra HF loss is dropped — the gap carries the diff.
            signal = playbackHead.process (signal, signalPath == Sync ? m_syncGapDelay : m_reproGapDelay);
            // Playback level belongs to the tape monitor, ahead of the Input tap
            // crossfade and independent of the linked Input and Output controls.
            signal *= playbackGain;
            // The Input tap already has the tape block's delay. Join the signals before
            // their shared output stages so a monitor move needs no second deck renderer.
            if (tapeMix < 1.0f)
                signal = beforeTheTape + tapeMix * (signal - beforeTheTape);
        }
        else
        {
            // The tape block's line is fed on the Input path too, with the programme as it goes
            // into the tape block, so that the tape path switched back to finds that in it, not
            // what it held when Input was chosen (the line's 20 samples of that came back first:
            // found by the automated review). It is the programme without the tape block's
            // stages ahead of the line, which do not run on the Input path: back on the tape
            // path its first 20 samples are that programme through the stages after the line,
            // and the stages ahead of the line, and those after it, go on from where they
            // stopped. The monitor fade brings the tape block back in under a rising gain.
            perChannelWowFlutter.delayOnly (signal);
            signal = beforeTheTape;
        }

        signal = deEmphasisEQ.processSample (signal);
        signal = phaseSmear.processSample (signal);

        // Restore the calibration attenuation applied to the input above, and apply the
        // small per-machine unity trim, so the tape CORE is level-neutral: cal changes
        // saturation onset but not output level (the reference spec: "cal sets the reference
        // flux level without disturbing unity gain"), and knobs-at-0 pass -12 dBFS ->
        // -12 dBFS whether or not the gain link is engaged. Added before the noise floor
        // so the modelled hiss/hum stays at its absolute (cal-independent) level.
        signal *= calRestore * m_machineMakeupGain;

        if (processTape && noiseEnabled && noiseAmount > 0.001f)
        {
            // Both decks add constant idle hiss+hum (a modelled constant floor).
            const float noise = (machine == Swiss) ? swissIdleNoise (noiseAmount)
                                                   : americanIdleNoise (noiseAmount);
            signal += tapeMix * noise;
        }

        signal = static_cast<float> (dcBlocker.process (static_cast<double> (signal)));

        if (currentOversamplingFactor > 1)
            signal = antiAliasingFilter.process (signal);

        if (std::abs (signal) < denormalPrevention) signal = 0.0f;
        return signal;
    }

private:
    double currentSampleRate = 44100.0;
    int currentOversamplingFactor = 1;
    double baseSampleRate = 44100.0;
    float recordHeadCutoff = 15000.0f;

    struct MachineCharacteristics
    {
        float headBumpFreq, headBumpGain, headBumpQ;
        float hfRolloffFreq, hfRolloffSlope;
        float saturationKnee, saturationHarmonics[5];
        float compressionRatio, compressionAttack, compressionRelease;
        float phaseShift, crosstalkAmount;
    };
    struct TapeCharacteristics
    {
        float coercivity, retentivity, saturationPoint;
        float hysteresisAmount, hysteresisAsymmetry;
        float noiseFloor, modulationNoise, lfEmphasis, hfLoss;
    };
    struct SpeedCharacteristics
    {
        float headBumpMultiplier, hfExtension, noiseReduction, flutterRate, wowRate;
    };

    TapeEQFilter preEmphasisEQ, deEmphasisEQ;
    PhaseSmearingFilter phaseSmear;
    ImprovedNoiseGenerator improvedNoiseGen;
    float m_humPhase = 0.0f;        // Swiss idle mains-hum oscillator phase
    float m_humPhaseInc = 0.0f;     // cached 60 Hz phase step (set in prepare)
    float m_swissDrive = 1.0f;       // cached waveshaper drive (set in updateFilters)
    float m_swissDriveInv = 1.0f;    // cached 1/drive makeup
    float m_americanDrive = 1.0f;    // cached American waveshaper drive
    float m_americanDriveInv = 1.0f; // cached 1/drive makeup
    float m_americanEvenScale = 1.0f; // American even-order (2nd) scale: 1 = Transformer On (default), <1 thins the 2nd when Transformer Off
    bool  m_transformerBypass = false; // true only when Transformer Off (American): applies the LF-restore shelf
    bool  m_slowModernPresence = false; // true only for measured American 3.75 IPS / FormulaModern resonance
    // Calibration flux gains and the inputs they were computed from (see processSample).
    float m_calKeyLevel = std::numeric_limits<float>::quiet_NaN();
    TapeMachine m_calKeyMachine = Swiss;
    float m_calFlux = 1.0f, m_calRestore = 1.0f;
    float m_limPrev = 0.0f;         // ADAA soft-limit state (per channel)
    float m_shaperPrev = 0.0f;      // ADAA waveshaper state (per channel)
    // Carried antiderivatives. Each ADAA step needs F(s) and F(sPrev), and F(sPrev) is the value
    // the step before it computed as F(s), so it is kept instead of evaluated a second time.
    // A carried value is used only when the same antiderivative produced it. The shaper and the
    // floor share s, sPrev and the epsilon test, so one tag covers both: it names the machine
    // whose shaper and floor wrote m_shAd / m_floorAd on the previous step. The shaper also
    // checks its drive, which scales its argument; the floor has no such input. The epsilon
    // branch evaluates no antiderivative, so it drops the carry, and reset() drops it because
    // it rewrites sPrev.
    enum class AdSource { None, Swiss, American };
    double   m_limAd = 0.0, m_shAd = 0.0, m_floorAd = 0.0;
    float    m_shAdDrive = 0.0f;
    AdSource m_adSource = AdSource::None;
    bool     m_limAdValid = false;
    LocalAAStage m_lim2x, m_shaper2x;  // soft-limit + shaper: deep local-4x AA (mixed-rate: filters at 2x core, NL alias-free)
    // The Input path does without the tape block, and with it without what is late by a
    // fixed amount inside it: the two stages above, 37.75 samples each (LocalAAStage::latency()
    // less the 0.75 its comment explains), and the wow and flutter line, kBaseDelay host
    // samples. The latency reported counts them on every path. So the Input path goes
    // through a delay of the three together, to the nearest sample, and comes out as late
    // as the paths that play the tape. The line has room for the largest oversampling factor.
    //
    // The latency reported also counts kPathDelaySec: the paths that play the tape are not a
    // pure delay, and against their input the delay for which their largest phase error from
    // 100 Hz to 16 kHz is least is that much longer than the samples above, at every rate
    // (measured tone by tone, both decks: 5 samples at 44.1 and 48 kHz, 10 at 96 kHz, to a
    // sample; the American deck is one sample later at 30 IPS and one to three at 3.75 IPS,
    // and is not followed: one latency for every setting). A track mixed with its own input delayed by the latency is then as much in
    // step as one delay can make it. The Input path has less of those filters and measures
    // kInputPathMoreSec short of that, so it is delayed by as much again (base samples, to
    // the nearest: 1 at 44.1 and 48 kHz, 3 at 96 kHz).
    static constexpr int kStagesDelay = static_cast<int> (2.0f * (LocalAAStage::latency() - 0.75f) + 0.5f);
    static constexpr int kLargestFactor = 4;
    static constexpr int kInputPathMoreMost = 64;       // core-rate samples: 0.03 ms at 384 kHz and four times that
    std::array<float, static_cast<size_t> (kStagesDelay + WowFlutterProcessor::kBaseDelay * kLargestFactor + kInputPathMoreMost)> m_inputPathLine {};
    int m_inputPathAt = 0, m_inputPathDelay = kStagesDelay;

    DBiquad headBumpFilter;                 // juce IIR<double> in source
    DBiquad hfLossFilter1, hfLossFilter2;   // juce IIR<double>
    DBiquad gapLossFilter;                  // juce IIR<double>
    DBiquad headWidthFilter;                // American head-width HF peak (neutral otherwise)
    DBiquad driveHfShelf;                   // drive-linked HF restore (neutral at reference drive)
    bool driveHfActive = false;             // exact bypass at 0 dB
    DBiquad levelHfShelf;                   // signal-level HF restore (neutral at 0 dB; keyed on instantaneous flux)
    DBiquad levelLfShelf;                   // signal-level LF cut (neutral at 0 dB; keyed on instantaneous flux)
    bool levelHfActive = false, levelLfActive = false;
    DBiquad presetLevelHmfPeak;             // per-preset above-anchor 6.3 kHz correction
    DBiquad presetLevelHfShelf;             // per-preset above-anchor 11 kHz correction
    bool presetLevelEqConfigured = false;   // exact bypass for presets with zero correction data
    float presetLevelHmfMix = 0.0f;         // raw above-anchor factor (THD-sensitive band)
    float presetLevelHfMix = 0.0f;          // expanded above-anchor factor (THD-safe band)
    float presetLevelLastHmf = 999.0f, presetLevelLastHf = 999.0f;
    // Program-keyed above-anchor pair (Phase C wall-breaker): same 6.3k/11k geometry as the
    // preset-level pair, but crossfaded by the PROGRAM-BAND (500 Hz low-corner) envelope factor
    // so it never engages on a lone 1 kHz THD tone (byte-identical THD by construction).
    DBiquad progHmfPeak;                    // program-keyed 6.3 kHz peak
    DBiquad progHfShelf;                    // program-keyed 11 kHz high-shelf
    bool progEqConfigured = false;          // exact bypass for presets with zero prog trims
    float progHmfMix = 0.0f, progHfMix = 0.0f;   // program-band factor mix (0 at/below the -12 anchor)
    float progLastHmf = 999.0f, progLastHf = 999.0f;
    DBiquad progLfShelf;                    // program-keyed deep-sub bloom (~33 Hz low-shelf)
    bool progLfConfigured = false;          // exact bypass at 30 IPS / Thru (0 dB gain)
    float progLfMix = 0.0f;                 // = progFactor mix (0 at/below the -12 anchor)
    float progLfLastDb = 999.0f;
    std::array<DBiquad, 3> sustainedEq;
    std::array<float, 3> sustainedEqDb {};
    bool sustainedEqActive = false;
    float sustainedEqMix = 0.0f, sustainedEqStep = 0.0f;
    DBiquad reproLfShelf, reproLmfPeak, reproHmfPeak, reproHfShelf; // advanced repro-head 4-band EQ (neutral at 0 dB)
    std::array<float, 4> reproEqLastDb {};
    bool reproLfActive = false, reproLmfActive = false;
    bool reproHmfActive = false, reproHfActive = false;
    DBiquad reproSubBellPeak;               // per-preset repro sub-bell (31 Hz Q2.5); fills a narrow head-bump LF dip
    bool    reproSubBellActive = false;     // EXACT bypass at 0 dB: an always-on 0-dB peak biquad is NOT bit-identity
                                            // (numerator==denominator cancels in exact math, not in float rounding), so
                                            // skip the process call entirely when the band is 0 => byte-identical to no band.
    float   reproSubBellLast = 999.0f;      // last-configured sub-bell dB; reset filter state on any change (incl. (de)activation).
                                            // 999 = the same "never configured" sentinel the other rebuild caches use, so the
                                            // first setReproEq always rebuilds even if prepare() stops pre-seeding it.
    DBiquad slowModernLowMid, slowModernPresencePeak; // American 3.75 IPS / modern repro head contour
    DBiquad transformerLfShelf;             // Transformer-Off LF restore (neutral at 0 dB = Transformer On)
    float driveHfLastDb = 999.0f, levelHfLastDb = 999.0f, levelLfLastDb = 999.0f, transformerLastDb = 999.0f;
    TapeMachine levelLastMachine = Swiss;
    // Emphasis-rebalance G / 1-G pair wrapping ONLY the shaper (per-machine, always active).
    // G = emphLfPre (LF-shelf boost) + emphHfPre (HF-peak NOTCH); 1-G = emphHfPost (HF-peak
    // BOOST) + emphLfPost (LF-shelf cut). The pair is a mathematical identity for the LINEAR
    // signal (double biquads cancel to ~1e-10 dB), so the end-to-end FR is unchanged; only the
    // harmonic/IMD products BORN in the shaper (which pass 1-G but never G) are re-weighted:
    // the LF-shelf drives the tape harder at LF -> raises the two-tone IMD (60 Hz-modulated
    // sidebands) without touching the 1 kHz THD; the HF peak lifts the 5th-harmonic region
    // (~5 kHz) to undo the de-emphasis attenuation, without brightening the linear FR.
    DBiquad emphLfPre, emphHfPre, emphHfPost, emphLfPost;
    DBiquad aliasHfPre, aliasHfPost;       // inverse HF pair reducing near-Nyquist shaper aliases
    Biquad  biasFilter;                     // juce IIR<float>
    DBiquad dcBlocker;                       // juce IIR<double>
    Biquad  recordHeadFilter1, recordHeadFilter2; // juce IIR<float>

    ChebyshevAntiAliasingFilter antiAliasingFilter;
    SaturationSplitFilter softClipSplitFilter;

    PlaybackHeadResponse playbackHead;
    MotorFlutter motorFlutter;
    WowFlutterProcessor perChannelWowFlutter;

    float crosstalkBuffer = 0.0f;

    TapeMachine m_lastMachine = Swiss;
    TapeSpeed   m_lastSpeed = Speed_7_5_IPS;
    TapeSpeed   m_lastNoiseSpeed = Speed_7_5_IPS;
    TapeType    m_lastType = FormulaClassic;
    EQStandard  m_lastEqStandard = NAB;
    float m_lastBias = -1.0f;
    int   m_lastHeadWidth = -1;
    bool m_filterCacheValid = false;
    bool m_noiseCacheValid = false;

    MachineCharacteristics m_cachedMachineChars{};
    SpeedCharacteristics m_cachedSpeedChars{};
    int m_reproGapDelay = 0, m_syncGapDelay = 0;
    // Per-machine linear trim making the tape core unity-gain (compensates the input
    // 0.95 scale + the tape's small insertion offset). Set in updateFilters. Chosen so
    // -12 dBFS in -> -12 dBFS out at the reference.
    float m_machineMakeupGain = 1.0f;

    static constexpr float denormalPrevention = 1e-8f;

    float computeDrive (float saturationDepth, float tapeFormulationScale) const
    {
        if (saturationDepth < 0.001f) return 0.0f;
        return 0.62f * std::exp (1.8f * saturationDepth) * tapeFormulationScale;
    }

    // reference tracking deck static transfer curve, fitted from measured multi-level harmonics
    // (order-11, 0.22% residual, private calibration analysis 2026-07-10); value+slope-matched tanh knee
    // beyond |x|=0.80 (the accelerating in-band IMD lives at |x|<=0.71, fully polynomial —
    // the knee only bounds full-scale peaks so it can't compress the distortion growth).
    // 2026-07-12 HARMONIC-DISTRIBUTION campaign: the poly's EVEN coeffs (c2,c4,c6,c8,c10) are
    // ZEROED. Reason: at the real drive (~2.35x) they get drive-amplified and fought the explicit
    // even term, producing a level-dependent cancellation that COLLAPSED mine's 2nd below -12 dBFS
    // (measured 2f -110 @-18 vs reference's clean 1 dB/dB -73). Zeroing them removes even harmonics
    // WITHOUT touching odd (even/odd poly bases are orthogonal over a symmetric sine, so 3f/5f/7f
    // are byte-unchanged); the 2nd is regenerated cleanly by the level-persistent kSwissEven*x^2
    // term below. Even contribution at the knee x0=0.8 was only 7.4e-4 (<0.2% fit resid) so P0/S0
    // stay — the odd knee continuation is preserved.
    static constexpr float kSc1 = 0.9793873f, kSc2 = 0.0f, kSc3 = -0.6470817f, kSc4 = 0.0f;
    static constexpr float kSc5 = 3.027688f, kSc6 = 0.0f, kSc7 = -8.856463f, kSc8 = 0.0f;
    static constexpr float kSc9 = 12.42955f, kSc10 = 0.0f, kSc11 = -6.648037f;
    static constexpr float kSx0 = 0.8f, kSP0 = 0.684929f, kSS0 = 0.602271f, kSknee = 0.5f;
    static constexpr float kSkneeInv = 1.0f / kSknee;   // avoid a per-sample divide

    static inline float swissShaper (float x) noexcept
    {
        const float ax = std::abs (x);
        if (ax <= kSx0)
            return x * (kSc1 + x * (kSc2 + x * (kSc3 + x * (kSc4 + x * (kSc5 + x * (kSc6
                 + x * (kSc7 + x * (kSc8 + x * (kSc9 + x * (kSc10 + x * kSc11))))))))));
        const float sgn = (x < 0.0f) ? -1.0f : 1.0f;
        return sgn * (kSP0 + kSS0 * kSknee * std::tanh ((ax - kSx0) * kSkneeInv));
    }

    // Swiss input-stage limit: +-0.95 ceiling, linear to 0.8 then a value+slope-matched tanh knee (fold products stay below the reference floor).
    static constexpr float kLimKnee = 0.8f, kLimCeil = 0.95f;
    static constexpr float kLimRange = kLimCeil - kLimKnee;
    static constexpr float kLimRangeInv = 1.0f / kLimRange;

    static inline float swissSoftLimit (float x) noexcept
    {
        const float ax = std::abs (x);
        if (ax <= kLimKnee) return x;
        const float sgn = (x < 0.0f) ? -1.0f : 1.0f;
        return sgn * (kLimKnee + kLimRange * std::tanh ((ax - kLimKnee) * kLimRangeInv));
    }

    // reference mastering deck static transfer curve (American), fitted from measured multi-level
    // harmonics (order-11, 0.21% residual, private calibration analysis 2026-07-10); reproduces the Classic's
    // 5th-harmonic-heavy, super-linearly accelerating distortion (5th ~= 3rd at -6 dBFS, both
    // grow with level). value+slope-matched tanh knee beyond |x|=0.78 bounds full-scale peaks.
    // 2026-07-12: EVEN coeffs (c2,c4,c6,c8,c10) ZEROED — same rationale as the Swiss above
    // (drive-amplified poly even fought the explicit even -> 2nd collapsed below -12 dBFS).
    // Odd (5th-heavy) behaviour byte-unchanged; 2nd regenerated cleanly by kAmericanEven*x^2.
    static constexpr float kCc1 = 1.025164f, kCc2 = 0.0f, kCc3 = 0.7539777f, kCc4 = 0.0f;
    static constexpr float kCc5 = -5.338438f, kCc6 = 0.0f, kCc7 = 15.2137f, kCc8 = 0.0f;
    static constexpr float kCc9 = -21.00829f, kCc10 = 0.0f, kCc11 = 11.08413f;
    static constexpr float kCx0 = 0.78f, kCP0 = 0.765386f, kCS0 = 0.765175f, kCknee = 0.5f;
    static constexpr float kCkneeInv = 1.0f / kCknee;

    static inline float americanShaper (float x) noexcept
    {
        const float ax = std::abs (x);
        if (ax <= kCx0)
            return x * (kCc1 + x * (kCc2 + x * (kCc3 + x * (kCc4 + x * (kCc5 + x * (kCc6
                 + x * (kCc7 + x * (kCc8 + x * (kCc9 + x * (kCc10 + x * kCc11))))))))));
        const float sgn = (x < 0.0f) ? -1.0f : 1.0f;
        return sgn * (kCP0 + kCS0 * kCknee * std::tanh ((ax - kCx0) * kCkneeInv));
    }

    // American drive base — sets the operating point on the fitted curve. Raised 1.4->2.5
    // (2026-07-10 reshape) so the shaper operates at UNITY input scale like the reference extraction
    // (was under-driven to arg~0.56x input, hiding the 5th/acceleration); now arg~input*1.0.
    static constexpr float kAmericanDriveBase = 2.5f;
    // Level-persistent x^2 even-order term (2026-07-12 harmonic-distribution campaign): applied
    // to the RAW shaper-input midpoint (NOT the driven/saturating output sh), so the 2nd tracks a
    // clean 1 dB/dB law down to the noise floor — matching the reference decks' 2nd (which persists at
    // ~1 dB/dB from -3 to -30 dBFS) instead of collapsing below -12 like the old kEven*sh^2 did.
    // Tuned so private calibration analysis 2f matches reference (~-56 Classic / ~-61 Swiss @-6 dBFS) AND holds the shape
    // down-level. Even harmonics >2 come only from this + the (now odd-only) knee, i.e. minimal.
    static constexpr float kAmericanEven = 0.0118f;
    static constexpr float kSwissEven = 0.0069f;   // +1.2 dB vs 0.0060: restores the 2f gate against
                                                  // the floor's ~+0.9 dB fundamental-gain shift (below)
    // Low-level odd-harmonic FLOOR (2026-07-12 brightness campaign): a smooth scale-covariant
    // power-law nonlinearity f(s)=g*s*(s^2+eps^2)^((p-1)/2), added in PARALLEL to the shaper
    // (ADAA'd). A memoryless polynomial shaper's odd harmonics scale as s^n, so mine's 3f/5f/7f
    // COLLAPSE below -12 dBFS (5f -125 dBc @-30) while the reference decks keep a slowly-decaying floor
    // (5f -71 dBc @-30). A covariant (homogeneous) nonlinearity has ~level-INVARIANT relative
    // harmonics (flat dBc), so it dominates the fast-dying poly at low level and reproduces that
    // floor, while the steep poly still dominates at/above -6 dBFS (reference gate byte-preserved
    // by construction: the floor is ~30 dB below the poly there). eps rounds the origin cusp ->
    // C-inf (no idle-noise distortion, no near-Nyquist aliasing, clean below ~-40 dBFS-equiv).
    // p<1 is compressive => negative-going odd harmonics + a ~uniform fundamental gain (the -kLin*s
    // term below nulls it near the operating point). Values MODELLED offline (floor_model.py:
    // candidate 1 DC-bias & parallel-cubic both proven incapable of a covariant floor) then tuned
    // on the built plugin vs private calibration analysis. Swiss fits 3f AND 5f/7f; Classic fits 5f/7f (its positive-c3
    // shaper's 3f conflicts with the floor's negative 3f in the -12/-24 transition, rule-5 residual).
    // *** MEASURED SCOPE — CONTROL EXPERIMENT (2026-07-12, private calibration analysis + private calibration analysis, floor-on
    // vs floor-off rebuild): this floor CLOSES the tone-ladder harmonic deficit (a fidelity match to
    // reference's measured decay) BUT does NOT reduce the audible program brightness the campaign targeted.
    // The harmonics it restores sit at <= -63 dBFS absolute (near-inaudible); the drum-program LTAS
    // is unchanged floor-on vs -off (+1.5/+0.9 HF both); and on sustained tonal program it marginally
    // RAISES 4-8k presence (+0.2..0.8 dB). The user's brightness is the 10-16k rising FR tilt
    // (hot-level / repro FR) — a different axis this floor does not touch. Kept as a reference-harmonic
    // fidelity match pending the user's DAW A/B; one-line disable = set both kFloorG to 0.0f and
    // kSwissEven back to 0.0060f. See the campaign report for the full control evidence. ***
    // kFloorLin: a LINEAR term subtracted from the floor (f = g*s*[(s^2+eps^2)^((p-1)/2) - kLin]).
    // The covariant floor's ~level-flat fundamental gain (p near 1 => near-linear) persists at HIGH
    // drive, where it injects clean fundamental that DILUTES the saturated shaper's THD (~10% rel;
    // measured -1..-2% on high-drive presets Thick Sat/Drum Bus/Old Tape). Subtracting kLin*s (pure
    // linear -> ZERO harmonics -> the low-level 3f/5f/7f floor is byte-unchanged) nulls that
    // fundamental near the hot operating point, restoring preset THD with NO drive re-fit, while
    // keeping the low-level warmth (fund shift +0.75->~0 @ref, +0.98->+0.32 @-30). Tuned vs
    // preset_validate THD (harmonics invariant to it, so free to tune).
    static constexpr float kFloorEps      = 0.006f;
    static constexpr float kSwissFloorG    = 0.070f, kSwissFloorP    = 0.88f, kSwissFloorLin    = 1.05f;
    // Classic floor: the Classic shaper's positive-c3 3f partially cancels the floor's negative 3f in
    // the -12/-24 transition (a moving null — LOWERING g just relocates it, measured), so g is
    // set for the best 5f/7f-floor fidelity (deficits of 40-110 dB vs reference) with BOUNDED 3f-transition
    // thinning (worst ~-20 dB @-24). rule-5 residual: reference's Classic 3f is itself in a measured level-null.
    static constexpr float kAmericanFloorG = 0.017f, kAmericanFloorP = 0.80f, kAmericanFloorLin = 1.10f;
    inline static const TapeMachineFloorPower swissFloorPower { (static_cast<double> (kSwissFloorP) + 1.0) * 0.5 };
    inline static const TapeMachineFloorPower americanFloorPower { (static_cast<double> (kAmericanFloorP) + 1.0) * 0.5 };
    // Swiss idle floor — hum scale sets the ceiling (Noise=100% ~ Swiss noise-max); hiss set lower
    // than the hum so the fit (which matches the hum-dominated overall level) also lands the broadband hiss.
    static constexpr float kSwissHiss = 0.0046f;
    static constexpr float kSwissHum  = 0.0037f;
    // American idle floor: brighter hiss + strong-2nd hum. Headroom set so the lo-fi Classic presets
    // (3.75 IPS + cassette LP, which cut the bright hiss ~5 dB harder than the 15 IPS reference) still
    // reach the reference Hiss&Hum idle level within the per-preset Noise-knob fit.
    static constexpr float kAmericanHiss = 0.000525f;
    static constexpr float kAmericanHum  = 0.00027f;

    // ---- Antiderivative anti-aliasing (ADAA) --------------------------------
    // 1st-order ADAA replaces the point evaluation y=f(x) with the mean of f over
    // [xPrev,x] via f's analytic antiderivative F: y=(F(x)-F(xPrev))/(x-xPrev). Here it
    // runs INSIDE LocalAAStage (4x local): the oversampling handles the bulk of the
    // aliasing, ADAA cleans up the low-order residual the halfbands leave. DC transfer
    // is unchanged => THD/harmonics hold. The even-order term is applied post-ADAA.
    // NOTE: the antiderivatives + ADAA divided-difference are evaluated in DOUBLE. The
    // ADAA runs at the 4x-local rate where consecutive samples are close, so F(s)-F(sp)
    // is a small difference of O(0.1..1) values — in float that loses ~4-5 digits and
    // raises the noise floor (~-85 dBFS grunge on sustained LF). Double removes it.
    static inline double logCosh (double t) noexcept   // stable ln(cosh t) (no cosh overflow)
    {
        const double at = std::abs (t);
        return at - 0.69314718055994531 + std::log1p (std::exp (-2.0 * at));
    }
    // Antiderivative of the order-11 poly f(v)=c1 v + c2 v^2 + ... + c11 v^11 (signed v).
    static inline double polyAD11 (double v, double c1, double c2, double c3, double c4,
                                   double c5, double c6, double c7, double c8, double c9,
                                   double c10, double c11) noexcept
    {
        return v * v * (c1 * 0.5 + v * (c2 * (1.0/3.0) + v * (c3 * 0.25 + v * (c4 * 0.2
             + v * (c5 * (1.0/6.0) + v * (c6 * (1.0/7.0) + v * (c7 * 0.125
             + v * (c8 * (1.0/9.0) + v * (c9 * 0.1 + v * (c10 * (1.0/11.0)
             + v * (c11 * (1.0/12.0))))))))))));
    }
    // Antiderivative of a shaper (poly region |v|<=x0, then P0 + S0*knee*tanh knee).
    static inline double shaperAD (double x, double c1, double c2, double c3, double c4,
                                   double c5, double c6, double c7, double c8, double c9,
                                   double c10, double c11, double x0, double P0,
                                   double S0, double knee, double kneeInv) noexcept
    {
        const double ax = std::abs (x);
        if (ax <= x0) return polyAD11 (x, c1, c2, c3, c4, c5, c6, c7, c8, c9, c10, c11);
        const double Fb = polyAD11 (x < 0.0 ? -x0 : x0, c1, c2, c3, c4, c5, c6, c7, c8, c9, c10, c11);
        return Fb + P0 * (ax - x0) + S0 * knee * knee * logCosh ((ax - x0) * kneeInv);
    }
    static inline double swissShaperAD (double x) noexcept
    { return shaperAD (x, kSc1, kSc2, kSc3, kSc4, kSc5, kSc6, kSc7, kSc8, kSc9, kSc10, kSc11, kSx0, kSP0, kSS0, kSknee, kSkneeInv); }
    static inline double americanShaperAD (double x) noexcept
    { return shaperAD (x, kCc1, kCc2, kCc3, kCc4, kCc5, kCc6, kCc7, kCc8, kCc9, kCc10, kCc11, kCx0, kCP0, kCS0, kCknee, kCkneeInv); }
    // Antiderivative of the soft-limit (linear |x|<=knee, tanh knee beyond).
    static inline double softLimitAD (double x) noexcept
    {
        const double ax = std::abs (x);
        if (ax <= kLimKnee) return 0.5 * x * x;
        return 0.5 * (double) kLimKnee * kLimKnee + (double) kLimKnee * (ax - kLimKnee)
             + (double) kLimRange * kLimRange * logCosh ((ax - kLimKnee) * (double) kLimRangeInv);
    }

    static constexpr float kAdaaEps = 1e-5f;
    // Covariant low-level harmonic floor + its ADAA. f(s)=g*s*(s^2+eps^2)^((p-1)/2);
    // antiderivative F(s)=g/(p+1)*(s^2+eps^2)^((p+1)/2). Evaluated in double (matches the
    // shaper AD's precision note). Shares the shaper's per-channel prev state (raw input s).
    static inline float floorF (float s, float g, float p, float lin) noexcept
    {
        return g * s * (std::pow (s * s + kFloorEps * kFloorEps, (p - 1.0f) * 0.5f) - lin);
    }
    static inline double floorAD (double s, double g, double p, double lin, const TapeMachineFloorPower& power) noexcept
    {
        return g / (p + 1.0) * power (s * s + (double) kFloorEps * kFloorEps)
             - g * lin * 0.5 * s * s;
    }
    // carried: m_floorAd holds floorAD (sp, g, p, lin), left by the previous step of the same
    // machine. Only the two adaaSat functions call this; they own the tag that decides it.
    // The epsilon test here must stay identical to theirs: their tag says this function
    // wrote m_floorAd on the previous step, which holds only while both take the same branch.
    inline float adaaFloor (float s, float sp, bool carried, float g, float p, float lin,
                            const TapeMachineFloorPower& power) noexcept
    {
        const double dx = (double) s - (double) sp;
        if (std::abs (dx) < kAdaaEps) return floorF (0.5f * (s + sp), g, p, lin);
        const double fp = carried ? m_floorAd : floorAD ((double) sp, g, p, lin, power);
        const double fs = floorAD ((double) s, g, p, lin, power);
        m_floorAd = fs;
        return (float) ((fs - fp) / dx);
    }
    // ADAA soft-limit (shared by both machines); m_limPrev is per-channel state.
    inline float adaaLimit (float s) noexcept
    {
        const float sp = m_limPrev; m_limPrev = s;
        const double dx = (double) s - (double) sp;
        if (std::abs (dx) < kAdaaEps)
        {
            m_limAdValid = false;
            return swissSoftLimit (0.5f * (s + sp));
        }
        const double fp = m_limAdValid ? m_limAd : softLimitAD (sp);
        const double fs = softLimitAD (s);
        m_limAd = fs; m_limAdValid = true;
        return (float) ((fs - fp) / dx);
    }
    // ADAA waveshaper: G(s)=(dInv/d)*F(s*d) so ADAA runs in the pre-drive signal domain;
    // the small even-order term is applied to the (already anti-aliased) output.
    inline float adaaSatSwiss (float s) noexcept
    {
        const float sp = m_shaperPrev; m_shaperPrev = s;
        const double dx = (double) s - (double) sp;
        const bool sameSource = m_adSource == AdSource::Swiss;
        float sh;
        if (std::abs (dx) < kAdaaEps)
        {
            m_adSource = AdSource::None;
            sh = swissShaper (0.5f * (s + sp) * m_swissDrive) * m_swissDriveInv;
        }
        else
        {
            const double fp = (sameSource && m_shAdDrive == m_swissDrive)
                                ? m_shAd : swissShaperAD ((double) sp * m_swissDrive);
            const double fs = swissShaperAD ((double) s * m_swissDrive);
            m_shAd = fs; m_shAdDrive = m_swissDrive; m_adSource = AdSource::Swiss;
            sh = (float) ((double) m_swissDriveInv / m_swissDrive * (fs - fp) / dx);
        }
        // Even term on the RAW input midpoint (drive-independent, level-persistent 2nd).
        const float sm = 0.5f * (s + sp);
        // Covariant low-level harmonic floor (ADAA'd; slowly-decaying 3f/5f/7f like the reference).
        return sh + kSwissEven * (sm * sm) + adaaFloor (s, sp, sameSource, kSwissFloorG, kSwissFloorP, kSwissFloorLin, swissFloorPower);
    }
    inline float adaaSatAmerican (float s) noexcept
    {
        const float sp = m_shaperPrev; m_shaperPrev = s;
        const double dx = (double) s - (double) sp;
        const bool sameSource = m_adSource == AdSource::American;
        float sh;
        if (std::abs (dx) < kAdaaEps)
        {
            m_adSource = AdSource::None;
            sh = americanShaper (0.5f * (s + sp) * m_americanDrive) * m_americanDriveInv;
        }
        else
        {
            const double fp = (sameSource && m_shAdDrive == m_americanDrive)
                                ? m_shAd : americanShaperAD ((double) sp * m_americanDrive);
            const double fs = americanShaperAD ((double) s * m_americanDrive);
            m_shAd = fs; m_shAdDrive = m_americanDrive; m_adSource = AdSource::American;
            sh = (float) ((double) m_americanDriveInv / m_americanDrive * (fs - fp) / dx);
        }
        const float sm = 0.5f * (s + sp);
        return sh + kAmericanEven * m_americanEvenScale * (sm * sm)
                  + adaaFloor (s, sp, sameSource, kAmericanFloorG, kAmericanFloorP, kAmericanFloorLin, americanFloorPower);
    }

    static float softClip (float input, float threshold)
    {
        float absInput = std::abs (input);
        if (absInput < threshold) return input;
        float sign = (input >= 0.0f) ? 1.0f : -1.0f;
        float excess = absInput - threshold;
        float headroom = 1.0f - threshold;
        float normalized = excess / (headroom + 0.001f);
        float smoothed = normalized / (1.0f + normalized);
        float clipped = threshold + headroom * smoothed;
        return clipped * sign;
    }

    MachineCharacteristics getMachineCharacteristics (TapeMachine machine)
    {
        MachineCharacteristics chars{};
        switch (machine)
        {
            case Swiss:
                chars.headBumpFreq = 48.0f; chars.headBumpGain = 3.0f; chars.headBumpQ = 1.0f;
                chars.hfRolloffFreq = 22000.0f; chars.hfRolloffSlope = -12.0f;
                chars.saturationKnee = 0.92f;
                chars.saturationHarmonics[0] = 0.003f; chars.saturationHarmonics[1] = 0.030f;
                chars.saturationHarmonics[2] = 0.001f; chars.saturationHarmonics[3] = 0.005f;
                chars.saturationHarmonics[4] = 0.0005f;
                chars.compressionRatio = 0.03f; chars.compressionAttack = 0.08f; chars.compressionRelease = 40.0f;
                chars.phaseShift = 0.015f; chars.crosstalkAmount = -70.0f;
                break;
            case American:
                chars.headBumpFreq = 62.0f; chars.headBumpGain = 4.5f; chars.headBumpQ = 1.4f;
                chars.hfRolloffFreq = 21000.0f; chars.hfRolloffSlope = -18.0f; // American flat to ~15k
                chars.saturationKnee = 0.85f;
                chars.saturationKnee = 0.85f;
                chars.saturationHarmonics[0] = 0.008f; chars.saturationHarmonics[1] = 0.032f;
                chars.saturationHarmonics[2] = 0.003f; chars.saturationHarmonics[3] = 0.004f;
                chars.saturationHarmonics[4] = 0.002f;
                chars.compressionRatio = 0.05f; chars.compressionAttack = 0.15f; chars.compressionRelease = 80.0f;
                chars.phaseShift = 0.04f; chars.crosstalkAmount = -55.0f;
                break;
        }
        return chars;
    }

    // Per-machine/speed head-bump target; gain is PRE tape-emphasis (updateFilters multiplies by lfEmphasis * 0.8).
    struct HeadBump { float freq, gain, q; };
    HeadBump getHeadBump (TapeMachine machine, TapeSpeed speed) const noexcept
    {
        if (machine == Swiss)
        {
            switch (speed)   // Swiss measured bump @30 Hz: +1.4/+2.8/+2.4 at
            {                // 7.5/15/30 IPS (keeps a strong LF bump even at 30).
                case Speed_7_5_IPS:  return { 27.0f, 4.80f, 0.9f };
                case Speed_15_IPS:   return { 30.0f, 6.20f, 0.9f };
                case Speed_30_IPS:   return { 50.0f, 5.20f, 0.6f };  // broad bump (+2.5 @100)
                case Speed_3_75_IPS: return { 24.0f, 4.40f, 0.9f };  // non-std on Swiss; extrapolated
            }
        }
        switch (speed)   // American (American) measured bump @30 Hz: +2.3 (7.5),
        {                // +3.0 (15), and a -4.7 LF DIP at 30 IPS (negative gain).
            case Speed_7_5_IPS:  return { 32.0f,  4.40f, 1.3f };
            case Speed_15_IPS:   return { 32.0f,  5.10f, 1.3f };
            case Speed_30_IPS:   return { 31.0f, -3.70f, 2.0f };
            case Speed_3_75_IPS: return { 33.0f,  2.50f, 1.2f };  // 3.75 IPS: tuned vs American (modest LF bump)
        }
        return { 32.0f, 5.10f, 1.3f };
    }

    TapeCharacteristics getTapeCharacteristics (TapeType type)
    {
        TapeCharacteristics chars{};
        switch (type)
        {
            case FormulaClassic:
                chars.coercivity = 0.78f; chars.retentivity = 0.82f; chars.saturationPoint = 0.88f;
                chars.hysteresisAmount = 0.12f; chars.hysteresisAsymmetry = 0.02f;
                chars.noiseFloor = -60.0f; chars.modulationNoise = 0.025f; chars.lfEmphasis = 1.12f; chars.hfLoss = 0.92f;
                break;
            case FormulaHighOutput:
                chars.coercivity = 0.92f; chars.retentivity = 0.95f; chars.saturationPoint = 0.64f;
                chars.hysteresisAmount = 0.06f; chars.hysteresisAsymmetry = 0.01f;
                chars.noiseFloor = -64.0f; chars.modulationNoise = 0.015f; chars.lfEmphasis = 1.05f; chars.hfLoss = 0.96f;
                break;
            case FormulaModern:
                // American/modern high-output formula: higher output/lower noise than
                // classic formulation, just under high-output formula (reference orders 250<classic formulation<modern formulation<high-output formula). Starting row
                // interpolated classic formulation<->high-output formula; retuned vs the reference modern formulation (private calibration analysis tape).
                chars.coercivity = 0.85f; chars.retentivity = 0.89f; chars.saturationPoint = 0.72f;
                chars.hysteresisAmount = 0.09f; chars.hysteresisAsymmetry = 0.015f;
                chars.noiseFloor = -62.0f; chars.modulationNoise = 0.018f; chars.lfEmphasis = 1.08f; chars.hfLoss = 0.94f;
                break;
            case FormulaVintage:
                chars.coercivity = 0.70f; chars.retentivity = 0.75f; chars.saturationPoint = 0.80f;
                chars.hysteresisAmount = 0.18f; chars.hysteresisAsymmetry = 0.035f;
                chars.noiseFloor = -55.0f; chars.modulationNoise = 0.035f; chars.lfEmphasis = 1.18f; chars.hfLoss = 0.87f;
                break;
            default:
                chars = getTapeCharacteristics (FormulaClassic);
                break;
        }
        return chars;
    }

    SpeedCharacteristics getSpeedCharacteristics (TapeSpeed speed)
    {
        SpeedCharacteristics chars{};
        switch (speed)
        {
            case Speed_7_5_IPS:
                chars.headBumpMultiplier = 1.5f; chars.hfExtension = 0.7f; chars.noiseReduction = 1.0f;
                chars.flutterRate = 3.5f; chars.wowRate = 0.33f;
                break;
            case Speed_15_IPS:
                chars.headBumpMultiplier = 1.0f; chars.hfExtension = 1.0f; chars.noiseReduction = 0.7f;
                chars.flutterRate = 5.0f; chars.wowRate = 0.5f;
                break;
            case Speed_30_IPS:
                chars.headBumpMultiplier = 0.7f; chars.hfExtension = 1.3f; chars.noiseReduction = 0.5f;
                chars.flutterRate = 7.0f; chars.wowRate = 0.8f;
                break;
            case Speed_3_75_IPS:   // slowest: biggest bump, most HF loss, most noise, slowest W&F
                chars.headBumpMultiplier = 1.8f; chars.hfExtension = 0.5f; chars.noiseReduction = 1.3f;
                chars.flutterRate = 2.5f; chars.wowRate = 0.22f;
                break;
            default:
                chars = getSpeedCharacteristics (Speed_15_IPS);
                break;
        }
        return chars;
    }

    void updateFilters (TapeMachine machine, TapeSpeed speed, TapeType type,
                        float biasAmount, EQStandard eqStandard, int headWidth)
    {
        auto machineChars = getMachineCharacteristics (machine);
        auto tapeChars = getTapeCharacteristics (type);
        auto speedChars = getSpeedCharacteristics (speed);

        float preEQ_tauNum = 125.0f;
        float preEQ_tauDen = 50.0f;

        switch (eqStandard)
        {
            case NAB:
                switch (speed)
                {
                    case Speed_7_5_IPS:  preEQ_tauNum = 225.0f; preEQ_tauDen = 90.0f; break;
                    case Speed_15_IPS:   preEQ_tauNum = 125.0f; preEQ_tauDen = 50.0f; break;
                    case Speed_30_IPS:   preEQ_tauNum = 44.0f;  preEQ_tauDen = 17.5f; break;
                    case Speed_3_75_IPS: preEQ_tauNum = 300.0f; preEQ_tauDen = 120.0f; break; // NAB 3.75 (bigger record boost)
                }
                break;
            case CCIR:
                switch (speed)
                {
                    case Speed_7_5_IPS:  preEQ_tauNum = 175.0f; preEQ_tauDen = 70.0f; break;
                    case Speed_15_IPS:   preEQ_tauNum = 88.0f;  preEQ_tauDen = 35.0f; break;
                    case Speed_30_IPS:   preEQ_tauNum = 36.0f;  preEQ_tauDen = 17.5f; break;
                    case Speed_3_75_IPS: preEQ_tauNum = 230.0f; preEQ_tauDen = 95.0f; break;
                }
                break;
        }

        preEmphasisEQ.setPreEmphasis (preEQ_tauNum, preEQ_tauDen);
        deEmphasisEQ.setDeEmphasis   (preEQ_tauDen, preEQ_tauNum);

        bool isPrecision = (machine == Swiss);

        phaseSmear.setMachineCharacter (isPrecision);

        // Re-prepare the noise generator ONLY when the speed (or, via reset(), the sample
        // rate) actually changes — its prepare() calls reset() which zeros the pink/tilt/
        // scrape state. Calling it on every updateFilters (bias automation, head-width
        // changes, etc.) restarted the idle hiss mid-stream (an audible click); those
        // updates don't touch the noise spectrum, which depends only on speed + rate.
        if (! m_noiseCacheValid || speed != m_lastNoiseSpeed)
        {
            improvedNoiseGen.prepare (currentSampleRate, static_cast<int> (speed));
            m_lastNoiseSpeed = speed;
            m_noiseCacheValid = true;
        }

        const HeadBump hb = getHeadBump (machine, speed);
        float headBumpFreq = hb.freq;
        float headBumpGain = hb.gain * tapeChars.lfEmphasis * 0.8f;
        float headBumpQ    = hb.q;

        // CCIR/IEC has no LF pre-emphasis (unlike NAB's 3180 us LF boost), so the American
        // reads ~5-6 dB thinner in the lows under CCIR — a dip, not a bump. Trim the
        // American head-bump gain (into the negative, floored by the -6 clamp below).
        // The Swiss's CCIR low end already matches, so Swiss is left alone. NOT at 30 IPS,
        // where the American's NAB and CCIR low ends converge (both ~-4.7 dB @30 Hz — short
        // wavelengths, minimal LF pre-emphasis either way, so the trim would over-cut).
        if (machine == American && eqStandard == CCIR && speed != Speed_30_IPS)
            headBumpGain -= 5.5f;

        // American Head Width: the 1" head stack rolls off the deep lows (~-1.6 dB
        // @30 Hz vs 1/2") but leaves 50 Hz+ intact — a sub-40 Hz shelf, so it's done
        // with a raised dc-blocker below (not a head-bump trim, which would eat 50 Hz).
        // HF is the headWidthFilter above. American only (the Swiss has no head width).

        // Swiss clamps wider (lower freq, higher gain); American allows a low bump
        // that survives the LF highpass, and a NEGATIVE gain (LF dip) for 30 IPS
        // where the American rolls the low end off instead of bumping it.
        const float bumpFreqMin = (machine == Swiss) ? 20.0f : 28.0f;
        const float bumpGainMax = (machine == Swiss) ? 7.0f : 6.5f;
        const float bumpGainMin = (machine == Swiss) ? 1.5f : -6.0f;
        headBumpFreq = std::clamp (headBumpFreq, bumpFreqMin, 120.0f);
        headBumpQ    = std::clamp (headBumpQ, 0.7f, 2.0f);
        headBumpGain = std::clamp (headBumpGain, bumpGainMin, bumpGainMax);

        headBumpFilter.setCoeffs (DBiquad::peak (currentSampleRate,
            static_cast<double> (headBumpFreq), static_cast<double> (headBumpGain),
            static_cast<double> (headBumpQ)));

        // The maxFilterFreq pre-clamp that used to guard the four corners below is
        // gone: DBiquad clamps at the same 0.45 ceiling internally. Checked that the
        // removal is bit-exact rather than assumed: the old path took
        // float(currentSampleRate * 0.45) while the new one clamps in double, and
        // those can differ by an ulp in principle, but across every host rate in the
        // byte-compare matrix and every reachable hfCutoff the double product rounds
        // to the same value, so the designed corner is identical.
        // Both reference decks keep HF far more extended than the shared 0.7/1.0/1.3
        // per-speed rolloff. American: ~flat to 15 kHz at every speed. Swiss:
        // bright at 15/30 IPS, ~-2 dB @15k at 7.5 IPS.
        float hfExt = speedChars.hfExtension;
        if (machine == American)
            hfExt = (speed == Speed_3_75_IPS) ? 0.45f      // 3.75 IPS: heavy HF gap-loss (~9k LP), tuned vs American
                  : (speed == Speed_7_5_IPS) ? 1.30f : (speed == Speed_30_IPS ? 0.90f : 1.1f);
        else // Swiss (3.75 non-standard — reuse the 7.5 value)
            hfExt = (speed == Speed_3_75_IPS) ? 1.10f
                  : (speed == Speed_7_5_IPS) ? 1.10f : (speed == Speed_30_IPS ? 1.50f : 1.5f);
        float hfCutoff = machineChars.hfRolloffFreq * hfExt * tapeChars.hfLoss;
        // LOAD-BEARING, do not delete as "redundant with the designer clamp". It is
        // not redundant: the non-3.75-IPS branch below derives hfShelfFreq as
        // hfCutoff * 0.6, so this clamp sets a DOWNSTREAM corner as well as the one
        // designed on the next line. (The 3.75-IPS branch takes a fixed 11 kHz
        // literal and never reads hfCutoff, so that speed shows nothing.) The case
        // that breaks is Swiss at 15 or 30 IPS, where hfRolloffFreq 22000 * hfExt 1.5
        // * hfLoss lands near 31.7 kHz: removing this clamp moved the shelf from
        // 0.45*fs*0.6 to 0.6 * the raw 31.7 kHz and broke byte-identity at 22.05 kHz
        // and 32 kHz. Measured, not theorised. The designer's internal clamp still
        // backstops the line below.
        hfCutoff = std::min (hfCutoff, static_cast<float> (currentSampleRate * kTapeDesignFreqRatio));
        hfLossFilter1.setCoeffs (DBiquad::lowPass (currentSampleRate, static_cast<double> (hfCutoff), 0.707));

        // American tracks nearly flat to ~15 kHz, so American's HF-loss shelves are scaled right down.
        const float hfLossScale = (machine == Swiss) ? 0.3f : 0.2f;

        // 3.75 IPS: the American keeps a flat ~5 kHz shoulder then drops off a cliff past
        // 10 kHz. hfLossFilter1's 2-pole gives the shoulder; hfLossFilter2 here adds
        // the extra top-octave cliff (high-shelf ~11 kHz) that a single 2-pole can't.
        if (speed == Speed_3_75_IPS)
        {
            hfLossFilter2.setCoeffs (DBiquad::shelf (currentSampleRate,
                11000.0, -3.5, 0.5, true));
        }
        else
        {
            float hfShelfFreq = hfCutoff * 0.6f;
            hfLossFilter2.setCoeffs (DBiquad::shelf (currentSampleRate, static_cast<double> (hfShelfFreq),
                static_cast<double> (-2.0f * tapeChars.hfLoss * hfLossScale), 0.5, true));
        }

        const bool wasSlow900Presence = m_slowModernPresence;
        m_slowModernPresence = (machine == American && speed == Speed_3_75_IPS && type == FormulaModern);
        // Clear retained biquad state on any activation/deactivation transition so a stale
        // filter history cannot fire a transient when the American / 3.75 IPS / Modern
        // combination is re-enabled after being off.
        if (m_slowModernPresence != wasSlow900Presence)
        {
            slowModernLowMid.reset();
            slowModernPresencePeak.reset();
        }
        slowModernLowMid.setCoeffs (DBiquad::peak (currentSampleRate, 430.0, -2.1, 1.0));
        slowModernPresencePeak.setCoeffs (DBiquad::peak (currentSampleRate, 2620.0, 6.38, 1.30));

        // American Head Width HF character (American only; neutral at 1/2" so the
        // reference stays byte-identical and the filter is skipped in the chain). Both
        // 1/4" and 1" read brighter than 1/2" through the upper mids: a peak ~7.5 kHz
        // that tapers by 15 kHz. 1" is the hotter, LF-lighter head (see the LF trim above).
        {
            const double oneInchGain = speed == Speed_30_IPS ? 1.8 : 3.2;
            const double hwGain = headWidth == 0 ? 2.5 : headWidth == 2 ? oneInchGain : 0.0;
            headWidthFilter.setCoeffs (DBiquad::peak (currentSampleRate, 7500.0, hwGain, 0.9));
        }

        float gapLossFreq = speed == Speed_3_75_IPS ? 5000.0f
                          : (speed == Speed_7_5_IPS ? 8000.0f : (speed == Speed_30_IPS ? 15000.0f : 12000.0f));
        // 3.75 IPS: the hfLossFilter1 LP already supplies the (large) HF rolloff, so
        // no extra gap-loss shelf (it only dragged the 5 kHz shoulder down).
        float gapLossAmount = (speed == Speed_3_75_IPS ? 0.0f
                          : (speed == Speed_7_5_IPS ? -3.0f : (speed == Speed_30_IPS ? -0.5f : -1.5f))) * hfLossScale;
        gapLossFilter.setCoeffs (DBiquad::shelf (currentSampleRate, static_cast<double> (gapLossFreq),
            static_cast<double> (gapLossAmount), 0.707, true));

        // Both decks brighten HF when under-biased and flatten when over-biased (bias shelf).
        float biasFreq, biasGainDb;
        if (machine == Swiss) { biasFreq = 8000.0f; biasGainDb = -(biasAmount - 0.5f) * 8.0f + 1.0f; }
        else                     { biasFreq = 7000.0f; biasGainDb = (0.5f - biasAmount) * 5.0f + 1.5f; }
        biasFilter.setCoeffs (Biquad::shelf (currentSampleRate, biasFreq, biasGainDb, 0.707f, true));

        // DC blocker: 1st-order (6 dB/oct). Both reference decks keep a broad LF head bump nearly
        // flat down to ~10-15 Hz, then roll off gently below — a 2nd-order Butterworth corner
        // (old 25 Hz Swiss / 15 Hz Classic) ate that bump and added ~5-7 ms of excess group
        // delay at 30 Hz vs the reference (measured, private calibration analysis), which doubled the kick 10-90%
        // attack time (9.3 vs 4.2 ms). A gentle 1st-order corner (Swiss 18 Hz / Classic 10 Hz)
        // restores the reference's kick attack and 20-30 Hz magnitude while still killing DC and
        // leaving the driven-preset 30 Hz levels (high-output formula calibration) within their gate.
        // Swiss 30 IPS keeps the original 2nd-order 12 Hz corner: that exception exists so
        // the broad 30 IPS head bump reaches 30 Hz, its GD@50-80 Hz is already low (no kick
        // penalty), and the driven-high-output formula 30 IPS preset fit depends on its exact 30 Hz level.
        if (machine == Swiss && speed == Speed_30_IPS)
            dcBlocker.setCoeffs (DBiquad::highPass (currentSampleRate, 12.0, 0.707));
        else
        {
            double dcBlockFreq = (machine == Swiss) ? 18.0 : 10.0;
            // American 1" head: raise the corner to shed the deep lows (matches the reference)
            // without touching 50 Hz+. 1/4" and 1/2" keep the base corner.
            if (machine == American && headWidth == 2) dcBlockFreq = 20.0;
            dcBlocker.setCoeffs (DBiquad::highPass1 (currentSampleRate, dcBlockFreq));
        }

        // Per-machine unity trim for the level-neutral tape core (see m_machineMakeupGain):
        // +0.4 dB (Swiss) / -0.5 dB (American) lands -12 dBFS in -> -12 dBFS out.
        m_machineMakeupGain = dbToGain (machine == Swiss ? 0.4f : -0.5f);

        // Cache the Swiss waveshaper drive (block-constant): base x per-tape feel x bias factor; hoisted out of the audio loop.
        const float tapeFormScale = 2.0f * (1.0f - tapeChars.saturationPoint) + 0.6f;
        const float biasDrive = std::clamp (std::exp (4.0f * (0.5f - biasAmount)), 0.2f, 5.0f);
        m_swissDrive = 2.8f * tapeFormScale * biasDrive;
        m_swissDriveInv = 1.0f / m_swissDrive;

        // American waveshaper drive: same staging as the Swiss but a STEEPER bias curve (the American is far more bias-sensitive).
        const float americanBiasDrive = std::clamp (std::exp (6.5f * (0.5f - biasAmount)), 0.15f, 9.0f);
        m_americanDrive = kAmericanDriveBase * tapeFormScale * americanBiasDrive;
        m_americanDriveInv = 1.0f / m_americanDrive;

        // Emphasis-rebalance G / 1-G pair (per-machine, always active). Values chosen via the
        // emphasis_model.py sweep methodology (which validated a high-shelf lever); the shipped
        // DSP uses a 5 kHz peak (Q 2.0) instead, whose gains were confirmed by the measured gate
        // table on the built plugin, not by that model directly: the LF-shelf drives the tape
        // harder at LF to raise the two-tone IMD; the HF peak (@~5 kHz) restores the 5th-harmonic energy the tape
        // de-emphasis attenuates. G (pre-shaper) = LF-shelf BOOST + HF-peak NOTCH; 1-G
        // (post-shaper) = HF-peak BOOST + LF-shelf CUT — the exact inverse, so the linear FR
        // is preserved (verified numerically) while the shaper-born products are re-weighted.
        // Swiss's 3rd is strong (not nulled) so its HF peak is gentler to protect the 3rd/THD;
        // the Classic's 3rd sits in a level-dependent null so it tolerates a hotter peak.
        const double fsE = currentSampleRate;
        const float  emphLfDb = (machine == Swiss) ? 2.0f : 3.0f;   // LF drive boost (IMD lever)
        const float  emphHfDbBase = (machine == Swiss) ? 3.0f : 4.0f;   // HF peak boost (5th lever)
        constexpr double kEmphLfFc = 150.0, kEmphLfQ = 0.5;
        constexpr double kEmphHfFc = 5000.0, kEmphHfQ = 2.0;
        // The HF peak lifts the 5th-region harmonics; at the reference bias (biasDrive == 1) it
        // runs at full gain. Under-bias drives the shaper MUCH harder (biasDrive up to 9x), where
        // the shaper's own 5th already explodes — amplifying THAT with the peak inflates the
        // (already-overshooting) under-bias THD. Fade the peak by 1/biasDrive (clamped to 1) so
        // the reference 5th/IMD win is preserved but the under-bias overshoot is not made worse.
        // The LF shelf is NOT faded: it drives 150 Hz, which does not affect the 1 kHz under-bias
        // THD, and the IMD is measured at the reference bias anyway.
        const float biasDriveForEmph = (machine == Swiss) ? biasDrive : americanBiasDrive;
        const float emphHfDb = emphHfDbBase * std::clamp (1.0f / biasDriveForEmph, 0.0f, 1.0f);
        emphLfPre.setCoeffs  (DBiquad::shelf (fsE, kEmphLfFc,  emphLfDb, kEmphLfQ, false));
        emphLfPost.setCoeffs (DBiquad::shelf (fsE, kEmphLfFc, -emphLfDb, kEmphLfQ, false));
        emphHfPre.setCoeffs  (DBiquad::peak  (fsE, kEmphHfFc, -emphHfDb, kEmphHfQ));
        emphHfPost.setCoeffs (DBiquad::peak  (fsE, kEmphHfFc,  emphHfDb, kEmphHfQ));

        // A tiny inverse shelf pair reduces only the shaper's near-Nyquist drive.
        // At 19 kHz, -0.6 dB before an odd-order shaper suppresses its fifth-order
        // fold by roughly 3 dB; +0.6 dB afterward restores the linear signal.
        constexpr double kAliasHfFc = 12000.0, kAliasHfQ = 0.7;
        constexpr double kAliasHfDb = 0.6;
        aliasHfPre.setCoeffs  (DBiquad::shelf (fsE, kAliasHfFc, -kAliasHfDb, kAliasHfQ, true));
        aliasHfPost.setCoeffs (DBiquad::shelf (fsE, kAliasHfFc,  kAliasHfDb, kAliasHfQ, true));
    }
};

//==============================================================================
// TapeMachineSettings — everything a host or a preset sets on the tape machine: the
// parameter atomics and their setters, apart from the DSP that runs on them, so that a full
// set of settings can be held, and handed over, without an instance to process it.
// A setting added here goes into eachSetting(), which the copy and the comparison both go
// through, and into SettingsCopyTest as well: one forgotten in eachSetting() alone turns that
// test red, one forgotten in both is caught by nothing.
// No virtuals: the DSP derives from it and is never deleted through this type.
//==============================================================================
class TapeMachineSettings
{
public:
    // The lowpass is open (its output dropped) at and above this frequency. The DSP, the
    // switcher's input delay and the tests all read this one value, so they cannot disagree
    // about when the filter is engaged.
    static constexpr float kLowpassOpenHz = 19000.0f;

    void setTapeMachine (int idx)  noexcept { pMachine.store (clampI (idx, 0, 1), std::memory_order_relaxed); }
    void setTapeSpeed   (int idx)  noexcept { pSpeed.store (clampI (idx, 0, 3), std::memory_order_relaxed); }
    void setTapeType    (int idx)  noexcept { pType.store (clampI (idx, 0, 3), std::memory_order_relaxed); }
    void setSignalPath  (int idx)  noexcept { pSignalPath.store (clampI (idx, 0, 3), std::memory_order_relaxed); }
    void setEqStandard  (int idx)  noexcept { pEqStandard.store (clampI (idx, 0, 1), std::memory_order_relaxed); }
    void setInputGainDb (float db) noexcept { pInputGainDb.store (db, std::memory_order_relaxed); }
    void setSaturation  (float pct)noexcept { pSaturation.store (pct, std::memory_order_relaxed); }  // DEAD in the JUCE source; kept for parity
    void setBias        (float pct)noexcept { pBias.store (pct, std::memory_order_relaxed); }
    void setCalibration (int idx)  noexcept { pCalibration.store (clampI (idx, 0, 3), std::memory_order_relaxed); }
    void setAutoCal     (bool b)   noexcept { pAutoCal.store (b, std::memory_order_relaxed); }
    void setHighpassHz  (float hz) noexcept { pHighpassHz.store (hz, std::memory_order_relaxed); }
    void setLowpassHz   (float hz) noexcept { pLowpassHz.store (hz, std::memory_order_relaxed); }
    void setNoiseAmount (float pct)noexcept { pNoiseAmount.store (pct, std::memory_order_relaxed); }
    void setNoiseEnabled(bool b)   noexcept { pNoiseEnabled.store (b, std::memory_order_relaxed); } // DEAD gate in the JUCE source; kept for parity
    void setWow         (float pct)noexcept { pWow.store (pct, std::memory_order_relaxed); }
    void setFlutter     (float pct)noexcept { pFlutter.store (pct, std::memory_order_relaxed); }
    void setOutputGainDb(float db) noexcept { pOutputGainDb.store (db, std::memory_order_relaxed); }
    void setAutoComp    (bool b)   noexcept { pAutoComp.store (b, std::memory_order_relaxed); }
    void setOversampling(int idx)  noexcept { pOversampling.store (clampI (idx, 0, 2), std::memory_order_relaxed); }
    void setHeadWidth   (int idx)  noexcept { pHeadWidth.store (clampI (idx, 0, 2), std::memory_order_relaxed); } // American only
    // American front-panel toggles (American only; ignored on the Swiss). All default On.
    void setCrosstalk        (bool b) noexcept { pCrosstalk.store (b, std::memory_order_relaxed); }
    void setWowFlutterEnabled(bool b) noexcept { pWowFlutterOn.store (b, std::memory_order_relaxed); }
    void setTransformer      (bool b) noexcept { pTransformer.store (b, std::memory_order_relaxed); }
    void setReproLf     (float db) noexcept { pReproLf.store  (db, std::memory_order_relaxed); } // advanced repro-head 4-band EQ
    void setReproLmf    (float db) noexcept { pReproLmf.store (db, std::memory_order_relaxed); }
    void setReproHmf    (float db) noexcept { pReproHmf.store (db, std::memory_order_relaxed); }
    void setReproHf     (float db) noexcept { pReproHf.store  (db, std::memory_order_relaxed); }
    void setReproSubBell(float db) noexcept { pReproSubBell.store (db, std::memory_order_relaxed); } // per-preset 31 Hz Q2.5 sub-bell
    void setLevelHmfTrim(float db) noexcept { pLevelHmfTrim.store (db, std::memory_order_relaxed); }
    void setLevelHfTrim (float db) noexcept { pLevelHfTrim.store  (db, std::memory_order_relaxed); }
    // Clamped to the declared param range: DuskSVF::setResonance only guards the LOW side
    // (Q < 0.05), so an out-of-range value from a malformed state file or a host that does not
    // fix values to the declared range would drive R2 -> 0 and leave an undamped resonator at
    // the LP cutoff. This is the only param whose failure mode is self-oscillation.
    void setLpQ         (float q)  noexcept { pLpQ.store (std::clamp (q, 0.5f, 2.5f), std::memory_order_relaxed); } // lowpass resonance (preset data)
    void setProgHmfTrim (float db) noexcept { pProgHmfTrim.store (db, std::memory_order_relaxed); } // program-keyed above-anchor presence (Phase C)
    void setProgHfTrim  (float db) noexcept { pProgHfTrim.store  (db, std::memory_order_relaxed); } // program-keyed above-anchor top-octave (Phase C)
    void setProgLfTrim  (float db) noexcept { pProgLfTrim.store  (db, std::memory_order_relaxed); } // program-keyed deep-sub bloom (EAR-GREEN)
    void setPlaybackTrim (float db) noexcept { pPlaybackTrim.store (db, std::memory_order_relaxed); }
    void setSustainPresence (float db) noexcept { pSustainPresence.store (db, std::memory_order_relaxed); }
    void setSustainUpperMid (float db) noexcept { pSustainUpperMid.store (db, std::memory_order_relaxed); }
    void setSustainAir (float db) noexcept { pSustainAir.store (db, std::memory_order_relaxed); }
    void setBypass      (bool b)   noexcept { pBypass.store (b, std::memory_order_relaxed); }

    // Takes every setting of `other`. One load and one store per setting, not a snapshot:
    // a setter running on `other` at the same time lands before or after its own value,
    // and one running on this object at the same time may be overwritten by the copy.
    void copySettingsFrom (const TapeMachineSettings& other) noexcept;

    // Machine, speed and calibration as one number, the speed being the one the deck runs
    // at: the settings whose change alone makes a path burst if its state is kept (see
    // TapeMachineDSP::BlockSettings::topologyKey, which packs one block's reading the same way).
    uint32_t topologyKey() const noexcept;
    // Whether every setting has the value it has in `other`, to the bit. (Not a number made
    // of them all: two values that change together can leave such a number as it was.)
    bool sameSettingsAs (const TapeMachineSettings& other) const noexcept;
    float inputGainDb() const noexcept { return pInputGainDb.load (std::memory_order_relaxed); }
    float outputGainDb() const noexcept { return pOutputGainDb.load (std::memory_order_relaxed); }
    // Gain Link: the output is the inverse of Input and the stored Output is not used.
    bool  isGainLinked() const noexcept { return pAutoComp.load (std::memory_order_relaxed); }
    // Bypass or the Thru path: the input goes out untouched and nothing is processed.
    bool isPassthrough() const noexcept;
    int  signalPath() const noexcept { return clampI (pSignalPath.load (std::memory_order_relaxed), 0, 3); }
    int  tapeMachine() const noexcept { return clampI (pMachine.load (std::memory_order_relaxed), 0, 1); }
    int  tapeType() const noexcept { return pType.load (std::memory_order_relaxed); }
    float lowpassHz() const noexcept { return pLowpassHz.load (std::memory_order_relaxed); }
    float lowpassQ() const noexcept  { return pLpQ.load (std::memory_order_relaxed); }
    // The speed the deck runs at (the Swiss deck runs 3.75 IPS at 15).
    int  tapeSpeed() const noexcept { return effectiveSpeedIndex (tapeMachine(), pSpeed.load (std::memory_order_relaxed)); }

protected:
    template <class A, class B, class Fn>
    static void eachSetting (A& a, B& b, Fn&& fn) noexcept;     // defined, and used, in the .cpp only
    // The Swiss deck has no 3.75 IPS and runs it at 15.
    static int effectiveSpeedIndex (int machine, int speed) noexcept;
    static uint32_t packTopology (int machine, int effectiveSpeed, int calibration) noexcept
    {
        return static_cast<uint32_t> (machine)
            | (static_cast<uint32_t> (effectiveSpeed) << 1u)
            | (static_cast<uint32_t> (calibration) << 3u);
    }
    static int clampI (int v, int lo, int hi) noexcept { return v < lo ? lo : (v > hi ? hi : v); }

    std::atomic<int>   pMachine{0}, pSpeed{1}, pType{0}, pSignalPath{0}, pEqStandard{0};
    std::atomic<int>   pCalibration{0}, pOversampling{1}, pHeadWidth{1};   // OS default 2x (index 1); headWidth 1 = 1/2"
    std::atomic<float> pInputGainDb{0.0f}, pSaturation{4.0f}, pBias{50.0f};
    std::atomic<float> pHighpassHz{20.0f}, pLowpassHz{20000.0f};
    std::atomic<float> pNoiseAmount{0.0f}, pWow{7.0f}, pFlutter{3.0f}, pOutputGainDb{0.0f};
    std::atomic<float> pReproLf{0.0f}, pReproLmf{0.0f}, pReproHmf{0.0f}, pReproHf{0.0f}; // advanced repro-head 4-band EQ (0 = neutral)
    std::atomic<float> pReproSubBell{0.0f}; // per-preset repro sub-bell 31 Hz Q2.5 (0 = neutral, exact bypass)
    std::atomic<float> pLevelHmfTrim{0.0f}, pLevelHfTrim{0.0f}; // hidden per-preset above-anchor HF curve
    std::atomic<float> pProgHmfTrim{0.0f}, pProgHfTrim{0.0f};   // hidden program-band above-anchor HF trims (Phase C)
    std::atomic<float> pProgLfTrim{0.0f};                        // hidden program-band deep-sub bloom (EAR-GREEN)
    std::atomic<float> pPlaybackTrim{0.0f}, pSustainPresence{0.0f}, pSustainUpperMid{0.0f}, pSustainAir{0.0f};
    std::atomic<float> pLpQ{0.707f};        // lowpass SVF resonance (hidden preset data; 0.707 = the historic fixed Q)
    std::atomic<bool>  pAutoCal{true}, pNoiseEnabled{false}, pAutoComp{true}, pBypass{false};
    // American front-panel toggles — default On = the state the American tuning captured.
    std::atomic<bool>  pCrosstalk{true}, pWowFlutterOn{true}, pTransformer{true};
};

//==============================================================================
// TapeMachineDSP — framework-free equivalent of the JUCE PluginProcessor audio path.
//==============================================================================
class TapeMachineDSP : public TapeMachineSettings
{
public:
    static constexpr int kMaxChannels = 2;
    static constexpr float kLargeInputDropDb = 6.0f;
    // A level of Input that has stood this long is a setting (followInput); the switcher
    // takes levels that have stood as long (and for some blocks) the same way.
    static constexpr float kStandSec = 0.1f;

    // Three ways to start over. prepare() sizes everything for a rate and a block size (it
    // may allocate; setup thread only) and ends in restart(). restart() is the start state
    // for the settings as they stand: the path empty, the smoothers at their targets, the
    // generators at their seeds; after a prepare() it does not allocate. reset() empties the
    // path and the meters and leaves the smoothers and the random generators where they are.
    // The switcher owns preset and large linked gain transitions. Its paths fade
    // between monitor taps and smooth their level controls without clearing the tape.
    enum class Transitions { Standalone, Switcher };
    void prepare (double sampleRate, int maxBlockSize, Transitions mode = Transitions::Standalone);
    void restart() noexcept;
    void reset();
    void processBlock (const float* const* inputs, float* const* outputs, int nCh, int nSamples) noexcept;
    int  latencySamples() const noexcept;
    // The latency of the processing path, whether or not bypass or Thru is on right now.
    int  processingLatencySamples() const noexcept { return activeLatencySamples(); }
    // For the switcher, on the audio thread, before the block: the levels have just been set
    // on a path that is kept on its other settings. See the definition.
    void landOutput() noexcept;
    // The meters go on from where `other`'s are: for a path that takes over from another one
    // in running programme, so that the readings do not start from zero at the handover.
    void copyMeterStateFrom (const TapeMachineDSP& other) noexcept;

    float getVuL() const noexcept { return vuL.load (std::memory_order_relaxed); }
    float getVuR() const noexcept { return vuR.load (std::memory_order_relaxed); }
    // Pre-processing input peak (for a UI In/Out meter switch). Metering only.
    float getInVuL() const noexcept { return inVuL.load (std::memory_order_relaxed); }
    float getInVuR() const noexcept { return inVuR.load (std::memory_order_relaxed); }
    // INPUT (record-node) sample-peak hold (instant attack, ~300 ms release), taken post-
    // input-gain / PRE-tape during normal processing and from the raw passthrough input while
    // bypassed or operating in Thru mode.
    // Retained for diagnostic metering; kept separate from the mean-abs VU integrator.
    float getInPeakL() const noexcept { return inPeakL.load (std::memory_order_relaxed); }
    float getInPeakR() const noexcept { return inPeakR.load (std::memory_order_relaxed); }
    // OUTPUT (final post-everything) sample-peak hold (instant attack, ~300 ms release),
    // taken on the buffer the host receives. Retained for diagnostic metering only.
    float getOutPeakL() const noexcept { return outPeakL.load (std::memory_order_relaxed); }
    float getOutPeakR() const noexcept { return outPeakR.load (std::memory_order_relaxed); }

private:
    bool cleanStartOnInputDrop = true;

    // Oversampling is PINNED at 2x. The reference decks this emulates have no OS control, and the
    // 4x mode is un-tuned (~0.3-0.5 dB dark in the top octave — the IIR chain and all 20
    // factory presets were joint-fit at the 2x core). The Oversampling parameter is retained
    // for state round-trip (old sessions with 1x/4x load fine) but IGNORED by the DSP: this is
    // the single coercion point feeding prepare(), the processBlock reconfigure, and
    // latencySamples(), so the tuned 2x core always runs regardless of the stored choice.
    static int factorFromChoice (int /*storedChoice*/) noexcept { return 2; }

    int activeLatencySamples() const noexcept;
    struct BlockSettings
    {
        int machine = 0, speed = 0, calibration = 0;    // in range; the speed the core runs at
        int signalPath = 0;                             // in range
        float inputGainDb = 0.0f;
        uint32_t topologyKey() const noexcept;
    };
    BlockSettings readBlockSettings() const noexcept;
    void followHarmonicContent (const float* const* inputs, int nCh, int nSamples,
                                float lowBandDb, bool enabled, bool snap) noexcept;
    // The settings a block is compared by, one 32-bit word each (see settingsPrint()).
    static constexpr size_t kSettingsPrintWords = 33;
    using SettingsPrint = std::array<uint32_t, kSettingsPrintWords>;
    SettingsPrint settingsPrint (const BlockSettings& now) const noexcept;
    bool clearSignalState (bool keepOutputTail) noexcept;
    void clearLevelFollowers() noexcept;
    void applyFactor (int newFactor);   // reconfigure internal DSP for an OS-factor change

    // --- config ---
    double baseSampleRate = 44100.0;
    int    maxBlock = 512;
    // Raised-cosine weights at the pinned oversampled rate, allocated in prepare().
    // A negative position means the first processed block snaps to its requested tap.
    std::vector<float> monitorRamp;
    struct
    {
        int position = -1;
        TapeCore::SignalPath tapePath = TapeCore::Repro;
    } monitor;
    double maxOsRate = 176400.0;
    int    currentFactor = 4;
    double currentOsRate = 176400.0;

    // --- per-channel DSP ---
    TapeCore   coreL, coreR;
    WowFlutterProcessor sharedWowFlutter;
    // Late decimator reads: the schedule activeLatencySamples() and kPathDelaySec were
    // measured on (a 22.5-sample round trip at 2x for the 23 osL.latency() counts).
    // Whole-sample reads would put every path half a sample later, and the two decks'
    // best delays (86.8 to 87.4 samples at 44.1 kHz, 87.0 to 87.8 at 48 kHz) would no
    // longer round to one figure.
    OversamplerT<hbtaps::StageA, DecimatorReads::Late> osL, osR;
    DuskSVF hpL, hpR, lpL, lpR;

    // --- smoothers ---
    // inGain/outGain hold dB, not linear gain (dbToGain applied per ramp sample): with
    // the gain link on, dB-domain one-poles cancel exactly so in*out stays at unity
    // through a transition. Linear-domain smoothing of g and 1/g bulged the product
    // by up to ~+13 dB on a large preset-switch gain step. Nothing measures or matches
    // level after the tape: with the link on, Output is minus Input and that is all.
    SmoothedValue inGain;                   // base-rate ramp, dB (shared by L/R)
    SmoothedValue outGain;                  // OS-rate ramp, dB (shared by L/R)
    SmoothedValue playbackGain;             // OS-rate linear gain of the repro electronics
    float outGainRampFrom = 0.0f;           // where the current Output move started
    int pairedOutputWait = 0;               // OS samples before a paired Output rise resumes
    // What the output gain has in front of it: inGain as it was inToOutSamples base samples
    // ago (the upsampler, the two stages and the wow and flutter line lie between the two
    // gains). The oldest value, at inGainHeardAt, aligns paired Input and Output moves.
    static constexpr int kInGainHeardMost = 128;
    std::array<float, kInGainHeardMost> inGainHeard {};
    int inGainHeardAt = 0, inToOutSamples = 1;
    // For landOutput(): what Output has answered for. When Output was last asked to move,
    // inGainFrom was asked of Input (after a new run, the Input that stood), and Output's own
    // ramp goes with Input's ramp to it.
    // - inHeardThen: what the output was hearing of Input then, moved along as the output
    //   hears the stretch from there to inGainFrom (followInput).
    // - inAnswered: that ramp of Input, inGain as it was then aimed at the Input asked for
    //   then (after a new run, the Input that stood) and run on the same arithmetic, so that
    //   it is the bits inGain would have had Input not moved since. The output hears it
    //   inToOutSamples later, so it waits inAnsweredWait more base samples before it moves
    //   (until then the output hears what inGain was: inGainHeard).
    // And the Output asked for then.
    float inGainFrom = 0.0f, inHeardThen = 0.0f, lastOutTargetDb = 0.0f;
    SmoothedValue inAnswered;
    int inAnsweredWait = 0;
    void answerInput (float inputTarget) noexcept;
    float inAnsweredHeard() const noexcept;
    // For how long the Input that is asked for has stood, in base samples, up to
    // inputStandSamples (kStandSec): a level of Input that has stood that long is a
    // setting, and a move from it starts a new run (followInput).
    int inputStoodSamples = 0, inputStandSamples = 1;
    void followInput (float inputTarget) noexcept;
    // The rest of a landing, dB on top of outGain, and how much of it goes per sample.
    float outLandingDb = 0.0f, outLandingStep = 0.0f;
    void fillInGainHeard (float db) noexcept;
    void startInGainHeard (float db) noexcept;
    // A preset-sized change starts from a clean state (see processBlock).
    float lastInputGainDb = 0.0f;
    uint32_t lastTopologyKey = 0u;
    bool wasPassthrough = false;             // the last block was bypassed or Thru
    int cleanFadeLeft = 0, cleanFadeSamples = 1;                // input fade-in after a clean start
    int sinceCleanStart = 0, cleanGainHoldSamples = 0;          // a lone Input jump counts once per hold
    int cleanSettleLeft = 0, cleanSettleSamples = 0;            // later parts of the same change
    int cleanSettleRestartsLeft = 0;
    SettingsPrint lastSettingsPrint {};
    // What was playing runs out: a pulse that starts at the last value and comes back to
    // zero with no net area, v e^(-t/tau) (1 - t/tau). The cut is then neither a step (it
    // starts where the signal was) nor a thump (it has no DC). In samples it is
    // v a^n (1 - s n) with a = e^(-1/tau), and s = (1 - a) / a rather than 1/tau, which is
    // the slope that makes the SUM of the samples zero, not only the integral. A value that
    // is not finite, or absurdly large, is not run out at all.
    struct RunOut
    {
        float p = 0.0f, q = 0.0f;           // v a^n and v n a^n
        static float slopeFor (float decay) noexcept { return decay > 0.0f ? (1.0f - decay) / decay : 0.0f; }
        void start (float value) noexcept
        {
            p = std::abs (value) < 64.0f ? value : 0.0f;    // false for NaN and inf
            q = 0.0f;
        }
        bool running() const noexcept { return p != 0.0f || q != 0.0f; }
        float next (float decay, float slope) noexcept
        {
            const float y = p - q * slope;
            q = decay * (q + p);
            p *= decay;
            if (std::abs (p) < 1.0e-9f && std::abs (q) * slope < 1.0e-9f)     // -180 dBFS: over
                p = q = 0.0f;
            return y;
        }
    };
    RunOut cleanRunL, cleanRunR;                                // at the decimators' input, after a change
    RunOut exitRunL, exitRunR;                                  // at the output, after a passthrough
    float cleanTailDecay = 0.0f, cleanTailSlope = 0.0f;         // oversampled rate
    float exitTailDecay = 0.0f, exitTailSlope = 0.0f;           // base rate
    float lastOsOutL = 0.0f, lastOsOutR = 0.0f;                 // what the decimators were last fed
    float lastOutL = 0.0f, lastOutR = 0.0f;                     // the last sample that went out
    SmoothedValue smSat, smWow, smFlutter, smNoise, smBias;

    bool bypassLowpass = true;

    // --- signal-level envelope detector (shared max(L,R), PRE input gain) ---
    // Peak detector (instant attack, ~30 ms release) at base rate over the RAW (pre-gain)
    // input; feeds the level-keyed HF-restore / LF-cut EQ so mine's FR-vs-level surface
    // tracks the reference. The input gain is folded back in analytically (smInGainDb) rather than
    // scaled onto |x| here, so the anchor holds under gain automation (see cpp detector).
    float m_levelEnv = 0.0f;         // persistent linear peak state (across blocks) — PRE gain
    float m_levelRelCoeff = 0.0f;    // per-sample release decay (set in prepare)

    // Program-band (low-corner) envelope for the Phase C prog-trim pair: a 500 Hz 2-pole LP
    // per channel feeds a peak follower (instant attack, shared 30 ms m_levelRelCoeff release)
    // so a 1 kHz THD tone reads well below the -12 anchor (the LP attenuates 1 kHz ~-12 dB) =>
    // progFactor 0 => byte-identical THD; sustained sub-500 Hz program still engages the trim.
    DBiquad m_progLpL, m_progLpR;    // per-channel 500 Hz 2-pole LP (base rate; on the RAW pre-gain input)
    float m_progEnv = 0.0f;          // persistent linear peak state (across blocks) — PRE gain, program band
    float m_progFactorSm = 0.0f;     // persistent smoothed program-band factor (0..1); shares the level-comp coeffs
    float m_progToneMix = 0.0f;
    double m_programEnergy = 0.0, m_programDifferenceEnergy = 0.0;
    std::array<float, kMaxChannels> m_tonePrevious {};

    // Level-comp factor smoother (block-rate, applied once per block): FAST attack so the
    // tone shifts ON a transient, slower release tracking the 30 ms detector. Prevents a
    // multi-dB shelf-gain step (biquad coeff discontinuity / zipper / click) when the factor
    // jumps on a drum hit. Per-sample coeffs are raised to the block length each block so the
    // effective time constant is block-size-independent.
    float m_levelFactorSm = 0.0f;    // persistent smoothed level-comp factor (0..1)
    float m_levelFactAtkCoeff = 1.0f;// per-sample one-pole attack coeff (~4 ms, set in prepare)
    float m_levelFactRelCoeff = 0.0f;// per-sample one-pole release coeff (~30 ms, set in prepare)
    // Smoothed below-anchor decay factor for the knob-static driveHfComp shelf (crest-sizzle
    // fix). Inits to 1.0 (neutral) so a preset render starting at/above the -12 anchor is
    // byte-identical from the first sample. Shares the level-comp attack/release coeffs (fast
    // attack so the tone brightens ON a transient, slow release tracking the envelope decay).
    float m_driveDecaySm = 1.0f;     // persistent smoothed driveHfComp decay factor (~-0.75..1)

    // --- dirty tracking ---
    float lastHpFreq = -1.0f, lastLpFreq = -1.0f, lastLpQ = -1.0f;
    int   lastFactor = -1;

    // --- scratch (allocated in prepare) ---
    std::vector<float> inGainArr;           // base-rate  [maxBlock]
    std::vector<float> playbackGainArr, biasArr, wowFlutArr, noiseArr, sharedModArr, outGainArr; // OS-rate [maxBlock*4]

    // --- metering ---
    std::atomic<float> vuL{0.0f}, vuR{0.0f};
    std::atomic<float> inVuL{0.0f}, inVuR{0.0f};
    float vuStateL = 0.0f, vuStateR = 0.0f;
    float inVuStateL = 0.0f, inVuStateR = 0.0f;
    float vuBallisticAlpha = 0.0f;   // one-pole integrator coeff for ANSI VU ballistics (~300 ms to 99%)
    // separate INPUT-node diagnostic sample-peak hold (instant attack, 300 ms release)
    std::atomic<float> inPeakL{0.0f}, inPeakR{0.0f};
    float inPeakStateL = 0.0f, inPeakStateR = 0.0f;
    bool inputPeakUsesRawInput = false;  // audio-thread-only metering-node transition state
    std::atomic<float> outPeakL{0.0f}, outPeakR{0.0f};  // final-output sample-peak hold (diagnostic)
    float outPeakStateL = 0.0f, outPeakStateR = 0.0f;
    float peakDecayCoeff = 0.0f;
};

} // namespace duskaudio
