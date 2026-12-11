// Copyright (C) 2026 Dusk Audio — GNU GPL v3.0 or later (see repository LICENSE).
//
// HalfbandFIR::outAfterStuffedZeroExact() must return the bits out() returns on the
// zero-stuffed phase, and the two oversamplers that use it, LocalAAStage and
// OversamplerT, must match copies that run the full FIR on every phase. "The bits" is
// the point: a result that is -0 in one and +0 in the other compares equal as a float
// and is still a difference, because a nonlinearity behind the stage may read the sign.
//
// The case that separates the exact shortcut from a plain `0.5f * centre + 0.0f` is a
// negative centre sample whose half underflows to zero, which needs flush-to-zero for
// a normal float, so each of those bit checks runs with and without it.
//
// Two more checks, run once: LocalAAStage keeps its own interpolation image out of the
// nonlinearity (checkImageRejection), and each round trip's delay against latency()
// (checkLatency): with whole-sample reads exactly the whole number reported, with late
// reads and in LocalAAStage the fixed amount under it that their comments give.
#include "DuskDenormals.hpp"
#include "DuskOversampler.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <random>
#include <vector>

namespace
{
int failures = 0;

uint32_t bitsOf (float v) noexcept
{
    uint32_t b;
    std::memcpy (&b, &v, sizeof b);
    return b;
}

float fromBits (uint32_t b) noexcept
{
    float v;
    std::memcpy (&v, &b, sizeof v);
    return v;
}

// Same bits, or both NaN: which NaN an operation returns is the platform's choice.
bool same (float a, float b) noexcept
{
    return (std::isnan (a) && std::isnan (b)) || bitsOf (a) == bitsOf (b);
}

std::vector<float> hostileValues()
{
    const float mn = std::numeric_limits<float>::min();          // smallest normal
    const float dn = std::numeric_limits<float>::denorm_min();
    std::vector<float> v = {
        0.0f, -0.0f, dn, -dn, 3.0f * dn, -3.0f * dn, mn, -mn, 1.5f * mn, -1.5f * mn,
        1.999f * mn, -1.999f * mn, 2.0f * mn, -2.0f * mn, 1e-30f, -1e-30f, 1e-5f, -1e-5f,
        0.25f, -0.25f, 1.0f, -1.0f, 4.0f, -4.0f, 1e12f, -1e12f,
        std::numeric_limits<float>::max(), -std::numeric_limits<float>::max(),
        std::numeric_limits<float>::infinity(), -std::numeric_limits<float>::infinity(),
        std::numeric_limits<float>::quiet_NaN(),
    };
    std::mt19937 rng (20261119u);
    for (int i = 0; i < 200000; ++i)
        v.push_back (fromBits (static_cast<uint32_t> (rng())));               // any bit pattern
    for (int i = 0; i < 200000; ++i)                                           // tiny, either sign
        v.push_back (fromBits ((static_cast<uint32_t> (rng()) & 0x81ffffffu)));
    return v;
}

// One real sample then one stuffed zero, as every zero-stuffing upsampler pushes them.
template <int L, int NSide>
void checkRing (const float* taps, const std::vector<float>& values, const char* name)
{
    duskaudio::HalfbandFIR<L, NSide> fir;
    long bad = 0;
    for (const float v : values)
    {
        fir.push (v);
        fir.push (0.0f);
        const float full = fir.out (taps);
        const float fast = fir.outAfterStuffedZeroExact();
        if (! same (full, fast) && bad++ < 4)
            std::printf ("FAIL %s: sample %08x  out() %08x  shortcut %08x\n", name,
                         static_cast<unsigned> (bitsOf (v)), static_cast<unsigned> (bitsOf (full)),
                         static_cast<unsigned> (bitsOf (fast)));
    }
    if (bad != 0)
    {
        ++failures;
        std::printf ("FAIL %s: %ld of %zu zero-stuffed outputs differ from out()\n", name, bad, values.size());
    }
}

// LocalAAStage without the shortcut: the full FIR on every phase.
class FullFirStage
{
public:
    template <class Fn>
    float process (float x, Fn&& f) noexcept
    {
        upA.push (x);       const float a0 = 2.0f * upA.out (Outer::taps);
        upA.push (0.0f);    const float a1 = 2.0f * upA.out (Outer::taps);
        downA.push (inner (a0, f));
        downA.push (inner (a1, f));
        return downA.out (Outer::taps);
    }

private:
    template <class Fn>
    float inner (float s, Fn&& f) noexcept
    {
        upB.push (s);       const float b0 = 2.0f * upB.out (duskaudio::hbtaps::kB);
        upB.push (0.0f);    const float b1 = 2.0f * upB.out (duskaudio::hbtaps::kB);
        downB.push (f (b0));
        downB.push (f (b1));
        return downB.out (duskaudio::hbtaps::kB);
    }
    using Outer = duskaudio::hbtaps::StageAdeep;
    duskaudio::HalfbandFIR<Outer::L, Outer::NSide> upA;
    duskaudio::HalfbandFIR<Outer::L, Outer::NSide> downA;
    duskaudio::HalfbandFIR<15, 4>  upB, downB;
};

// The functor reads the sign of its input, zero included, so a -0 that should have
// been +0 anywhere inside the stage reaches the output as a full-size step.
void checkStage (const char* name)
{
    const auto signReader = [] (float v) noexcept { return std::copysign (0.25f, v) + v; };
    duskaudio::LocalAAStage stage;
    FullFirStage reference;
    std::mt19937 rng (7u);
    std::uniform_real_distribution<float> uni (-1.0f, 1.0f);
    long bad = 0;
    const long n = 400000;
    for (long i = 0; i < n; ++i)
    {
        // Bursts that decay through the underflow range into silence, again and again.
        const long phase = i % 4000;
        const float env = phase < 400 ? 1.0f : std::pow (0.97f, static_cast<float> (phase - 400));
        const float x = phase > 3600 ? 0.0f : env * uni (rng);
        const float got = stage.process (x, signReader);
        const float want = reference.process (x, signReader);
        if (! same (got, want) && bad++ < 4)
            std::printf ("FAIL %s: sample %ld  full FIR %08x  LocalAAStage %08x\n", name, i,
                         static_cast<unsigned> (bitsOf (want)), static_cast<unsigned> (bitsOf (got)));
    }
    if (bad != 0)
    {
        ++failures;
        std::printf ("FAIL %s: %ld of %ld outputs differ from the full-FIR stage\n", name, bad, n);
    }
}

// OversamplerT with the full FIR on every phase, both entry points, its decimators read
// as OversamplerT reads them but written out here rather than through decimatePair().
// Whole-sample reads: between the two samples of a pair at 2x and for the inner stage at
// 4x, after both for the outer stage at 4x. Late reads: after both, everywhere.
// Only its base<->2x stage can show the -0 / +0 case: the 2x<->4x stage's centre is always
// an output of the first stage, which is 2.0f times a float, so its half cannot underflow
// to zero. The 4x runs below therefore fail through the first stage or not at all.
template <class StageA, bool kLate>
class FullFirOversampler
{
public:
    void setFactor (int f) noexcept { factor = f; }

