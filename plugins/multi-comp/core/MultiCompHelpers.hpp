// Copyright (C) 2026 Dusk Audio , GNU GPL v3.0 or later (see repository LICENSE).
// Framework-free transcriptions of the JUCE processor's detector helpers.
#pragma once

#include "MultiCompInput.hpp"
#include "MultiCompParams.hpp"
#include "MultiCompOversampler.hpp"
#include "../../shared-daf/dsp/DuskFilters.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <utility>
#include <vector>
#if defined(__aarch64__)
#include <arm_neon.h>
#endif

namespace duskaudio
{

// Both channels of a band share one curve per block. Detector levels and
// envelope histories stay independent.
//
// Above the knee every sample needs a dB conversion each way. They are written
// as separate multiplies and adds with no library call (no fusion; the plugin
// builds with -ffp-contract=off), so the four-lane block form (targets) and
// the one-sample form (target) give the same bits, a block gives the same
// targets wherever the host divides it, and every platform computes the same
// curve. Both are about as close to the exact values as the library's float
// conversions they replace (testMultibandGainConversions).
struct MultibandGainCurve
{
    void set(float thresholdDb, float ratio) noexcept
    {
        threshold = thresholdDb;
        kneeStart = threshold - kneeDb * 0.5f;
        slope = 1.0f - 1.0f / std::max(1.0f, ratio);
        // Keep the dB comparison authoritative around the knee. A 0.01 dB
        // guard is much wider than the round trip through float gain and dB.
        belowKnee = decibelsToGain(kneeStart - 0.01f);
    }

    float target(float magnitude) const noexcept
    {
        const float detector = std::max(magnitude, 1.0e-5f);
        // An unordered detector also keeps the original unity target.
        if (!(detector > belowKnee) || slope == 0.0f)
            return 1.0f;

        const float db = decibels(detector);
        if (db <= kneeStart)
            return 1.0f;

        const float x = db - kneeStart;
        const float reduction = db < threshold + kneeDb * 0.5f
            ? slope * (x * x) / (2.0f * kneeDb)
            : (db - threshold) * slope;
        return gain(reduction);
    }

    // target(|x[i]|) for i < n. Four samples at a time where the target needs
    // the conversions, lane for lane the arithmetic of target().
    void targets(const float* x, float* out, int n) const noexcept
    {
        int i = 0;
#if defined(__aarch64__)
        if (slope != 0.0f)
        {
            const float32x4_t one = vdupq_n_f32(1.0f);
            for (; i + 4 <= n; i += 4)
            {
                const float32x4_t detector = vmaxq_f32(vabsq_f32(vld1q_f32(x + i)), vdupq_n_f32(1.0e-5f));
                const uint32x4_t active = vcgtq_f32(detector, vdupq_n_f32(belowKnee));
                if (vmaxvq_u32(active) == 0)
                {
                    vst1q_f32(out + i, one);
                    continue;
                }
                const float32x4_t db = decibelLanes(detector);
                const uint32x4_t above = vandq_u32(active, vcgtq_f32(db, vdupq_n_f32(kneeStart)));
                const float32x4_t x0 = vsubq_f32(db, vdupq_n_f32(kneeStart));
                const float32x4_t inKnee = vdivq_f32(vmulq_f32(vdupq_n_f32(slope), vmulq_f32(x0, x0)),
                                                     vdupq_n_f32(2.0f * kneeDb));
                const float32x4_t pastKnee = vmulq_f32(vsubq_f32(db, vdupq_n_f32(threshold)), vdupq_n_f32(slope));
                const float32x4_t reduction = vbslq_f32(vcltq_f32(db, vdupq_n_f32(threshold + kneeDb * 0.5f)),
                                                        inKnee, pastKnee);
                vst1q_f32(out + i, vbslq_f32(above, gainLanes(reduction), one));
            }
        }
#endif
        for (; i < n; ++i)
            out[i] = target(std::abs(x[i]));
    }

    // 20 log10(detector) for a positive normal or infinite detector (+inf reads as 2^128).
    static float decibels(float detector) noexcept
    {
        std::uint32_t bits = 0;
        std::memcpy(&bits, &detector, sizeof(bits));
        // detector = 2^e m with m in [sqrt(1/2), sqrt(2)), in unsigned arithmetic.
        const std::int32_t exponent = static_cast<std::int32_t>((bits + kExponentOffset) >> 23) - 127;
        const std::uint32_t mantissaBits = bits - (static_cast<std::uint32_t>(exponent) << 23);
        float m = 0.0f;
        std::memcpy(&m, &mantissaBits, sizeof(m));
        const float s = (m - 1.0f) / (m + 1.0f);
        const float s2 = s * s;
        const float t = s + s;
        const float ln = t + t * (s2 * (kC3 + s2 * (kC5 + s2 * (kC7 + s2 * kC9))));
        const float e = static_cast<float>(exponent);
        return e * kDbPerOctaveHigh + (e * kDbPerOctaveLow + ln * kDbPerNeper);
    }

