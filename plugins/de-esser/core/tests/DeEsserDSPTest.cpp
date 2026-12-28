// Copyright (C) 2026 Dusk Audio - GNU GPL v3.0 or later (see repository LICENSE).
//
// DeEsserDSPTest - behaviour of the framework-free de-esser engine: what passes,
// what is cut and by how much, the detector's conditions, listen, bypass,
// latency, channel linking, robustness, and that the output depends on the
// settings alone, not on how they were reached.

#include "DeEsserDSP.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <vector>

using duskaudio::DeEsserDSP;
namespace de = duskaudio::deesser;

namespace
{
int failures = 0;

void check(bool ok, const char* what)
{
    if (!ok)
    {
        ++failures;
        std::printf("FAIL: %s\n", what);
    }
}

void checkNear(double got, double want, double tol, const char* what)
{
    const bool ok = std::fabs(got - want) <= tol;
    if (!ok)
    {
        ++failures;
        std::printf("FAIL: %s (got %.4f, want %.4f +- %.4f)\n", what, got, want, tol);
    }
}

constexpr double kPi = 3.14159265358979323846;

struct Settings
{
    float threshold = de::kThresholdDefaultDb;
    float essDepth = de::kEssDepthDefaultDb;
    float essFreq = de::kEssFreqDefaultHz;
    bool  hiOn = true;
    float hiDepth = de::kHiDepthDefaultDb;
    float hiFreq = de::kHiFreqDefaultHz;
    float attack = de::kAttackDefaultMs;
    bool  listenEss = false, listenHi = false, bypass = false;
};

void apply(DeEsserDSP& dsp, const Settings& s)
{
    dsp.setThresholdDb(s.threshold);
    dsp.setEssDepthDb(s.essDepth);
    dsp.setEssFreqHz(s.essFreq);
    dsp.setHiEnabled(s.hiOn);
    dsp.setHiDepthDb(s.hiDepth);
    dsp.setHiFreqHz(s.hiFreq);
    dsp.setAttackMs(s.attack);
    dsp.setListenEss(s.listenEss);
    dsp.setListenHi(s.listenHi);
    dsp.setBypass(s.bypass);
}

std::vector<float> tone(double fs, double hz, double dbfs, int n, double phase = 0.0)
{
    std::vector<float> x((size_t)n);
    const double a = std::pow(10.0, dbfs / 20.0);
    for (int i = 0; i < n; ++i)
        x[(size_t)i] = (float)(a * std::sin(2.0 * kPi * hz * i / fs + phase));
    return x;
}

void add(std::vector<float>& x, const std::vector<float>& y)
{
    for (size_t i = 0; i < x.size(); ++i) x[i] += y[i];
}

// Deterministic white noise, uniform within +-(peak dBFS).
std::vector<float> noise(double peakDbfs, int n, uint32_t seed = 1u)
{
    std::vector<float> x((size_t)n);
    const float a = (float)std::pow(10.0, peakDbfs / 20.0);
    for (float& v : x)
    {
        seed = seed * 1664525u + 1013904223u;
        v = a * ((float)(seed >> 8) / 8388608.0f - 1.0f);
    }
    return x;
}

// Every setting away from its default, for the history tests.
Settings moved()
{
    Settings s;
    s.threshold = -45.0f;
    s.essDepth = 6.0f;
    s.essFreq = 5300.0f;
    s.hiOn = false;
    s.hiDepth = 9.0f;
    s.hiFreq = 11000.0f;
    s.attack = 20.0f;
    return s;
}

bool sameBits(const std::vector<float>& a, const std::vector<float>& b)
{
    return a.size() == b.size() && std::memcmp(a.data(), b.data(), a.size() * sizeof(float)) == 0;
}

// Runs a stereo pair through a freshly prepared engine in blocks of `block`.
void run(DeEsserDSP& dsp, const std::vector<float>& inL, const std::vector<float>& inR,
         std::vector<float>& outL, std::vector<float>& outR, int block = 256)
{
    const int n = (int)inL.size();
    outL.assign((size_t)n, 0.0f);
    outR.assign((size_t)n, 0.0f);
    for (int pos = 0; pos < n; pos += block)
    {
        const int len = std::min(block, n - pos);
        const float* in[2] = { inL.data() + pos, inR.data() + pos };
        float* out[2] = { outL.data() + pos, outR.data() + pos };
        dsp.processBlock(in, out, 2, len);
    }
}

double rmsDb(const std::vector<float>& x, int from, int to)
{
    double acc = 0.0;
    for (int i = from; i < to; ++i) acc += (double)x[(size_t)i] * x[(size_t)i];
    return 10.0 * std::log10(std::max(acc / std::max(1, to - from), 1.0e-30));
}

// Steady-state gain of a tone through the engine, in dB, measured over the last
// half of a 1.5 s run so the detector and the filters have settled.
double toneGainDb(const Settings& s, double fs, double hz, double dbfs,
                  const std::vector<float>* extraL = nullptr)
{
    DeEsserDSP dsp;
    apply(dsp, s);
    dsp.prepare(fs);
    const int n = (int)(1.5 * fs);
    std::vector<float> in = tone(fs, hz, dbfs, n);
    std::vector<float> mixed = in;
    if (extraL != nullptr) add(mixed, *extraL);
    std::vector<float> outL, outR;
    run(dsp, mixed, mixed, outL, outR);
    (void)outR;
    const int from = n / 2;
    if (extraL != nullptr)
    {
        // Isolate the tone with a single-bin DFT over whole cycles.
        const int len = n - from;
        double re = 0.0, im = 0.0, reIn = 0.0, imIn = 0.0;
        for (int i = from; i < n; ++i)
        {
            const double w = 2.0 * kPi * hz * i / fs;
            re += outL[(size_t)i] * std::cos(w); im += outL[(size_t)i] * std::sin(w);
            reIn += in[(size_t)i] * std::cos(w); imIn += in[(size_t)i] * std::sin(w);
        }
        (void)len;
        return 10.0 * std::log10((re * re + im * im) / std::max(reIn * reIn + imIn * imIn, 1.0e-30));
    }
    return rmsDb(outL, from, n) - rmsDb(in, from, n);
}

double designResponseDb(const Settings& s, double fs, double hz, double gate)
{
    de::MainPathSettings m;
    m.essFreqHz = s.essFreq;
    m.hiFreqHz = s.hiFreq;
    m.essDepthDb = s.essDepth;
    m.hiCutDb = s.hiOn ? s.hiDepth : 0.0f;
    const double rate = fs * DeEsserDSP::processingFactorFor(fs);
    duskaudio::BiquadCoeffsDouble c[de::kMainSections];
    DeEsserDSP::designMainPath(m, rate, c);
    return DeEsserDSP::mainPathResponseDb(c, rate, hz, gate);
}

//--- tests ------------------------------------------------------------------------

void testSilence()
{
    DeEsserDSP dsp;
    dsp.prepare(48000.0);
    std::vector<float> z(48000, 0.0f), outL, outR;
    run(dsp, z, z, outL, outR);
    bool allZero = true;
    for (float v : outL) allZero = allZero && v == 0.0f;
    check(allZero, "silence in gives silence out");
    check(dsp.gateAmount() == 0.0f, "silence never opens the gate");
}

void testLowTonePasses()
{
    const Settings s;
    for (double fs : { 44100.0, 48000.0, 96000.0 })
        checkNear(toneGainDb(s, fs, 500.0, -12.0), 0.0, 0.02, "a 500 Hz tone passes untouched");
}

void testSibilantCut()
{
    const Settings s;
    for (double fs : { 44100.0, 48000.0, 96000.0 })
    {
        const double want = designResponseDb(s, fs, 6000.0, 1.0);
        checkNear(want, -10.0, 0.05, "the full cut at 6 kHz is ESS DEPTH");
        checkNear(toneGainDb(s, fs, 6000.0, -12.0), want, 0.1, "a loud 6 kHz tone is cut by ESS DEPTH");
    }
    Settings deep;
    deep.essDepth = 6.0f;
    checkNear(toneGainDb(deep, 48000.0, 6000.0, -12.0), -6.0, 0.1, "ESS DEPTH 6 cuts 6 dB");
}

void testThreshold()
{
    const Settings s;   // threshold -30 dBFS
    checkNear(toneGainDb(s, 48000.0, 6000.0, -45.0), 0.0, 0.02, "a tone below THRESHOLD is not cut");
    Settings low;
    low.threshold = -50.0f;
    checkNear(toneGainDb(low, 48000.0, 6000.0, -45.0), -10.0, 0.1, "lowering THRESHOLD catches it");
}

void testBodyMasks()
{
    // A body band louder than the sibilance band keeps the gate shut.
    const Settings s;
    const std::vector<float> body = tone(48000.0, 300.0, -3.0, (int)(1.5 * 48000.0), 0.3);
    checkNear(toneGainDb(s, 48000.0, 6000.0, -12.0, &body), 0.0, 0.05,
              "sibilance under a louder body band is left alone");

    // At any pitch: the body level must hold from one cycle to the next, or the
    // gate opens between them.
    for (double fs : { 44100.0, 48000.0, 96000.0 })
        for (double pitch : { 60.0, 80.0, 100.0, 150.0, 250.0 })
        {
            const std::vector<float> low = tone(fs, pitch, -6.0, (int)(1.5 * fs), 0.3);
            char what[128];
            std::snprintf(what, sizeof(what), "%.0f Hz: sibilance 6 dB under a %.0f Hz body is left alone", fs, pitch);
            checkNear(toneGainDb(s, fs, 6000.0, -12.0, &low), 0.0, 0.05, what);
        }
}

// The other side of that: the body of a vowel must let go in time for the S that
// follows it. A 150 Hz body at -6 dBFS turns into a 6 kHz tone 6 dB quieter.
void testSibilantAfterBody()
{
    for (double fs : { 44100.0, 48000.0, 96000.0 })
    {
        DeEsserDSP dsp;
        dsp.prepare(fs);
        const int n = (int)fs, change = n / 2;
        const std::vector<float> body = tone(fs, 150.0, -6.0, n), ess = tone(fs, 6000.0, -12.0, n);
        int opened = -1;
        bool shutBefore = true;
        for (int i = 0; i < n && opened < 0; ++i)
        {
            const float x = i < change ? body[(size_t)i] : ess[(size_t)i];
            const float* in[1] = { &x };
            float y = 0.0f;
            float* out[1] = { &y };
            dsp.processBlock(in, out, 1, 1);
            if (i < change) shutBefore = shutBefore && dsp.gateAmount() == 0.0f;
            else if (dsp.gateAmount() >= 0.5f) opened = i;
        }
        char what[128];
        std::snprintf(what, sizeof(what), "%.0f Hz: the gate stays shut on the body alone", fs);
        check(shutBefore, what);
        const double ms = opened < 0 ? 1.0e3 : (opened - change) * 1000.0 / fs;
        std::snprintf(what, sizeof(what), "%.0f Hz: an S 6 dB under the vowel before it is caught within 10 ms (%.2f ms)", fs, ms);
        check(ms < 10.0, what);
        std::printf("  %6.0f Hz: S after a vowel caught in %.2f ms\n", fs, ms);
    }
}

void testHiBand()
{
    Settings on;
    const double wantOn = designResponseDb(on, 48000.0, 14000.0, 1.0);
    checkNear(wantOn, -3.0, 0.1, "the full cut far above HI FREQ is HI DEPTH");
    checkNear(toneGainDb(on, 48000.0, 14000.0, -6.0), wantOn, 0.15, "HI in cuts the top by HI DEPTH");

    Settings off;
    off.hiOn = false;
    checkNear(toneGainDb(off, 48000.0, 14000.0, -6.0), 0.0, 0.15, "HI out leaves the top alone");

    // Above 10 kHz the HI shelf follows HI FREQ.
    Settings high;
    high.hiFreq = 15000.0f;
    checkNear(designResponseDb(high, 48000.0, 12000.0, 1.0), -10.0, 0.1,
              "12 kHz lies inside the ESS band when HI FREQ is 15 kHz");
}

void testCrossedFrequencies()
{
    Settings s;
    s.essFreq = 12000.0f;
    s.hiFreq = 5000.0f;
    checkNear(designResponseDb(s, 48000.0, 8000.0, 1.0), 0.0, 0.01,
              "HI FREQ below ESS FREQ: nothing below ESS FREQ moves");
    checkNear(designResponseDb(s, 48000.0, 18000.0, 1.0), -3.0, 0.1,
              "HI FREQ below ESS FREQ: the HI cut starts at ESS FREQ");
}

// What the reduction meters read, against the response of the main path.
void testBandReduction()
{
    const auto reduction = [](float essFreq, float hiFreq, float gate, float& ess, float& hi) {
        de::MainPathSettings m;
        m.essFreqHz = essFreq;
        m.hiFreqHz = hiFreq;
        m.essDepthDb = 10.0f;
        m.hiCutDb = 3.0f;
        duskaudio::BiquadCoeffsDouble c[de::kMainSections];
        DeEsserDSP::designMainPath(m, 96000.0, c);
        ess = DeEsserDSP::essReductionDb(c, m, 96000.0, gate);
        hi = DeEsserDSP::hiReductionDb(m, gate);
    };
    float ess = 0.0f, hi = 0.0f;
    reduction(4000.0f, 9000.0f, 1.0f, ess, hi);
    checkNear(ess, 10.0, 0.05, "band reduction at full gate: ESS");
    checkNear(hi, 3.0, 1.0e-4, "band reduction at full gate: HI");
    reduction(4000.0f, 9000.0f, 0.0f, ess, hi);
    check(ess == 0.0f && hi == 0.0f, "band reduction at a shut gate is zero");

    // The shelves cannot reach ESS DEPTH in a narrow band, and cut nothing in
    // a closed one: the meter must not claim the full depth there.
    Settings narrow;
    narrow.essFreq = 8000.0f;
    narrow.hiFreq = 8500.0f;
    reduction(narrow.essFreq, narrow.hiFreq, 1.0f, ess, hi);
    checkNear(ess, -designResponseDb(narrow, 48000.0, std::sqrt(8000.0 * 8500.0), 1.0), 1.0e-4,
              "a narrow ESS band reads the cut it gets");
    check(ess < 6.0f, "and that is well short of ESS DEPTH");
    for (float hiFreq : { 12000.0f, 5000.0f })
    {
        reduction(12000.0f, hiFreq, 1.0f, ess, hi);
        check(ess == 0.0f, "a closed ESS band reads no ESS reduction");
        checkNear(hi, 3.0, 1.0e-4, "and the HI reduction is unchanged");
    }
}

void testListen()
{
    Settings s;
    s.listenEss = true;
    checkNear(toneGainDb(s, 48000.0, 6000.0, -12.0), 0.0, 0.6, "LISTEN ESS plays the sibilance band");
    check(toneGainDb(s, 48000.0, 500.0, -12.0) < -60.0, "LISTEN ESS removes what is below the band");

    Settings hi;
    hi.listenHi = true;
    checkNear(toneGainDb(hi, 48000.0, 16000.0, -12.0), 0.0, 0.5, "LISTEN HI plays the top band");
    check(toneGainDb(hi, 48000.0, 1000.0, -12.0) < -60.0, "LISTEN HI removes the rest");
}

// The input delayed by `delay` samples, continuing from `before` (the previous
// run's input) for the first `delay` outputs.
std::vector<float> delayed(const std::vector<float>& in, const std::vector<float>& before, int delay)
{
    std::vector<float> want(in.size(), 0.0f);
    for (size_t i = 0; i < in.size(); ++i)
    {
        const long src = (long)i - delay;
        want[i] = src >= 0 ? in[(size_t)src] : (before.empty() ? 0.0f : before[before.size() + (size_t)src]);
    }
    return want;
}

// Bypass plays the input delayed by the latency, so the latency never changes:
// 23 samples below 80 kHz, none above, bypassed or not.
void testBypassIsExact()
{
    for (double fs : { 48000.0, 96000.0 })
    {
        const int lat = fs < 80000.0 ? 23 : 0;
        DeEsserDSP dsp;
        Settings s;
        s.bypass = true;
        apply(dsp, s);
        dsp.prepare(fs);
        check(dsp.getLatencySamples() == lat, "a bypassed engine reports the oversampler's latency");
        const std::vector<float> none;
        std::vector<float> in = tone(fs, 6000.0, -6.0, 48000), outL, outR;
        run(dsp, in, in, outL, outR);
        check(sameBits(outL, delayed(in, none, lat)), "a settled bypass is the input bit for bit, latency late");

        // Engaging again leaves the latency where it is and fades in.
        dsp.setBypass(false);
        run(dsp, in, in, outL, outR);
        check(dsp.getLatencySamples() == lat, "an active engine reports the same latency");

        // And bypassing settles back to an exact, equally late copy.
        dsp.setBypass(true);
        run(dsp, in, in, outL, outR);
        check(dsp.getLatencySamples() == lat, "the latency holds through the fade");
        std::vector<float> outL2, outR2;
        run(dsp, in, in, outL2, outR2);
        check(sameBits(outL2, delayed(in, in, lat)), "a re-settled bypass is the input bit for bit, latency late");
    }
}

// The control glides land exactly on their targets. A one-pole in float stops
// a few ulps short, at a point that depends on where it started, which left an
// engine that had been at other settings 90 dB off a fresh one.
void testGlidesLand()
{
    const int n = 48000;
    const std::vector<float> x = noise(-12.0, n), silence((size_t)n, 0.0f);
    std::vector<float> ref, refR, out, outR, scratchL, scratchR;
    {
        DeEsserDSP dsp;
        apply(dsp, moved());
        dsp.prepare(48000.0);
        run(dsp, x, x, ref, refR);
    }
    DeEsserDSP dsp;
    dsp.prepare(48000.0);                       // at the defaults
    run(dsp, silence, silence, scratchL, scratchR);
    apply(dsp, moved());                        // glide over to the moved settings
    run(dsp, silence, silence, scratchL, scratchR);
    run(dsp, x, x, out, outR);
    check(sameBits(out, ref), "settled glides leave an engine as if prepared at its settings");
}

// The same for the listen weights: listening once leaves no trace.
void testListenLeavesNoTrace()
{
    const int n = 48000;
    const std::vector<float> x = noise(-12.0, n, 7u), silence((size_t)n, 0.0f);
    std::vector<float> ref, refR, out, outR, scratchL, scratchR;
    {
        DeEsserDSP dsp;
        dsp.prepare(48000.0);
        run(dsp, x, x, ref, refR);
    }
    DeEsserDSP dsp;
    dsp.prepare(48000.0);
    dsp.setListenEss(true);
    run(dsp, silence, silence, scratchL, scratchR);
    dsp.setListenEss(false);
    run(dsp, silence, silence, scratchL, scratchR);
    run(dsp, x, x, out, outR);
    check(sameBits(out, ref), "after LISTEN on and off the output is as before");
}

// A host reset (CLAP reset, AU reset: a render starts) leaves nothing to glide
// from. The engine starts as if prepared at its current settings, bypass
// included, whatever it was doing before.
void testResetStartsLikePrepare()
{
    const int n = 24000;
    const std::vector<float> x = noise(-12.0, n, 3u);
    std::vector<float> ref, refR, out, outR, scratchL, scratchR;
    {
        DeEsserDSP dsp;
        apply(dsp, moved());
        dsp.prepare(48000.0);
        run(dsp, x, x, ref, refR);
    }
    DeEsserDSP dsp;
    Settings before;
    before.bypass = true;
    before.listenHi = true;
    apply(dsp, before);
    dsp.prepare(48000.0);
    run(dsp, x, x, scratchL, scratchR);
    apply(dsp, moved());
    dsp.reset();
    run(dsp, x, x, out, outR);
    check(sameBits(out, ref), "after reset() the engine runs as if just prepared");
}

// The 2x round trip (shared Oversampler, 47-tap halfbands) is a symmetric FIR
// centred 23 host-rate samples late, the latency the engine reports, so a host
// that compensates it lines the output up with the input exactly. Pinned here
// so a change to either shows up.
void testLatency()
{
    for (double fs : { 44100.0, 48000.0, 96000.0 })
    {
        DeEsserDSP dsp;
        Settings s;
        s.threshold = 0.0f;   // keep the gate shut: the main path is then exactly flat
        apply(dsp, s);
        dsp.prepare(fs);
        const bool oversampled = fs < 80000.0;
        check(dsp.getLatencySamples() == (oversampled ? 23 : 0),
              "reported latency matches the processing factor");
        std::vector<float> in(512, 0.0f), outL, outR;
        in[0] = 0.5f;
        run(dsp, in, in, outL, outR);
        double energy = 0.0, moment = 0.0;
        for (int i = 0; i < 512; ++i)
        {
            const double e = (double)outL[(size_t)i] * outL[(size_t)i];
            energy += e;
            moment += e * i;
        }
        checkNear(moment / energy, oversampled ? 23.0 : 0.0, 0.01,
                  "an impulse comes out centred on the reported latency");
    }
}

void testStereoLink()
{
    DeEsserDSP dsp;
    dsp.prepare(48000.0);
    const int n = 72000;
    std::vector<float> l = tone(48000.0, 6000.0, -12.0, n);
    std::vector<float> r = tone(48000.0, 6000.0, -40.0, n);   // below THRESHOLD on its own
    std::vector<float> outL, outR;
    run(dsp, l, r, outL, outR);
    const double gainL = rmsDb(outL, n / 2, n) - rmsDb(l, n / 2, n);
    const double gainR = rmsDb(outR, n / 2, n) - rmsDb(r, n / 2, n);
    checkNear(gainR, gainL, 0.05, "the louder channel's detection cuts both channels alike");
    check(gainL < -9.0, "and the cut is the full one");
}

void testMonoMatchesStereo()
{
    const int n = 48000;
    std::vector<float> x = tone(48000.0, 6000.0, -12.0, n);
    add(x, tone(48000.0, 700.0, -20.0, n));
    std::vector<float> silent((size_t)n, 0.0f), stL, stR;

    DeEsserDSP stereo;
    stereo.prepare(48000.0);
    run(stereo, x, silent, stL, stR);

    DeEsserDSP mono;
    mono.prepare(48000.0);
    std::vector<float> monoOut((size_t)n, 0.0f);
    for (int pos = 0; pos < n; pos += 256)
    {
        const int len = std::min(256, n - pos);
        const float* in[1] = { x.data() + pos };
        float* out[1] = { monoOut.data() + pos };
        mono.processBlock(in, out, 1, len);
    }
    check(std::memcmp(monoOut.data(), stL.data(), (size_t)n * sizeof(float)) == 0,
          "a mono instance matches the left side of a stereo one with a silent right");
}

void testBlockSizeInvariance()
{
    const int n = 30000;
    std::vector<float> x = tone(48000.0, 5500.0, -10.0, n);
    add(x, tone(48000.0, 220.0, -14.0, n, 1.0));
    std::vector<float> ref, refR;
    {
        DeEsserDSP dsp;
        dsp.prepare(48000.0);
        run(dsp, x, x, ref, refR, 512);
    }
    for (int block : { 1, 7, 64, 333 })
    {
        DeEsserDSP dsp;
        dsp.prepare(48000.0);
        std::vector<float> out, outR;
        run(dsp, x, x, out, outR, block);
        check(std::memcmp(out.data(), ref.data(), (size_t)n * sizeof(float)) == 0,
              "the output does not depend on the block size");
    }
}

void testNonFiniteInput()
{
    DeEsserDSP dsp;
    dsp.prepare(48000.0);
    std::vector<float> x = tone(48000.0, 6000.0, -12.0, 48000);
    x[1000] = std::numeric_limits<float>::quiet_NaN();
    x[2000] = std::numeric_limits<float>::infinity();
    std::vector<float> outL, outR;
    run(dsp, x, x, outL, outR);
    bool finite = true;
    for (float v : outL) finite = finite && std::isfinite(v);
    check(finite, "non-finite input never reaches the output");
    check(rmsDb(outL, 24000, 48000) > -40.0, "and the engine keeps working afterwards");
}

// A finite sample at or above +60 dBFS is not audio either. Let through, one
// sample at 1e12 came out of the oversampler as a burst of 1e6.
void testOversizedInput()
{
    for (bool bypassed : { false, true })
        for (float spike : { 1024.0f, 1.0e6f, 1.0e12f, 3.0e38f })
        {
            DeEsserDSP dsp;
            dsp.setBypass(bypassed);
            dsp.prepare(48000.0);
            std::vector<float> x = tone(48000.0, 1000.0, -12.0, 48000), outL, outR;
            x[1000] = spike;
            run(dsp, x, x, outL, outR);
            float peak = 0.0f;
            for (float v : outL) peak = std::max(peak, std::isfinite(v) ? std::fabs(v) : 1.0e9f);
            check(peak < 0.5f, "an oversized input sample is silence, bypassed or not");
            check(rmsDb(outL, 24000, 48000) > -20.0, "and the engine keeps working afterwards");
        }
}

void testAttackTime()
{
    // ATTACK is the time constant of the gate: from a shut gate to 63 % of the
    // way open takes ATTACK once the detector has triggered.
    for (float attackMs : { 1.0f, 5.0f, 20.0f })
    {
        DeEsserDSP dsp;
        Settings s;
        s.attack = attackMs;
        apply(dsp, s);
        dsp.prepare(48000.0);
        const int n = 48000;
        std::vector<float> x = tone(48000.0, 6000.0, -6.0, n);
        std::fill(x.begin(), x.begin() + 4800, 0.0f);
        int first = -1, reached = -1;
        for (int i = 0; i < n && reached < 0; ++i)
        {
            const float* in[2] = { &x[(size_t)i], &x[(size_t)i] };
            float o[2];
            float* out[2] = { &o[0], &o[1] };
            dsp.processBlock(in, out, 2, 1);
            const float g = dsp.gateAmount();
            if (first < 0 && g > 0.0f) first = i;
            if (g >= 0.6321f) reached = i;
        }
        const double ms = (reached - first) * 1000.0 / 48000.0;
        checkNear(ms, attackMs, std::max(0.1, 0.05 * attackMs), "ATTACK sets the gate's time constant");
    }
}

// The same settings behave the same at every host rate: 2x below 80 kHz and
// the host rate above it. Per rate: latency and where an impulse lands, the
// cut at 6 kHz, the attack and release times of the gate in milliseconds, and
// a tail that flushes to exact zero in silence.
void testRates()
{
    struct Timing { double fs, attackMs, releaseMs; };
    std::vector<Timing> timings;
    for (double fs : { 44100.0, 48000.0, 88200.0, 96000.0, 176400.0, 192000.0 })
    {
        const bool oversampled = fs < 80000.0;
        char what[128];

        {
            DeEsserDSP dsp;
            Settings shut;
            shut.threshold = 0.0f;
            apply(dsp, shut);
            dsp.prepare(fs);
            std::snprintf(what, sizeof(what), "%.0f Hz: reported latency", fs);
            check(dsp.getLatencySamples() == (oversampled ? 23 : 0), what);
            std::vector<float> in(1024, 0.0f), outL, outR;
            in[0] = 0.5f;
            run(dsp, in, in, outL, outR);
            double energy = 0.0, moment = 0.0;
            for (int i = 0; i < 1024; ++i)
            {
                const double e = (double)outL[(size_t)i] * outL[(size_t)i];
                energy += e;
                moment += e * i;
            }
            std::snprintf(what, sizeof(what), "%.0f Hz: an impulse lands on the reported latency", fs);
            checkNear(moment / energy, oversampled ? 23.0 : 0.0, 0.01, what);
        }

        const Settings s;
        std::snprintf(what, sizeof(what), "%.0f Hz: a loud 6 kHz tone is cut by ESS DEPTH", fs);
        checkNear(toneGainDb(s, fs, 6000.0, -12.0), -10.0, 0.15, what);

        // Gate timing, ATTACK 5 ms: 0.1 s of silence, 0.5 s of a 6 kHz tone
        // at -12 dBFS, 0.5 s of the same tone at -40 dBFS (under THRESHOLD),
        // then 1.5 s of silence. Attack runs from the first sample the gate
        // moves to 63 % open (the meter holds peaks, so it follows the rise
        // exactly). Release is read from the audio: from the drop to where
        // the quiet tone's cut has recovered to -3 dB.
        Settings slow;
        slow.attack = 5.0f;
        DeEsserDSP dsp;
        apply(dsp, slow);
        dsp.prepare(fs);
        const int start = (int)(0.1 * fs), drop = (int)(0.6 * fs), end = (int)(1.1 * fs);
        const int n = (int)(2.6 * fs);
        std::vector<float> x((size_t)n, 0.0f);
        const std::vector<float> loud = tone(fs, 6000.0, -12.0, end);
        const std::vector<float> quiet = tone(fs, 6000.0, -40.0, end);
        for (int i = start; i < end; ++i) x[(size_t)i] = i < drop ? loud[(size_t)i] : quiet[(size_t)i];
        std::vector<float> out((size_t)n);
        int first = -1, opened = -1;
        for (int i = 0; i < n; ++i)
        {
            const float* in[1] = { x.data() + i };
            float* o[1] = { out.data() + i };
            dsp.processBlock(in, o, 1, 1);
            const float g = dsp.gateAmount();
            if (first < 0 && g > 0.0f) first = i;
            if (opened < 0 && g >= 0.6321f) opened = i;
        }
        // 2 ms windows hold exactly 12 cycles of 6 kHz at any rate. The first
        // windows after the drop still hold the loud tone's filter tail, so
        // the quiet tone must first be seen cut, then recovered.
        const int lat = dsp.getLatencySamples(), win = (int)std::lround(0.002 * fs);
        const double quietRms = std::pow(10.0, -40.0 / 20.0) / std::sqrt(2.0);
        int recovered = -1;
        bool seenCut = false;
        for (int t = drop; t + win < end && recovered < 0; t += std::max(1, win / 8))
        {
            double acc = 0.0;
            for (int i = t; i < t + win; ++i) acc += (double)out[(size_t)(i + lat)] * out[(size_t)(i + lat)];
            const double gainDb = 20.0 * std::log10(std::sqrt(acc / win) / quietRms);
            seenCut = seenCut || gainDb <= -8.0;
            if (seenCut && gainDb >= -3.0) recovered = t + win / 2;
        }
        std::snprintf(what, sizeof(what), "%.0f Hz: the gate opens and lets go again", fs);
        check(first > 0 && opened > 0 && recovered > 0, what);
        timings.push_back({ fs, (opened - first) * 1000.0 / fs, (recovered - drop) * 1000.0 / fs });

        bool flushed = true;
        for (int i = n - (int)(0.5 * fs); i < n; ++i) flushed = flushed && out[(size_t)i] == 0.0f;
        std::snprintf(what, sizeof(what), "%.0f Hz: the tail flushes to exact zero within 1 s", fs);
        check(flushed, what);
    }

    for (const Timing& t : timings)
    {
        char what[128];
        std::snprintf(what, sizeof(what), "%.0f Hz: attack time is ATTACK (%.2f ms)", t.fs, t.attackMs);
        checkNear(t.attackMs, 5.0, 0.25, what);
        // 2 ms of follower decay to THRESHOLD and the gate's fall to a third.
        std::snprintf(what, sizeof(what), "%.0f Hz: release time (%.2f ms)", t.fs, t.releaseMs);
        checkNear(t.releaseMs, 10.0, 0.5, what);
        std::snprintf(what, sizeof(what), "%.0f Hz: release time matches 48 kHz (%.2f ms)", t.fs, t.releaseMs);
        checkNear(t.releaseMs, timings[1].releaseMs, 0.3, what);
        std::printf("  %6.0f Hz: attack %.2f ms, release to -3 dB %.2f ms\n", t.fs, t.attackMs, t.releaseMs);
    }
}
} // namespace

int main()
{
    testSilence();
    testLowTonePasses();
    testSibilantCut();
    testThreshold();
    testBodyMasks();
    testSibilantAfterBody();
    testHiBand();
    testCrossedFrequencies();
    testBandReduction();
    testListen();
    testBypassIsExact();
    testGlidesLand();
    testListenLeavesNoTrace();
    testResetStartsLikePrepare();
    testLatency();
    testStereoLink();
    testMonoMatchesStereo();
    testBlockSizeInvariance();
    testNonFiniteInput();
    testOversizedInput();
    testAttackTime();
    testRates();

    if (failures == 0)
        std::printf("DeEsserDSPTest: all checks passed\n");
    else
        std::printf("DeEsserDSPTest: %d check(s) FAILED\n", failures);
    return failures == 0 ? 0 : 1;
}
