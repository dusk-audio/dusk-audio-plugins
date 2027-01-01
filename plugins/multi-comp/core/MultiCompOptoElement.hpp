// Copyright (C) 2026 Dusk Audio, GNU GPL v3.0 or later (see repository LICENSE).
// OPTO's input element: what the reference takes off the audio ahead of the gain once it reduces, the source of the
// second harmonic of 2.5-5 % on a settled 1 kHz sine at Compress, Peak Reduction 1.
//
// Measured: a hard kink at -26.1 dBFS peak whatever the knob, mode or frequency, positive side only, its second
// harmonic falling 1.00 dB per dB of reduction at PR .4 / .5, 0.96-0.98 at .65 / .8 and 0.82-0.90 at PR 1. The form
// that gives that bend with nothing added is a divider: of what is over the kink the element takes z / (1 + z),
// z = Z(PR) times the gain (a conduction path through a resistance set by the knob onto a node whose impedance follows
// the cell's transmission). It is memoryless. Beside it a lit cell bends evenly (bend()).
//
// Its odd part is a loss of level that the cell's own gain does not carry and the reduction meter reads (share()).
// Z(PR) was solved per knob position so that the second harmonic of a settled 1 kHz sine at -14 dBFS rms equals the
// reference's; one table serves both modes. Linear in dB between the positions, the first slope continued below .2;
// the knob does nothing more above .95. The strength rises more steeply past .635: interpolating directly from .60
// to .65 overstates H2 and H4 across input levels by up to 2.3 dB.
#pragma once
#include "MultiCompHelpers.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>

#if defined(_MSC_VER) && !defined(__clang__)
#define OPTO_FORCE_INLINE __forceinline
#elif defined(__GNUC__) || defined(__clang__)
#define OPTO_FORCE_INLINE [[gnu::always_inline]]
#else
#define OPTO_FORCE_INLINE
#endif

namespace duskaudio
{
inline constexpr std::array<float, 16> kOptoElementPr{{
    0.2f, 0.3f, 0.4f, 0.5f, 0.6f, 0.635f, 0.65f, 0.7f, 0.75f, 0.8f, 0.85f, 0.9f, 0.925f, 0.95f, 0.975f, 1.0f}};
inline constexpr std::array<float, kOptoElementPr.size()> kOptoElementStrengthDb{{
    -49.881f, -42.566f, -37.236f, -33.501f, -30.758f, -29.200f, -25.857f, -17.582f,
    -12.550f, -7.787f, -3.072f, 3.425f, 7.920f, 14.136f, 14.175f, 14.175f}};

inline float optoElementStrength(float prNormalised) noexcept
{
    const auto& pr = kOptoElementPr;
    const auto& db = kOptoElementStrengthDb;
    size_t k = 1;
    while (k + 1 < pr.size() && prNormalised > pr[k]) ++k;
    const float slope = (db[k] - db[k - 1]) / (pr[k] - pr[k - 1]);
    return decibelsToGain(db[k - 1] + (std::min(prNormalised, pr.back()) - pr[k - 1]) * slope);
}

class OptoInputElement
{
public:
    static constexpr int kChannels = 2;
    static constexpr double kThreshold = static_cast<double>(0.0503f);

    // Z at a position of the knob, 0 to 100. The side chain's own path through the element uses it as well.
    static float strengthAt(float peakReduction) noexcept
    {
        const double pr = std::clamp(static_cast<double>(peakReduction) * 0.01, 0.0, 1.0);
        return pr <= kInertPr ? 0.0f : kScale * optoElementStrength(static_cast<float>(pr));
    }
    // How far a lit cell bends at a position of the knob: it fades out from Peak Reduction 60 to 80, where the settled
    // reduction leaves it below the gain ripple's own harmonics.
    static double bendDepthAt(float peakReduction) noexcept
    {
        const double pr = std::clamp(static_cast<double>(peakReduction) * 0.01, 0.0, 1.0);
        return pr <= kInertPr ? 0.0 : kBendDepth * std::clamp((0.80 - pr) * 5.0, 0.0, 1.0);
    }
    // What the bend takes off `input`: b y^2 of it, y the sample behind the gain, at most 1 / kBendFold either way. Its
    // strength b depends on the cell's gain alone, and is below 0 in a cell that has only just begun to conduct. The side
    // chain reads the cell's output, so it loses this as well.
    OPTO_FORCE_INLINE static double bend(double depth, double input, float gain) noexcept
    {
        if (depth == 0.0) return 0.0;
        const double g = gain, dim = 1.0 - g, y = input * g;
        if (dim < kDim.back().dim)
        {
            if (dim <= kDim.front().dim) return 0.0;
            const double b = depth * barelyLit(dim) * y * y;
            return input * b / (1.0 + kBendFold * std::abs(b));
        }
        const double b = depth * g * (1.0 - kBendTaper * g) * (1.0 - (1.0 + kBendDark) * g) * y * y;
        const double left = (g + kBendKnee) * (1.0 - (1.0 + kBendDark - kBendLight) * g);
        return input * b / (left + kBendFold * b);
    }
    void setRate(double sr) noexcept { meterStep = 1.0 - std::exp(-(1.0 / sr) / 0.05); }
    void reset() noexcept { channels = {}; }