    // 10^(-reduction / 20) for a finite reduction >= 0 dB, never below 2^-126.
    static float gain(float reductionDb) noexcept
    {
        // y = n + f with n an integer and |f| <= 1/2. From -126 down every
        // target is far below audibility; holding it there keeps 2^n normal.
        const float y = std::max(reductionDb * kNegOctavesPerDb, -126.0f);
        const float n = std::floor(y + 0.5f);
        const float g = (y - n) * kLn2;
        const float p = 1.0f + g * (1.0f + g * (kE2 + g * (kE3 + g * (kE4 + g * (kE5 + g * (kE6 + g * kE7))))));
        const std::uint32_t scaleBits = static_cast<std::uint32_t>(static_cast<std::int32_t>(n) + 127) << 23;
        float scale = 0.0f;
        std::memcpy(&scale, &scaleBits, sizeof(scale));
        return p * scale;
    }

private:
    static constexpr float kneeDb = 6.0f;
    // 20 log10(2) in two parts: the exponent (|e| <= 128) times the 13-bit high part is exact, so the dB value
    // is rounded about once. 20 / ln(10) scales the mantissa's natural logarithm.
    static constexpr float kDbPerOctaveHigh = 6.0205078125f, kDbPerOctaveLow = 9.21007796e-5f;
    static constexpr float kDbPerNeper = 8.68588964f;
    static constexpr float kNegOctavesPerDb = -0.166096404f;  // -log2(10) / 20
    static constexpr float kLn2 = 0.693147181f;
    // The bits of 1 less those of sqrt(1/2). Added to a level's bits, it moves each step of the exponent
    // field down from 2^k to 2^k sqrt(1/2), so the field less 127 is e for m in [sqrt(1/2), sqrt(2)).
    static constexpr std::uint32_t kExponentOffset = 0x3f800000u - 0x3f3504f3u;
    // ln m = 2 atanh(s), s = (m - 1) / (m + 1), |s| <= 0.1716 for m in [sqrt(1/2), sqrt(2)): the series to
    // s^9 leaves 7e-10. 2^f = e^g, g = f ln 2, |g| <= 0.347: the series to g^7 leaves 5e-9 relative.
    static constexpr float kC3 = 1.0f / 3.0f, kC5 = 1.0f / 5.0f, kC7 = 1.0f / 7.0f, kC9 = 1.0f / 9.0f;
    static constexpr float kE2 = 1.0f / 2.0f, kE3 = 1.0f / 6.0f, kE4 = 1.0f / 24.0f, kE5 = 1.0f / 120.0f,
                           kE6 = 1.0f / 720.0f, kE7 = 1.0f / 5040.0f;

#if defined(__aarch64__)
    // decibels() and gain() on four lanes, operation for operation.
    static float32x4_t decibelLanes(float32x4_t x) noexcept
    {
        const uint32x4_t bits = vreinterpretq_u32_f32(x);
        const int32x4_t exponent = vsubq_s32(vreinterpretq_s32_u32(vshrq_n_u32(vaddq_u32(bits, vdupq_n_u32(kExponentOffset)), 23)),
                                             vdupq_n_s32(127));
        const float32x4_t m = vreinterpretq_f32_u32(vsubq_u32(bits, vshlq_n_u32(vreinterpretq_u32_s32(exponent), 23)));
        const float32x4_t one = vdupq_n_f32(1.0f);
        const float32x4_t s = vdivq_f32(vsubq_f32(m, one), vaddq_f32(m, one));
        const float32x4_t s2 = vmulq_f32(s, s);
        const float32x4_t t = vaddq_f32(s, s);
        float32x4_t series = vmulq_f32(s2, vdupq_n_f32(kC9));
        series = vmulq_f32(s2, vaddq_f32(vdupq_n_f32(kC7), series));
        series = vmulq_f32(s2, vaddq_f32(vdupq_n_f32(kC5), series));
        series = vmulq_f32(s2, vaddq_f32(vdupq_n_f32(kC3), series));
        const float32x4_t ln = vaddq_f32(t, vmulq_f32(t, series));
        const float32x4_t e = vcvtq_f32_s32(exponent);
        return vaddq_f32(vmulq_f32(e, vdupq_n_f32(kDbPerOctaveHigh)),
                         vaddq_f32(vmulq_f32(e, vdupq_n_f32(kDbPerOctaveLow)), vmulq_f32(ln, vdupq_n_f32(kDbPerNeper))));
    }

    static float32x4_t gainLanes(float32x4_t reduction) noexcept
    {
        const float32x4_t clamped = vmaxq_f32(vmulq_f32(reduction, vdupq_n_f32(kNegOctavesPerDb)), vdupq_n_f32(-126.0f));
        const float32x4_t n = vrndmq_f32(vaddq_f32(clamped, vdupq_n_f32(0.5f)));
        const float32x4_t g = vmulq_f32(vsubq_f32(clamped, n), vdupq_n_f32(kLn2));
        float32x4_t p = vmulq_f32(g, vdupq_n_f32(kE7));
        p = vmulq_f32(g, vaddq_f32(vdupq_n_f32(kE6), p));
        p = vmulq_f32(g, vaddq_f32(vdupq_n_f32(kE5), p));
        p = vmulq_f32(g, vaddq_f32(vdupq_n_f32(kE4), p));
        p = vmulq_f32(g, vaddq_f32(vdupq_n_f32(kE3), p));
        p = vmulq_f32(g, vaddq_f32(vdupq_n_f32(kE2), p));
        p = vmulq_f32(g, vaddq_f32(vdupq_n_f32(1.0f), p));
        p = vaddq_f32(vdupq_n_f32(1.0f), p);
        const int32x4_t scaleBits = vshlq_n_s32(vaddq_s32(vcvtq_s32_f32(n), vdupq_n_s32(127)), 23);
        return vmulq_f32(p, vreinterpretq_f32_s32(scaleBits));
    }
#endif

    float threshold = 0.0f, kneeStart = 0.0f, slope = 0.0f, belowKnee = 0.0f;
};

// One non-finite input sample latches for good. It lands in the sidechain
// shelf biquads (every mode filters its detector through them), the
// oversampler FIR histories, the multiband crossovers and the mode envelopes,
// and none of those can flush a NaN with more audio: only reset() clears them.
// So the guard has to run before any of that state is touched.
//
// Exponent-field maximum rather than a per-sample std::isfinite: a finite
// float has a biased exponent of at most 0xfe, an infinity or NaN has exactly
// 0xff, so the maximum over the field is 0x7f800000 if and only if at least
// one sample is non-finite. Branch-free, sign- and payload-agnostic, and it
// vectorises to an AND plus an unsigned MAX, where an isfinite loop with an
// early exit does not. Exact, so it never fires on finite input.
inline bool blockIsAllFinite(const float* samples, int numSamples) noexcept
{
    std::uint32_t worstExponent = 0;
    for (int i = 0; i < numSamples; ++i)
    {
        std::uint32_t bits = 0;
        std::memcpy(&bits, samples + i, sizeof(bits));
        worstExponent = std::max(worstExponent, bits & 0x7f800000u);
    }
    return worstExponent != 0x7f800000u;
}

// max(start, |x[i]|) over a block, start not NaN. A NaN sample is passed over:
// std::max(peak, NaN) keeps the peak, and the four-lane form takes maxNum,
// which does the same. The maximum does not depend on the order it is taken
// in, so the four-lane form gives the same value as the plain loop.
inline float blockAbsPeak(const float* x, int n, float start) noexcept
{
    float peak = start;
    int i = 0;
#if defined(__aarch64__)
    if (n >= 4)
    {
        float32x4_t lanes = vdupq_n_f32(start);
        for (; i + 4 <= n; i += 4) lanes = vmaxnmq_f32(lanes, vabsq_f32(vld1q_f32(x + i)));
        peak = vmaxnmvq_f32(lanes);
    }
#endif
    for (; i < n; ++i) peak = std::max(peak, std::abs(x[i]));
    return peak;
}

// Substitute silence for the offending samples only. Everything finite in the
// block is copied through bit-exactly, so a glitch costs one sample, not one
// buffer.
inline void copyWithoutNonFinite(const float* source, float* destination,
                                 int numSamples) noexcept
{
    for (int i = 0; i < numSamples; ++i)
    {
        std::uint32_t bits = 0;
        std::memcpy(&bits, source + i, sizeof(bits));
        destination[i] = (bits & 0x7f800000u) == 0x7f800000u ? 0.0f : source[i];
    }
}

class MultiCompSidechainFilter
{
public:
    void prepare(double rate) noexcept
    {
        sampleRate = rate > 0.0 ? rate : 44100.0;
        currentFrequency = -1.0f;
        setFrequency(80.0f);
        reset();
    }