    template <class Fn>
    float processSample (float x, Fn&& f) noexcept
    {
        if (factor == 2)
            return process2x (x, f, ! kLate);
        return process2x (x, [this, &f] (float s) noexcept { return process4xInner (s, f); }, false);
    }

    void upsampleSample (float x, float* phases) noexcept
    {
        upA.push (x);       const float a0 = 2.0f * upA.out (StageA::taps);
        upA.push (0.0f);    const float a1 = 2.0f * upA.out (StageA::taps);
        if (factor == 2) { phases[0] = a0; phases[1] = a1; return; }
        upB.push (a0);      phases[0] = 2.0f * upB.out (duskaudio::hbtaps::kB);
        upB.push (0.0f);    phases[1] = 2.0f * upB.out (duskaudio::hbtaps::kB);
        upB.push (a1);      phases[2] = 2.0f * upB.out (duskaudio::hbtaps::kB);
        upB.push (0.0f);    phases[3] = 2.0f * upB.out (duskaudio::hbtaps::kB);
    }

private:
    template <class Fn>
    float process2x (float x, Fn&& f, bool readEarly) noexcept
    {
        upA.push (x);       const float a0 = 2.0f * upA.out (StageA::taps);
        upA.push (0.0f);    const float a1 = 2.0f * upA.out (StageA::taps);
        const float y0 = f (a0);
        const float y1 = f (a1);
        downA.push (y0);
        if (readEarly)
        {
            const float y = downA.out (StageA::taps);
            downA.push (y1);
            return y;
        }
        downA.push (y1);
        return downA.out (StageA::taps);
    }