    // What the mode takes off this sample of the cell's input ahead of `gain`. The kink is averaged over the straight
    // line from the last sample to this one (first-order antiderivative anti-aliasing: a hard kink evaluated point by
    // point folds its harmonics back into the band), which reads it half a sample late.
    OPTO_FORCE_INLINE float term(int ch, float input, float gain, float peakReduction) noexcept
    {
        if (peakReduction != cachedPr) turn(peakReduction);
        auto& c = channels[static_cast<size_t>(ch)];
        const double x = input, last = c.last;
        c.last = x;
        float taken = static_cast<float>(bend(depth, x, gain));
        if (std::max(x, last) > kThreshold)
        {
            const double over = std::max(x - kThreshold, 0.0), overLast = std::max(last - kThreshold, 0.0);
            const double line = x - last;
            const double kink = std::abs(line) > 1.0e-6 ? (over * over - overLast * overLast) / line
                : 2.0 * std::max(0.5 * (x + last) - kThreshold, 0.0);
            const float z = strength * gain;
            taken = static_cast<float>(0.5 * kink) * z / (1.0f + z) + taken;
        }
        c.taken += meterStep * (x * static_cast<double>(taken) - c.taken);
        c.power += meterStep * (x * x - c.power);
        if (c.power < 1.0e-30) c.taken = c.power = 0.0;   // no denormal tail
        return taken;
    }

    // The share of the input's own component the element leaves: 1 - <sample x term> / <sample x sample>, both running
    // means over about 50 ms; for a sine, its loss at the fundamental. The display reads this value, and
    // the wait for an entered mode's gain reduction (MultiCompDSP::advanceSwitchSettle).
    float share(int ch) const noexcept
    {
        const auto& c = channels[static_cast<size_t>(ch)];
        return c.power > 1.0e-18 ? static_cast<float>(1.0 - std::clamp(c.taken / c.power, 0.0, 1.0)) : 1.0f;
    }

private:
    void turn(float peakReduction) noexcept
    {
        cachedPr = peakReduction;
        strength = strengthAt(peakReduction);
        depth = bendDepthAt(peakReduction);
    }

    static constexpr double kInertPr = static_cast<double>(0.1f);
    static constexpr float kScale = 0.896706104f;
    static constexpr double kBendDepth = 0.54975, kBendKnee = 0.52441, kBendTaper = 0.34303, kBendLight = 0.00704,
        kBendDark = 0.00492, kBendFold = 1.59454;

    // A cell that has only begun to conduct: no bend up to .043 dB of reduction, then slightly less than none (at full
    // scale the signal stands still while the gain falls), then straight lines up to where the law above takes over.
    struct Dim { double dim, strength; };
    static constexpr std::array<Dim, 5> kDim{{
        {0.004926, 0}, {0.008232, -0.00600273}, {0.010978, 0.16462}, {0.011662, 0.179172}, {0.013320, 0.237273}}};
    static double barelyLit(double dim) noexcept
    {
        size_t k = 1;
        while (dim > kDim[k].dim) ++k;
        const Dim &from = kDim[k - 1], &to = kDim[k];
        return from.strength + (dim - from.dim) / (to.dim - from.dim) * (to.strength - from.strength);
    }

    struct Channel { double last = 0.0, taken = 0.0, power = 0.0; };
    std::array<Channel, kChannels> channels{};
    double meterStep = 0.0, depth = 0.0;
    float cachedPr = -1.0f, strength = 0.0f;
};
} // namespace duskaudio