    void setFrequency(float frequency, float q = 0.707f) noexcept
    {
        const float f = std::clamp(frequency, 20.0f, 500.0f);
        if (std::abs(f - currentFrequency) > 0.1f || q != currentQ)
        {
            currentFrequency = f;
            currentQ = q;
            filter.setHighPass(sampleRate, f, q);
        }
    }

    float process(float input) noexcept
    {
        return filter.process(input);
    }

    void reset() noexcept { filter.reset(); }

private:
    double sampleRate = 44100.0;
    float currentFrequency = -1.0f;
    float currentQ = 0.707f;
    GuardedBiquad filter;
};

// The sidechain EQ's low shelf: the RBJ S = 1 shelf Biquad::shelfSlope1 designs, in double, for a section that runs in
// double (MultiCompDoubleSection here, DoubleBiquad in Bus's own shelf). Its corner sits far below the rate it runs at
// (60 Hz is 4.9e-4 rad at 768 kHz, Bus's mode rate at 192 kHz and 4x), where the plateau is set by differences of
// nearly equal coefficients finer than float holds.
// Designed and run in float, the shelf missed its own response by up to 0.03 dB at 48 kHz, 0.17 dB at 192, 0.77 dB at
// 384 and 8.9 dB at 768; designed in double with the coefficients rounded to float, still 0.56 and 3.98 dB. With double
// coefficients and state it holds within 2e-7 dB at every rate to 768 kHz. The high shelf's corner (2 kHz and up) is
// far enough above that float coefficients cost it under 1e-3 dB there. Normalised by division, so at 0 dB the
// section is the exact identity (b0 = 1, b1 = a1, b2 = a2), as the float design is at the default 100 Hz.
inline BiquadCoeffsDouble sidechainLowShelfCoeffs(double fs, float frequency, float gainDb) noexcept
{
    constexpr double kPi = 3.14159265358979323846;
    const double f = nyquistSafeDesignHzD(fs, static_cast<double>(frequency), kMaxDesignFreqRatio);
    const double A = std::pow(10.0, static_cast<double>(gainDb) / 40.0);
    const double w0 = 2.0 * kPi * f / fs;
    const double cosw = std::cos(w0);
    const double sinw = std::sin(w0);
    const double alpha = 0.5 * sinw * std::sqrt(2.0);   // S = 1
    const double sqA2a = 2.0 * std::sqrt(A) * alpha;
    const double b0 = A * ((A + 1.0) - (A - 1.0) * cosw + sqA2a);
    const double b1 = 2.0 * A * ((A - 1.0) - (A + 1.0) * cosw);
    const double b2 = A * ((A + 1.0) - (A - 1.0) * cosw - sqA2a);
    const double a0 = (A + 1.0) + (A - 1.0) * cosw + sqA2a;
    const double a1 = -2.0 * ((A - 1.0) + (A + 1.0) * cosw);
    const double a2 = (A + 1.0) + (A - 1.0) * cosw - sqA2a;
    return {b0 / a0, b1 / a0, b2 / a0, a1 / a0, a2 / a0};
}

// The sidechain EQ's high shelf, S = 1. Its corner reaches 16 kHz at the host rate, where a bilinear shelf squeezes the
// rise against Nyquist (3.6 dB off the analogue shelf at 20 kHz at a 44.1 kHz rate): matched to the analogue magnitude
// instead. At 0 dB the shelf is flat.
inline BiquadCoeffs sidechainHighShelfCoeffs(double fs, float frequency, float gainDb) noexcept
{
    return gainDb != 0.0f ? Biquad::matchedShelf(fs, frequency, gainDb, std::sqrt(0.5), true)
                          : Biquad::shelfSlope1(fs, frequency, gainDb, true);
}

// The sidechain EQ's low shelf section: TDF-II in double, DoubleBiquad's arithmetic, with the state exposed so the
// stereo block path (MultiCompSidechainEQ::processPair) can run the left and right sections in one register's lanes.
class MultiCompDoubleSection
{
public:
    void setCoeffs(const BiquadCoeffsDouble& k) noexcept { c = k; }
    const BiquadCoeffsDouble& coeffs() const noexcept { return c; }
    void reset() noexcept { z1 = z2 = 0.0; }
    std::pair<double, double> state() const noexcept { return {z1, z2}; }
    void setState(double s1, double s2) noexcept { z1 = s1; z2 = s2; }

    float process(float x) noexcept
    {
        const double y = c.b0 * x + z1;
        z1 = c.b1 * x - c.a1 * y + z2;
        z2 = c.b2 * x - c.a2 * y;
        return static_cast<float>(y);
    }

private:
    BiquadCoeffsDouble c;
    double z1 = 0.0, z2 = 0.0;
};

// JUCE multicomp.cpp:575-690. Two RBJ shelves in TDF-II, after the sidechain
// high-pass and before stereo linking; the low one in double (sidechainLowShelfCoeffs).
class MultiCompSidechainEQ
{
public:
    void prepare(double rate) noexcept
    {
        sampleRate = rate > 0.0 ? rate : 44100.0;
        lowFrequency = -1.0f; highFrequency = -1.0f;
        setLowShelf(100.0f, 0.0f);
        setHighShelf(8000.0f, 0.0f);
        reset();
    }
    void setLowShelf(float frequency, float gain) noexcept
    {
        const float f = std::clamp(frequency, 60.0f, 500.0f);
        const float g = std::clamp(gain, -12.0f, 12.0f);
        if (std::abs(f - lowFrequency) > 0.001f || std::abs(g - lowGain) > 0.001f)
        {
            lowFrequency = f; lowGain = g;
            low.setCoeffs(sidechainLowShelfCoeffs(sampleRate, f, g));
        }
    }
    void setHighShelf(float frequency, float gain) noexcept
    {
        const float f = std::clamp(frequency, 2000.0f, 16000.0f);
        const float g = std::clamp(gain, -12.0f, 12.0f);
        if (std::abs(f - highFrequency) > 0.001f || std::abs(g - highGain) > 0.001f)
        {
            highFrequency = f; highGain = g;
            high.setCoeffs(sidechainHighShelfCoeffs(sampleRate, f, g));
        }
    }
    float process(float input) noexcept { return high.process(low.process(input)); }
    void reset() noexcept { low.reset(); high.reset(); }