    template <class Fn>
    float process4xInner (float s, Fn&& f) noexcept
    {
        upB.push (s);       const float b0 = 2.0f * upB.out (duskaudio::hbtaps::kB);
        upB.push (0.0f);    const float b1 = 2.0f * upB.out (duskaudio::hbtaps::kB);
        const float y0 = f (b0);
        const float y1 = f (b1);
        downB.push (y0);
        if (kLate)
        {
            downB.push (y1);
            return downB.out (duskaudio::hbtaps::kB);
        }
        const float y = downB.out (duskaudio::hbtaps::kB);
        downB.push (y1);
        return y;
    }

    int factor = 2;
    duskaudio::HalfbandFIR<StageA::L, StageA::NSide> upA, downA;
    duskaudio::HalfbandFIR<15, 4> upB, downB;
};

// Bursts that decay through the underflow range into silence, again and again.
float decayingBurst (long i, std::mt19937& rng, std::uniform_real_distribution<float>& uni)
{
    const long phase = i % 4000;
    const float env = phase < 400 ? 1.0f : std::pow (0.97f, static_cast<float> (phase - 400));
    return phase > 3600 ? 0.0f : env * uni (rng);
}

template <class StageA, duskaudio::DecimatorReads kReads>
void checkOversampler (int factor, const char* name)
{
    const auto signReader = [] (float v) noexcept { return std::copysign (0.25f, v) + v; };
    constexpr bool kLate = kReads == duskaudio::DecimatorReads::Late;
    duskaudio::OversamplerT<StageA, kReads> os, split;
    FullFirOversampler<StageA, kLate> reference, splitReference;
    os.setFactor (factor); split.setFactor (factor);
    reference.setFactor (factor); splitReference.setFactor (factor);
    std::mt19937 rng (11u);
    std::uniform_real_distribution<float> uni (-1.0f, 1.0f);
    long bad = 0, badPhases = 0, badSplit = 0;
    const long n = 200000;
    for (long i = 0; i < n; ++i)
    {
        const float x = decayingBurst (i, rng, uni);
        const float got = os.processSample (x, signReader);
        const float want = reference.processSample (x, signReader);
        if (! same (got, want) && bad++ < 4)
            std::printf ("FAIL %s: sample %ld  full FIR %08x  OversamplerT %08x\n", name, i,
                         static_cast<unsigned> (bitsOf (want)), static_cast<unsigned> (bitsOf (got)));
        // The split entry point: the upsampled phases themselves, before any functor, and
        // then, with the functor run on each phase, the same output as processSample().
        float p[4] = {}, q[4] = {};
        split.upsampleSample (x, p);
        splitReference.upsampleSample (x, q);
        for (int k = 0; k < factor; ++k)
        {
            if (! same (p[k], q[k]))
                ++badPhases;
            p[k] = signReader (p[k]);
        }
        const float splitOut = split.downsampleSample (p);
        if (! same (splitOut, got) && badSplit++ < 4)
            std::printf ("FAIL %s: sample %ld  processSample %08x  split %08x\n", name, i,
                         static_cast<unsigned> (bitsOf (got)), static_cast<unsigned> (bitsOf (splitOut)));
    }
    if (bad != 0 || badPhases != 0 || badSplit != 0)
    {
        ++failures;
        std::printf ("FAIL %s: %ld of %ld outputs and %ld upsampled phases differ from the full-FIR oversampler,"
                     " %ld split outputs from processSample()\n", name, bad, n, badPhases, badSplit);
    }
}

void runOversamplers (const char* mode)
{
    using duskaudio::DecimatorReads;
    char name[96];
    for (const int factor : { 2, 4 })
    {
        std::snprintf (name, sizeof name, "Oversampler %dx, %s", factor, mode);
        checkOversampler<duskaudio::hbtaps::StageA, DecimatorReads::WholeSample> (factor, name);
        std::snprintf (name, sizeof name, "OversamplerWide %dx, %s", factor, mode);
        checkOversampler<duskaudio::hbtaps::StageAwide, DecimatorReads::WholeSample> (factor, name);
        std::snprintf (name, sizeof name, "Oversampler, late reads, %dx, %s", factor, mode);
        checkOversampler<duskaudio::hbtaps::StageA, DecimatorReads::Late> (factor, name);
    }
}

// What the deep outer interpolator is for: a 19 kHz tone at a 96 kHz surrounding rate has
// its interpolation image at 77 kHz, and a saturating functor mixes the two into
// 77 - 4*19 = 1 kHz. With the ordinary 47-tap set that product sits near -88 dB re the
// tone, with the deep set near -148 dB. A bound of -120 dB separates them.
void checkImageRejection()
{
    const double rate = 96000.0, twoPi = 6.283185307179586;
    duskaudio::LocalAAStage stage;
    const auto saturate = [] (float v) noexcept { return std::tanh (2.0f * v); };
    const long warm = 4096, n = 96000;                 // one second: 1 kHz and 19 kHz are whole bins
    double re1 = 0.0, im1 = 0.0, re19 = 0.0, im19 = 0.0;
    for (long i = 0; i < warm + n; ++i)
    {
        const float y = stage.process (static_cast<float> (std::sin (twoPi * 19000.0 * static_cast<double> (i) / rate)), saturate);
        if (i < warm) continue;
        const double t = static_cast<double> (i - warm) / rate;
        const double w = 0.5 - 0.5 * std::cos (twoPi * static_cast<double> (i - warm) / static_cast<double> (n));
        re1  += w * y * std::cos (twoPi * 1000.0 * t);   im1  += w * y * std::sin (twoPi * 1000.0 * t);
        re19 += w * y * std::cos (twoPi * 19000.0 * t);  im19 += w * y * std::sin (twoPi * 19000.0 * t);
    }
    const double productDb = 10.0 * std::log10 ((re1 * re1 + im1 * im1) / (re19 * re19 + im19 * im19) + 1e-300);
    std::printf ("LocalAAStage image product (19 kHz at 96 kHz through tanh): %.1f dB re the tone\n", productDb);
    if (! (productDb < -120.0))
    {
        ++failures;
        std::printf ("FAIL image rejection: the 1 kHz product is %.1f dB re the tone, expected below -120 dB\n", productDb);
    }
}

// A round trip through an identity functor. `reported` is what latency() must return,
// the number the plugins report to their hosts, so a change of tap set or of reads that
// moves it has to be made here on purpose too. `delay` is where the round trip must
// centre: its DC group delay, the centroid of its impulse response (sum of n*h[n] over
// sum of h[n]). With whole-sample reads the two are one number and the response is
// symmetric about that sample and ends twice as far out, so the delay is the same at
// every frequency and a host that compensates latency() lines the output up with a dry
// copy exactly. Late reads and LocalAAStage centre between samples, under the figure
// they report.
template <class Process>
void checkRoundTrip (const char* name, double latency, double reported, double delay, Process&& process)
{
    std::vector<double> h (1024);
    double sum = 0.0, moment = 0.0, peak = 0.0;
    for (std::size_t i = 0; i < h.size(); ++i)
    {
        h[i] = process (i == 0 ? 1.0f : 0.0f);
        sum += h[i];
        moment += h[i] * static_cast<double> (i);
        peak = std::max (peak, std::abs (h[i]));
    }
    const double centroid = moment / sum;
    const bool whole = delay == std::floor (delay);
    double asymmetry = 0.0;
    if (whole)
    {
        const auto centre = static_cast<std::size_t> (delay);
        for (std::size_t k = 1; k <= centre; ++k)
            asymmetry = std::max (asymmetry, std::abs (h[centre + k] - h[centre - k]));
        for (std::size_t i = 2 * centre + 1; i < h.size(); ++i)
            asymmetry = std::max (asymmetry, std::abs (h[i]));
    }
    std::printf ("%s round trip: latency() %.2f, centroid %.6f samples, asymmetry %.1e of the peak\n", name, latency,
                 centroid, asymmetry / peak);
    // Written so that a NaN fails.
    if (! (latency == reported && std::abs (centroid - delay) <= 1.0e-4 && asymmetry <= 1.0e-6 * peak))
    {
        ++failures;
        std::printf ("FAIL latency: %s reports %.2f (pinned %.2f); its impulse response centres on %.6f (pinned"
                     " %.2f) with an asymmetry of %.1e of its peak\n", name, latency, reported, centroid, delay,
                     asymmetry / peak);
    }
}

template <class StageA, duskaudio::DecimatorReads kReads>
void checkOversamplerRoundTrip (const char* type, int factor, double reported, double delay)
{
    const auto identity = [] (float v) noexcept { return v; };
    char name[96];
    duskaudio::OversamplerT<StageA, kReads> os;
    os.setFactor (factor);
    std::snprintf (name, sizeof name, "%s %dx", type, factor);
    checkRoundTrip (name, os.latency(), reported, delay, [&] (float x) { return os.processSample (x, identity); });

    duskaudio::OversamplerT<StageA, kReads> split;
    split.setFactor (factor);
    std::snprintf (name, sizeof name, "%s %dx split", type, factor);
    checkRoundTrip (name, split.latency(), reported, delay, [&] (float x) {
        float phases[4] = {};
        split.upsampleSample (x, phases);
        return split.downsampleSample (phases);
    });
}

void checkLatency()
{
    using duskaudio::DecimatorReads;
    using duskaudio::hbtaps::StageA;
    using duskaudio::hbtaps::StageAwide;
    // latency() counts each halfband by its centre tap; the stage's real delay is 0.75
    // samples lower (see the comment on LocalAAStage::latency()).
    duskaudio::LocalAAStage stage;
    checkRoundTrip ("LocalAAStage", duskaudio::LocalAAStage::latency(), 38.5, 37.75,
                    [&] (float x) { return stage.process (x, [] (float v) noexcept { return v; }); });
    checkOversamplerRoundTrip<StageA, DecimatorReads::WholeSample> ("Oversampler", 2, 23.0, 23.0);
    checkOversamplerRoundTrip<StageA, DecimatorReads::WholeSample> ("Oversampler", 4, 26.0, 26.0);
    checkOversamplerRoundTrip<StageAwide, DecimatorReads::WholeSample> ("OversamplerWide", 2, 63.0, 63.0);
    checkOversamplerRoundTrip<StageAwide, DecimatorReads::WholeSample> ("OversamplerWide", 4, 66.0, 66.0);
    checkOversamplerRoundTrip<StageA, DecimatorReads::Late> ("Oversampler, late reads,", 2, 23.0, 22.5);
    checkOversamplerRoundTrip<StageA, DecimatorReads::Late> ("Oversampler, late reads,", 4, 26.5, 25.75);
}

void runAll (const char* mode)
{
    const std::vector<float> values = hostileValues();
    char name[96];
    std::snprintf (name, sizeof name, "47-tap ring, %s", mode);
    checkRing<47, 12> (duskaudio::hbtaps::kA, values, name);
    std::snprintf (name, sizeof name, "15-tap ring, %s", mode);
    checkRing<15, 4> (duskaudio::hbtaps::kB, values, name);
    std::snprintf (name, sizeof name, "71-tap ring, %s", mode);
    checkRing<71, 18> (duskaudio::hbtaps::kAdeep, values, name);
    std::snprintf (name, sizeof name, "127-tap ring, %s", mode);
    checkRing<127, 32> (duskaudio::hbtaps::kAwide, values, name);
    std::snprintf (name, sizeof name, "LocalAAStage, %s", mode);
    checkStage (name);
}
} // namespace

int main()
{
    checkImageRejection();
    checkLatency();
    runAll ("denormals kept");
    runOversamplers ("denormals kept");
    {
        const duskaudio::ScopedFlushDenormals flush;
        runAll ("flush-to-zero");
        runOversamplers ("flush-to-zero");
    }
    if (failures == 0)
        std::printf ("DuskOversamplerTest: all checks passed\n");
    return failures == 0 ? 0 : 1;
}