    // At 0 dB the float high shelf can round a0 * (1 / a0) one ulp
    // below unity. A flat key skips that response; otherwise only an exact
    // identity is skipped. Neither may discard a tail from a previous boost
    // or cut.
    bool canBypass(bool allowFlatKey) const noexcept
    {
        const auto atRest = [](const auto& section) noexcept {
            const auto& c = section.coeffs();
            const auto state = section.state();
            return c.b0 == 1 && c.b1 == c.a1 && c.b2 == c.a2 && state.first == 0 && state.second == 0;
        };
        if (allowFlatKey && lowGain == 0.0f && highGain == 0.0f)
        {
            const auto lo = low.state();
            const auto hi = high.state();
            return lo.first == 0 && lo.second == 0 && hi.first == 0 && hi.second == 0;
        }
        return atRest(low) && atRest(high);
    }

    // process() on a left and a right EQ over a block, in place: each lane runs process()'s arithmetic, the low
    // shelf's in double (MultiCompDoubleSection::process) and the high shelf's in float (Biquad::process).
    static void processPair(MultiCompSidechainEQ& left, MultiCompSidechainEQ& right,
                            float* x0, float* x1, int n, bool allowFlatKey = false) noexcept
    {
        if (left.canBypass(allowFlatKey) && right.canBypass(allowFlatKey)) return;
#if defined(__aarch64__)
        struct LowLanes { float64x2_t b0, b1, b2, a1, a2, z1, z2; };
        const auto& kl = left.low.coeffs();
        const auto& kr = right.low.coeffs();
        const auto ls = left.low.state();
        const auto rs = right.low.state();
        LowLanes lo{{kl.b0, kr.b0}, {kl.b1, kr.b1}, {kl.b2, kr.b2}, {kl.a1, kr.a1}, {kl.a2, kr.a2},
                    {ls.first, rs.first}, {ls.second, rs.second}};
        const auto stepLow = [](LowLanes& f, float64x2_t x) noexcept {
            const float64x2_t y = vaddq_f64(vmulq_f64(f.b0, x), f.z1);
            f.z1 = vaddq_f64(vsubq_f64(vmulq_f64(f.b1, x), vmulq_f64(f.a1, y)), f.z2);
            f.z2 = vsubq_f64(vmulq_f64(f.b2, x), vmulq_f64(f.a2, y));
            return y;
        };
        struct Lanes { float32x2_t b0, b1, b2, a1, a2, z1, z2; };
        const auto load = [](const Biquad& l, const Biquad& r) noexcept {
            const auto& cl = l.coeffs();
            const auto& cr = r.coeffs();
            const auto sl = l.state();
            const auto sr = r.state();
            return Lanes{{cl.b0, cr.b0}, {cl.b1, cr.b1}, {cl.b2, cr.b2}, {cl.a1, cr.a1}, {cl.a2, cr.a2},
                         {sl.first, sr.first}, {sl.second, sr.second}};
        };
        Lanes hi = load(left.high, right.high);
        const auto step = [](Lanes& f, float32x2_t x) noexcept {
            const float32x2_t y = vadd_f32(vmul_f32(f.b0, x), f.z1);
            f.z1 = vadd_f32(vsub_f32(vmul_f32(f.b1, x), vmul_f32(f.a1, y)), f.z2);
            f.z2 = vsub_f32(vmul_f32(f.b2, x), vmul_f32(f.a2, y));
            return y;
        };
        for (int i = 0; i < n; ++i)
        {
            const float32x2_t low = vcvt_f32_f64(stepLow(lo, vcvt_f64_f32(float32x2_t{x0[i], x1[i]})));
            const float32x2_t y = step(hi, low);
            x0[i] = vget_lane_f32(y, 0);
            x1[i] = vget_lane_f32(y, 1);
        }
        left.low.setState(vgetq_lane_f64(lo.z1, 0), vgetq_lane_f64(lo.z2, 0));
        right.low.setState(vgetq_lane_f64(lo.z1, 1), vgetq_lane_f64(lo.z2, 1));
        left.high.setState(vget_lane_f32(hi.z1, 0), vget_lane_f32(hi.z2, 0));
        right.high.setState(vget_lane_f32(hi.z1, 1), vget_lane_f32(hi.z2, 1));
#else
        for (int i = 0; i < n; ++i)
        {
            x0[i] = left.process(x0[i]);
            x1[i] = right.process(x1[i]);
        }
#endif
    }

private:
    double sampleRate = 44100.0;
    float lowFrequency = 100.0f, lowGain = 0.0f, highFrequency = 8000.0f, highGain = 0.0f;
    MultiCompDoubleSection low;
    Biquad high;
};

// FET BLACK's TRANSIENT: what the reduction (dB) is divided by, at least 1, while a hit stands out over what came before
// it (a fast envelope over a slow one).
class MultiCompTransientShaper
{
public:
    void prepare(double rate) noexcept
    {
        setRate(rate);
        reset();
    }

    void setRate(double rate) noexcept
    {
        const float sampleRate = static_cast<float>(rate > 0.0 ? rate : 44100.0);
        const auto coefficient = [sampleRate](float seconds) noexcept { return std::exp(-1.0f / (seconds * sampleRate)); };
        fastAttack = coefficient(0.0005f);
        fastRelease = coefficient(0.020f);
        slowAttack = coefficient(0.010f);
        slowRelease = coefficient(0.100f);
        divisorRelease = coefficient(0.030f);
        fadeSamples = std::max(1, static_cast<int>(0.050f * sampleRate));
    }

    // The divisor with TRANSIENT at `amount` (0 to 100). It ripples with the cycle of a low tone, so it is for a
    // reduction that has the gain cell's timing still ahead of it.
    float process(float input, int channel, float amount) noexcept
    {
        auto& state = channels[static_cast<size_t>(channel & 1)];
        const float absolute = std::abs(input);
        state.fast = absolute > state.fast ? fastAttack * state.fast + (1.0f - fastAttack) * absolute
                                            : fastRelease * state.fast + (1.0f - fastRelease) * absolute;
        state.slow = absolute > state.slow ? slowAttack * state.slow + (1.0f - slowAttack) * absolute
                                           : slowRelease * state.slow + (1.0f - slowRelease) * absolute;
        float share = std::clamp(amount / 100.0f, 0.0f, 1.0f);
        if (state.warmUp > 0)
        {
            --state.warmUp;
            share *= std::max(0.0f, 1.0f - static_cast<float>(state.warmUp) / static_cast<float>(fadeSamples));
        }
        const float ratio = state.slow > 0.0001f ? state.fast / state.slow : 1.0f;
        return ratio > 1.0f ? 1.0f + std::min((ratio - 1.0f) * 2.0f, 2.0f) * share : 1.0f;
    }

    // The same for a reduction that goes straight onto the audio: up in 0.5 ms and down over 30 ms, which holds it over
    // the cycle of a low note without holding it over the body of a hit. A 50 Hz tone at -12 dBFS and TRANSIENT 100 has
    // 1.8 % distortion (0.9 % at 0); with the ripple left in, 11.6 %.
    float processSmoothed(float input, int channel, float amount) noexcept
    {
        const float target = process(input, channel, amount);
        float& divisor = channels[static_cast<size_t>(channel & 1)].divisor;
        divisor = target + (divisor - target) * (target > divisor ? fastAttack : divisorRelease);
        return divisor;
    }

    void reset() noexcept { for (auto& state : channels) state = Channel{}; }

    // Instead of process() while TRANSIENT is at 0, and where the mode is entered. Envelopes that start from rest in the
    // middle of the signal read it as a hit: from here they follow it for 50 ms before they act, then fade in over 50.
    void idle() noexcept
    {
        for (auto& state : channels)
        {
            state = Channel{};
            state.warmUp = 2 * fadeSamples;
        }
    }

private:
    struct Channel { float fast = 0.0f, slow = 0.0f, divisor = 1.0f; int warmUp = 0; };
    std::array<Channel, 2> channels{};
    float fastAttack = 0.0f, fastRelease = 0.0f, slowAttack = 0.0f, slowRelease = 0.0f, divisorRelease = 0.0f;
    int fadeSamples = 1;
};

class MultiCompTruePeakDetector
{
public:
    static constexpr int TAPS_PER_PHASE = 12;
    void prepare() noexcept { for (auto& c : channels) c = Channel{}; initialize(); }
    // The channels' histories and peaks to rest, the coefficients kept (realtime-safe).
    void reset() noexcept { for (auto& c : channels) c = Channel{}; }
    enum class Quality { Standard4x, High8x };
    void setQuality(Quality quality) noexcept { oversamplingFactor = quality == Quality::High8x ? 8 : 4; }
    float processSample(float sample, int channel) noexcept
    {
        if (channel < 0 || channel >= 2) return std::abs(sample);
        auto& state = channels[static_cast<size_t>(channel)];
        state.history[state.index] = sample;
        state.index = (state.index + 1) & 15;
        float peak = std::abs(sample);
        const int phases = oversamplingFactor == 4 ? 4 : 8;
        for (int phase = 1; phase < phases; ++phase)
        {
            const auto& coeff = phases == 4 ? coefficients4[static_cast<size_t>(phase)] : coefficients8[static_cast<size_t>(phase)];
            float value = 0.0f;
            for (int i = 0; i < TAPS_PER_PHASE; ++i)
                value += state.history[static_cast<size_t>((state.index - TAPS_PER_PHASE + i + 16) & 15)] * coeff[static_cast<size_t>(i)];
            peak = std::max(peak, std::abs(value));
        }
        state.peak = peak;
        return peak;
    }
    float getTruePeak(int channel) const noexcept { return channel >= 0 && channel < 2 ? channels[static_cast<size_t>(channel)].peak : 0.0f; }
    int getLatency() const noexcept { return TAPS_PER_PHASE / 2; }

private:
    struct Channel { std::array<float, 16> history{}; float peak = 0.0f; int index = 0; };
    std::array<Channel, 2> channels{};
    int oversamplingFactor = 4;
    std::array<std::array<float, TAPS_PER_PHASE>, 4> coefficients4{};
    std::array<std::array<float, TAPS_PER_PHASE>, 8> coefficients8{};
    // Each phase is a 12-tap Kaiser-windowed sinc (beta 6) that reads phase / phases of a sample after tap 5, scaled to
    // unity gain at DC: with any other gain a steady level would read as another one.
    static double bessel0(double x) noexcept
    {
        double sum = 1.0, term = 1.0;
        for (int k = 1; k < 32; ++k)
        {
            term *= (x * 0.5 / k) * (x * 0.5 / k);
            sum += term;
        }
        return sum;
    }
    template <size_t phases>
    static std::array<std::array<float, TAPS_PER_PHASE>, phases> interpolator() noexcept
    {
        constexpr double pi = 3.14159265358979323846, beta = 6.0, half = TAPS_PER_PHASE * 0.5;
        std::array<std::array<float, TAPS_PER_PHASE>, phases> table{};
        for (size_t phase = 0; phase < phases; ++phase)
        {
            std::array<double, TAPS_PER_PHASE> taps{};
            double sum = 0.0;
            for (size_t i = 0; i < taps.size(); ++i)
            {
                const double t = static_cast<double>(i) - (half - 1.0)
                    - static_cast<double>(phase) / static_cast<double>(phases);
                const double window = bessel0(beta * std::sqrt(std::max(0.0, 1.0 - (t / half) * (t / half)))) / bessel0(beta);
                taps[i] = (std::abs(t) < 1.0e-12 ? 1.0 : std::sin(pi * t) / (pi * t)) * window;
                sum += taps[i];
            }
            for (size_t i = 0; i < taps.size(); ++i) table[phase][i] = static_cast<float>(taps[i] / sum);
        }
        return table;
    }
    void initialize() noexcept
    {
        static const auto four = interpolator<4>();   // built once, by the first prepare()
        static const auto eight = interpolator<8>();
        coefficients4 = four;
        coefficients8 = eight;
    }
};

inline float interpolateOversampledSidechain(float current, float next,
                                              int phase, int factor) noexcept
{
    if (factor <= 1) return current;
    const float position = static_cast<float>(std::clamp(phase, 0, factor - 1) + 1)
                         / static_cast<float>(factor);
    return current + (next - current) * position;
}

// Ring-buffer index arithmetic without a per-sample integer division. Both
// take an index in [0, size) and an offset in [0, size), as every delay line
// here does, and return exactly what `(index + size) % size` and
// `(index + 1) % size` returned.
inline int wrapRingIndex(int index, int size) noexcept { return index < 0 ? index + size : index; }
inline int advanceRingIndex(int index, int size) noexcept { return index + 1 == size ? 0 : index + 1; }

// A lookahead (ms) in whole host samples. The latency the host is told rounds it here (MultiCompDSP::lookaheadSamples),
// and so does every delay that applies it: the host-rate delay lines, and Digital's mode-rate one, which delays by this
// many host samples times its oversampling factor. Rounded at the mode rate instead, Digital's delay missed the report
// by up to half a host sample at 2x and 4x.
inline int lookaheadHostSamples(float milliseconds, double hostRate) noexcept
{
    return static_cast<int>(std::round(milliseconds * 0.001f * static_cast<float>(hostRate)));
}

// Small, non-overlapping transfers dominate the shortest host blocks.
// Copy complete groups of four without a library call. The last group
// can overlap a previous write, but always reads from the same source.
inline void copyHistory(const float* in, int n, float* out) noexcept
{
    if (n <= 0) return;
    if (n < 4 || n > 32)
    {
        std::memcpy(out, in, static_cast<size_t>(n) * sizeof(float));
        return;
    }
    for (int k = 0; k < n - 4; k += 4)
        std::memcpy(out + k, in + k, 4 * sizeof(float));
    std::memcpy(out + n - 4, in + n - 4, 4 * sizeof(float));
}

// A ring-buffer delay line over a block, exactly as the per-sample loop
//   line[write] = input[i]; output[i] = line[(write - delay) mod size]; advance write
// leaves it: the first `delay` outputs come from the ring, the rest are the
// block's own input `delay` samples back, and the block is written into the
// ring afterwards. 0 <= delay < size; `output` may be null (history only) and
// must not alias `input`.
inline void delayLineBlock(float* line, int size, int& write, int delay,
                           const float* input, float* output, int n) noexcept
{
    if (n <= 0) return;
    if (output != nullptr)
    {
        const int fromRing = std::min(delay, n);
        if (fromRing > 0)
        {
            const int read = wrapRingIndex(write - delay, size);
            const int first = std::min(fromRing, size - read);
            copyHistory(line + read, first, output);
            if (first < fromRing)
                copyHistory(line, fromRing - first, output + first);
        }
        if (n > fromRing)
            copyHistory(input, n - fromRing, output + fromRing);
    }
    // Only the last ringful survives. Split each copy at most once at the wrap.
    const int skip = std::max(0, n - size);
    const int position = skip ? (write + skip) % size : write;
    const int count = n - skip;
    const int first = std::min(count, size - position);
    copyHistory(input + skip, first, line + position);
    if (count > first)
        copyHistory(input + skip + first, count - first, line);
    write = first == size - position ? count - first : position + first;
}

class MultiCompAntiAliasing
{
public:
    void prepare(int maxBlock) noexcept
    {
        blockScratch.assign(static_cast<size_t>(MultiCompOversamplerWide::blockScratch(std::max(1, maxBlock))), 0.0f);
        decimated.assign(static_cast<size_t>(std::max(1, maxBlock)), 0.0f);
        MultiCompOversamplerWide maxOversampler;
        maxOversampler.setFactor(4);
        maxLatency = static_cast<int>(std::lround(maxOversampler.latency()));
        compensation.assign(static_cast<size_t>(std::max(1, maxLatency + 1)), 0.0f);
        writePosition = 0;
        setFactor(factor);
    }
    void setFactor(int factorValue, int inputDelay = 0) noexcept
    {
        // With the Opto input FIR at 88.2/96 kHz, the 47-tap stage covers
        // the remaining passband and matches the detector's interpolation.
        // Park the idle stage at 1x so it restarts without stale audio.
        const bool classic = inputDelay > 0 && factorValue == 2;
        if (classic != useClassic) reset();
        useClassic = classic;
        factor = factorValue;
        oversamplingOff = factorValue <= 1;
        use4x = factorValue >= 4;
        oversampler.setFactor(oversamplingOff || useClassic ? 1 : (use4x ? 4 : 2));
        classicStage.setFactor(useClassic ? 2 : 1);
        // The streaming decimators emit their odd polyphase sample, making the
        // rendered delays 62.5 (2x) and 65.75 (4x) with the 127-tap wide stage
        // (22.5 / 25.75 with the classic 47-tap set). Exact phase-rate padding
        // brings both paths to the helper's integer 67-sample contract.
        const int requiredPhaseDelay = oversamplingOff ? 0 : (use4x ? 5 : 1);
        if (requiredPhaseDelay != phaseDelaySamples)
        {
            phaseDelaySamples = requiredPhaseDelay;
            phaseDelay.fill(0.0f);
            phaseWritePosition = 0;
        }
        const float stageDelay = useClassic ? classicStage.latency() : oversampler.latency();
        compensationDelay = std::clamp(maxLatency - inputDelay - static_cast<int>(std::lround(stageDelay)), 0, maxLatency);
    }
    void reset() noexcept
    {
        oversampler.reset();
        classicStage.reset();
        std::fill(compensation.begin(), compensation.end(), 0.0f);
        phaseDelay.fill(0.0f);
        writePosition = 0;
        phaseWritePosition = 0;
    }
    template <class Fn> float process(float input, Fn&& fn) noexcept
    {
        if (phaseDelaySamples <= 0)
        {
            const float wet = oversampler.processSample(input, static_cast<Fn&&>(fn));
            return compensateBaseRate(wet);
        }
        const auto delayedPhase = [this, &fn](float sample) noexcept {
            const float processed = fn(sample);
            const float delayed = phaseDelay[static_cast<size_t>(phaseWritePosition)];
            phaseDelay[static_cast<size_t>(phaseWritePosition)] = processed;
            phaseWritePosition = advanceRingIndex(phaseWritePosition, phaseDelaySamples);
            return delayed;
        };
        return compensateBaseRate(useClassic ? classicStage.processSample(input, delayedPhase)
                                             : oversampler.processSample(input, delayedPhase));
    }
    template <class Fn> float processSample(float input, Fn&& fn) noexcept { return process(input, static_cast<Fn&&>(fn)); }
    // process() over a block, for a phase function that does not feed back
    // into this oversampler: every sample up, fn(sample index, phase, value)
    // on every phase, every sample down. Each filter sees the same values in
    // the same order as per-sample process(). `phases` holds 4 * n floats.
    template <class Fn> void processBlock(const float* input, float* output, int n,
                                          float* phases, Fn&& fn) noexcept
    {
        const int phaseCount = getFactor();
        upsampleBlock(input, n, phases);
        for (int i = 0; i < n; ++i)
            for (int phase = 0; phase < phaseCount; ++phase)
                phases[i * phaseCount + phase] = fn(i, phase, phases[i * phaseCount + phase]);
        downsampleBlock(phases, n, output);
    }
    // upsampleSample() / downsampleSample() for n samples; phases interleaved,
    // getFactor() per sample. downsampleBlock() consumes `phases`.
    void upsampleBlock(const float* input, int n, float* phases) noexcept
    {
        if (useClassic) classicStage.upsampleBlock(input, n, phases, blockScratch.data());
        else oversampler.upsampleBlock(input, n, phases, blockScratch.data());
    }
    void downsampleBlock(float* phases, int n, float* output) noexcept
    {
        // The delay spans only the block prefix. Keep the tail in chronological
        // order so a following sample call can read it from position zero.
        const int count = n * getFactor();
        const int delay = phaseDelaySamples;
        if (delay > 0 && count >= delay)
        {
            const auto previous = phaseDelay;
            std::copy_n(phases + count - delay, delay, phaseDelay.data());
            std::memmove(phases + delay, phases, static_cast<size_t>(count - delay) * sizeof(float));
            for (int k = 0; k < delay; ++k)
            {
                phases[k] = previous[static_cast<size_t>(phaseWritePosition)];
                phaseWritePosition = advanceRingIndex(phaseWritePosition, delay);
            }
            phaseWritePosition = 0;
        }
        else if (delay > 0)
        {
            for (int k = 0; k < count; ++k)
            {
                std::swap(phases[k], phaseDelay[static_cast<size_t>(phaseWritePosition)]);
                phaseWritePosition = advanceRingIndex(phaseWritePosition, delay);
            }
        }
        // compensateBaseRate() for every sample: delayLineBlock() is the same ring a block at a time. At 1x the
        // phases are the host-rate samples already.
        if (getFactor() == 1)
        {
            compensateBaseRateBlock(phases, output, n);
            return;
        }
        if (useClassic) classicStage.downsampleBlock(phases, n, decimated.data(), blockScratch.data());
        else oversampler.downsampleBlock(phases, n, decimated.data(), blockScratch.data());
        compensateBaseRateBlock(decimated.data(), output, n);
    }
    int getFactor() const noexcept { return useClassic ? 2 : oversampler.getFactor(); }
    void upsampleSample(float input, float* phases) noexcept
    {
        if (useClassic) classicStage.upsampleSample(input, phases);
        else oversampler.upsampleSample(input, phases);
    }
    float downsampleSample(float* phases) noexcept
    {
        const int phaseCount = getFactor();
        if (phaseDelaySamples > 0)
            for (int phase = 0; phase < phaseCount; ++phase)
            {
                const float delayed = phaseDelay[static_cast<size_t>(phaseWritePosition)];
                phaseDelay[static_cast<size_t>(phaseWritePosition)] = phases[phase];
                phaseWritePosition = advanceRingIndex(phaseWritePosition, phaseDelaySamples);
                phases[phase] = delayed;
            }
        return compensateBaseRate(useClassic ? classicStage.downsampleSample(phases) : oversampler.downsampleSample(phases));
    }
    float latency() const noexcept { return static_cast<float>(maxLatency); }
    bool isOversamplingOff() const noexcept { return oversamplingOff; }
    // The native-calibrated host-rate controls (the OPTO detector feeds, the
    // vintage FET link control) were measured against the classic 47-tap audio
    // FIR, whose upsampling lead is 11.5 host samples at 2x and 13.25 at 4x.
    // The wide 127-tap stage adds (127 - 47) / 4 = 20 host samples at either
    // factor. MultiCompDSP delays those controls' host samples by this amount
    // whenever oversampling is on, so their detector-to-audio timing is exactly
    // the calibrated one and the wide stage is a linear-path change for them.
    static constexpr int kHostSidechainAlignmentSamples
        = (hbtaps::StageAwide::L - hbtaps::StageA::L) / 4;
    static_assert(kHostSidechainAlignmentSamples * 4
                      == hbtaps::StageAwide::L - hbtaps::StageA::L,
                  "wide and classic stage lengths must differ by a multiple of four");
    int hostSidechainAlignmentSamples() const noexcept
    {
        return oversamplingOff || useClassic ? 0 : kHostSidechainAlignmentSamples;
    }
private:
    float compensateBaseRate(float wet) noexcept
    {
        if (compensation.empty() || maxLatency <= 0) return wet;
        const int size = static_cast<int>(compensation.size());
        compensation[static_cast<size_t>(writePosition)] = wet;
        const float result = compensation[static_cast<size_t>(wrapRingIndex(writePosition - compensationDelay, size))];
        writePosition = advanceRingIndex(writePosition, size);
        return compensationDelay > 0 ? result : wet;
    }
    // compensateBaseRate() for n samples; `output` must not alias `wet`.
    void compensateBaseRateBlock(const float* wet, float* output, int n) noexcept
    {
        if (compensation.empty() || maxLatency <= 0)
        {
            std::memcpy(output, wet, static_cast<size_t>(n) * sizeof(float));
            return;
        }
        delayLineBlock(compensation.data(), static_cast<int>(compensation.size()), writePosition,
                       compensationDelay, wet, output, n);
    }
    MultiCompOversampler classicStage;
    bool useClassic = false;
    MultiCompOversamplerWide oversampler;   // 127-tap stage A: flat to 20 kHz at 44.1 kHz
    bool oversamplingOff = false, use4x = false;
    std::vector<float> compensation;
    int maxLatency = 0, writePosition = 0, factor = 2;
    int compensationDelay = 0;   // maxLatency minus the current factor's FIR latency (setFactor)
    std::vector<float> blockScratch;   // processBlock()
    std::vector<float> decimated;      // downsampleBlock(): the host-rate samples before compensateBaseRateBlock()
    std::array<float, 5> phaseDelay{};
    int phaseDelaySamples = 1, phaseWritePosition = 0;
};

// An upsample-only detector feed whose phases only some modes read (the BUS
// sidechain, the OPTO detector feeds). While no one reads it, idle() records
// the host sample instead of filtering it; the next upsampleSample() or factor
// change first replays the record, so the filter history, and every phase it
// hands out afterwards, is byte-identical to one that ran throughout.
//
// The record holds the last kRecord inputs filtered at a factor of 2 or 4 (at
// factor 1 the upsampler keeps no history). A longer idle spell replays only
// those: the halfband FIRs read at most 63 host samples back (the 127-tap
// stage), and at 4x the inner stage only reaches the last few outer outputs,
// so the replay rewrites every tap a later output reads. A stage that a factor
// does not step (both at 1x, the 4x inner stage at 2x) restarts from rest when
// the factor next steps it (PolyphaseOversampler::setFactor), as it does in an
// upsampler that runs throughout.
template <class Upsampler>
class LazyUpsampler
{
public:
    void prepare(int maxBlock) noexcept { upsampler.prepare(maxBlock); clearRecord(); }
    void reset() noexcept { upsampler.reset(); clearRecord(); }
    void setFactor(int factor) noexcept
    {
        if (normalised(factor) == upsampler.getFactor()) return;
        catchUp();
        upsampler.setFactor(factor);
    }
    void upsampleSample(float input, float* phases) noexcept
    {
        catchUp();
        upsampler.upsampleSample(input, phases);
    }
    // upsampleSample() for n samples (MultiCompOversampler only); room for
    // `maxBlock` samples is reserved by reserveBlock().
    void reserveBlock(int maxBlock) { blockScratch.assign(static_cast<size_t>(Upsampler::blockScratch(std::max(1, maxBlock))), 0.0f); }
    void upsampleBlock(const float* input, int n, float* phases) noexcept
    {
        catchUp();
        upsampler.upsampleBlock(input, n, phases, blockScratch.data());
    }
    // upsampleSample() for n samples through an upsampler that keeps its own
    // block scratch (MultiCompAntiAliasing).
    void upsampleOwnBlock(const float* input, int n, float* phases) noexcept
    {
        catchUp();
        upsampler.upsampleBlock(input, n, phases);
    }
    void idle(float input) noexcept
    {
        if (upsampler.getFactor() == 1) return;
        record[static_cast<size_t>(recordWrite)] = input;
        recordWrite = (recordWrite + 1) & kRecordMask;
        if (recorded < kRecord) ++recorded;
    }
    // idle() for each of n samples.
    void idleBlock(const float* input, int n) noexcept
    {
        if (upsampler.getFactor() == 1 || n <= 0) return;
        delayLineBlock(record.data(), kRecord, recordWrite, 0, input, nullptr, n);
        recorded = std::min(recorded + n, kRecord);
    }

private:
    static constexpr int kRecord = 128;
    static constexpr int kRecordMask = kRecord - 1;
    static int normalised(int factor) noexcept { return factor == 4 ? 4 : factor == 2 ? 2 : 1; }
    void clearRecord() noexcept { recorded = 0; }
    void catchUp() noexcept
    {
        if (recorded == 0) return;
        float phases[4];
        for (int k = recorded; k > 0; --k)
            upsampler.upsampleSample(record[static_cast<size_t>((recordWrite - k) & kRecordMask)], phases);
        clearRecord();
    }

    Upsampler upsampler;
    std::vector<float> blockScratch;   // upsampleBlock()
    std::array<float, kRecord> record{};
    int recordWrite = 0, recorded = 0;
};

class MultiCompLookupTables
{
public:
    static constexpr int kAllButtonsSize = 512;
    void prepare() noexcept
    {
        constexpr float points[][2] = {{0.0f,0.0f},{1.0f,0.9f},{2.0f,1.9f},{4.0f,3.85f},{6.0f,5.8f},
                                       {8.0f,7.8f},{10.0f,9.8f},{15.0f,14.8f},{20.0f,19.7f},{30.0f,29.5f}};
        for (int i = 0; i < kAllButtonsSize; ++i)
        {
            const float over = 30.0f * static_cast<float>(i) / static_cast<float>(kAllButtonsSize - 1);
            modern[static_cast<size_t>(i)] = over < 1.0f ? over * (0.7f + over * 0.28f) : 0.98f + (over - 1.0f) * 0.99f;
            modern[static_cast<size_t>(i)] = std::min(modern[static_cast<size_t>(i)], 30.0f);
            float measuredReduction = 0.0f;
            for (int p = 0; p < 9; ++p)
                if (over >= points[p][0] && over <= points[p + 1][0])
                {
                    const float t = (over - points[p][0]) / (points[p + 1][0] - points[p][0]);
                    measuredReduction = points[p][1] + t * (points[p + 1][1] - points[p][1]);
                    break;
                }
            measured[static_cast<size_t>(i)] = over > 30.0f ? 29.5f : measuredReduction;
        }
    }

    float getAllButtonsReduction(float overThresholdDb, bool measuredCurve) const noexcept
    {
        // std::clamp passes NaN through; this form sends it to 0 dB and is
        // identical to the clamp for every other value.
        const float over = overThresholdDb >= 0.0f ? std::min(overThresholdDb, 30.0f) : 0.0f;
        const float index = over * static_cast<float>(kAllButtonsSize - 1) / 30.0f;
        const int i0 = static_cast<int>(index), i1 = std::min(i0 + 1, kAllButtonsSize - 1);
        const float fraction = index - static_cast<float>(i0);
        const auto& curve = measuredCurve ? measured : modern;
        return curve[static_cast<size_t>(i0)] + fraction * (curve[static_cast<size_t>(i1)] - curve[static_cast<size_t>(i0)]);
    }

private:
    std::array<float, kAllButtonsSize> modern{}, measured{};
};

inline float applyCoreDistortion(float input, DistortionType type, float amount) noexcept
{
    if (type == DistortionType::Off || amount <= 0.0f) return input;
    float wet = input;
    if (type == DistortionType::Soft) wet = std::tanh(input * (1.0f + amount));
    else if (type == DistortionType::Hard)
    {
        float threshold = std::min(0.7f / (0.5f + amount * 0.5f), 0.95f);
        const float negThreshold = threshold * 0.9f;
        // The knee tops out at full scale and holds from there: past it, diff / (1 + n * n) falls again.
        if (wet > threshold) { const float diff = std::min(wet, 1.0f) - threshold, n = diff / (1.0f - threshold); wet = threshold + diff / (1.0f + n * n); }
        else if (wet < -negThreshold) { const float diff = std::min(std::abs(wet), 1.0f) - negThreshold, n = diff / (1.0f - negThreshold); wet = -negThreshold - diff / (1.0f + n * n); }
    }
    else if (type == DistortionType::Clip)
    {
        const float limit = 1.0f / (0.5f + amount * 0.5f);
        wet = std::clamp(input, -limit, limit);
    }
    return wet;
}

} // namespace duskaudio
