// Copyright (C) 2026 Dusk Audio — GNU GPL v3.0 or later (see repository LICENSE).
//
// The Tube character against the reference units it models.
//
// MultiQTubeReferenceFixtures.hpp holds settings and the reference path's measured
// small-signal magnitude at 16 frequencies, plus harmonic levels of tones. This test runs
// the same settings through MultiQTube (the whole path: oversampler, both networks, both
// amplifiers) and holds it to:
//
//   response   every point within 0.5 dB of the reference, at 48 and 96 kHz, and at
//              44.1 kHz below 15 kHz (the reference itself rolls off differently there)
//   harmonics  second and third within 3 dB of the reference wherever the reference is
//              above -100 dBc
//
// It also checks what the model promises on its own: Drive 0 is a linear path, a knob
// sweep leaves no step in the audio, and the mid section leaves the path when it is off.

#include "../core/MultiQTube.hpp"
#include "MultiQTubeReferenceFixtures.hpp"

#include <cmath>
#include <cstdio>
#include <vector>

using duskaudio::MultiQTube;

namespace
{
int failures = 0;

void check(bool ok, const char* what)
{
    if (! ok)
    {
        ++failures;
        std::printf("FAIL  %s\n", what);
    }
}

MultiQTube::Parameters paramsFor(const tubefixture::Row& r)
{
    MultiQTube::Parameters p;
    p.lfBoostFreq = MultiQTube::kLfHz[r.lfFreq];
    p.hfBoostFreq = MultiQTube::kHfBoostHz[r.hfFreq];
    p.hfAttenFreq = MultiQTube::kHfAttenHz[r.hfAttenFreq];
    p.lfBoostGain = static_cast<float>(r.lfBoost);
    p.lfAttenGain = static_cast<float>(r.lfAtten);
    p.hfBoostGain = static_cast<float>(r.hfBoost);
    p.hfBoostBandwidth = static_cast<float>(r.hfBandwidth / 10.0);
    p.hfAttenGain = static_cast<float>(r.hfAtten);
    p.midEnabled = r.mid != 0;
    p.midLowFreq = MultiQTube::kMidLowHz[r.lowFreq];
    p.midDipFreq = MultiQTube::kMidDipHz[r.dipFreq];
    p.midHighFreq = MultiQTube::kMidHighHz[r.highFreq];
    p.midLowPeak = static_cast<float>(r.lowPeak);
    p.midDip = static_cast<float>(r.dip);
    p.midHighPeak = static_cast<float>(r.highPeak);
    return p;
}

std::vector<float> render(MultiQTube& tube, const std::vector<float>& in)
{
    std::vector<float> l(in), r(in);
    float* ch[2] = { l.data(), r.data() };
    const int n = static_cast<int>(in.size());
    for (int pos = 0; pos < n; pos += 256)
        {
            float* blk[2] = { ch[0] + pos, ch[1] + pos };
            tube.process(blk, 2, std::min(256, n - pos));
        }
    return l;
}

double magnitudeDb(const std::vector<float>& h, double hz, double rate)
{
    const double w = 2.0 * 3.14159265358979323846 * hz / rate;
    double re = 0.0, im = 0.0;
    for (size_t i = 0; i < h.size(); ++i)
    {
        re += h[i] * std::cos(w * static_cast<double>(i));
        im -= h[i] * std::sin(w * static_cast<double>(i));
    }
    return 10.0 * std::log10(std::max(re * re + im * im, 1e-30));
}

void responseRows(double rate, double topHz)
{
    double worst = 0.0;
    int worstRow = -1;
    double worstHz = 0.0;
    int row = 0;
    for (const auto& r : tubefixture::kTubeResponse)
    {
        MultiQTube tube;
        tube.prepare(rate, 256, 2);
        auto p = paramsFor(r);
        p.tubeDrive = 0.0f;   // the fixture is the small-signal response
        tube.setParameters(p);
        std::vector<float> in(static_cast<size_t>(rate * 2.0), 0.0f);
        in[0] = 1.0f;
        const auto h = render(tube, in);
        for (int k = 0; k < tubefixture::kPoints; ++k)
        {
            const double hz = tubefixture::kTubeFixtureHz[k];
            if (hz > topHz)
                continue;
            const double err = std::abs(magnitudeDb(h, hz, rate) - r.db[k]);
            if (err > worst) { worst = err; worstRow = row; worstHz = hz; }
        }
        ++row;
    }
    std::printf("response at %.0f Hz: worst %.3f dB (row %d at %.0f Hz) over %d rows\n", rate, worst, worstRow, worstHz, row);
    check(worst <= 0.5, "response within 0.5 dB of the reference");
}

struct Tone { double h1, h2, h3; };

Tone harmonics(const std::vector<float>& y, double hz, double rate)
{
    const size_t n = static_cast<size_t>(rate);          // last second: whole cycles
    const size_t start = y.size() - n;
    Tone t {};
    double* out[3] = { &t.h1, &t.h2, &t.h3 };
    for (int k = 1; k <= 3; ++k)
    {
        const double w = 2.0 * 3.14159265358979323846 * hz * k / rate;
        double re = 0.0, im = 0.0;
        for (size_t i = 0; i < n; ++i)
        {
            re += y[start + i] * std::cos(w * static_cast<double>(i));
            im += y[start + i] * std::sin(w * static_cast<double>(i));
        }
        *out[k - 1] = 10.0 * std::log10(std::max(re * re + im * im, 1e-30));
    }
    return t;
}

std::vector<float> tone(double hz, double levelDb, double rate, double seconds)
{
    std::vector<float> x(static_cast<size_t>(rate * seconds));
    const double a = std::pow(10.0, levelDb / 20.0);
    for (size_t i = 0; i < x.size(); ++i)
        x[i] = static_cast<float>(a * std::sin(2.0 * 3.14159265358979323846 * hz * static_cast<double>(i) / rate));
    return x;
}

void harmonicRows()
{
    const double rate = 48000.0;
    double worst = 0.0;
    for (const auto& r : tubefixture::kTubeHarmonics)
    {
        MultiQTube tube;
        tube.prepare(rate, 256, 2);
        MultiQTube::Parameters p;
        p.lfBoostFreq = MultiQTube::kLfHz[r.lfFreq];
        p.lfBoostGain = static_cast<float>(r.lfBoost);
        p.midEnabled = r.mid != 0;
        p.tubeDrive = 0.3f;   // the reference units' own level
        tube.setParameters(p);
        const auto y = render(tube, tone(r.toneHz, r.levelDb, rate, 3.0));
        const Tone t = harmonics(y, r.toneHz, rate);
        const double h2 = t.h2 - t.h1, h3 = t.h3 - t.h1;
        std::printf("harmonics %5.0f Hz %+4.0f dBFS boost %g mid %d:  H2 %7.2f (ref %7.2f)  H3 %7.2f (ref %7.2f)\n",
                    r.toneHz, r.levelDb, r.lfBoost, r.mid, h2, r.h2Dbc, h3, r.h3Dbc);
        if (r.h2Dbc > -100.0) worst = std::max(worst, std::abs(h2 - r.h2Dbc));
        if (r.h3Dbc > -100.0) worst = std::max(worst, std::abs(h3 - r.h3Dbc));
    }
    std::printf("harmonics: worst %.2f dB\n", worst);
    check(worst <= 3.0, "harmonics within 3 dB of the reference");
}

void driveZeroIsLinear()
{
    const double rate = 48000.0;
    auto run = [&](float gain)
    {
        MultiQTube tube;
        tube.prepare(rate, 256, 2);
        MultiQTube::Parameters p;
        p.lfBoostGain = 6.0f; p.hfBoostGain = 5.0f; p.midLowPeak = 4.0f;
        p.tubeDrive = 0.0f;
        tube.setParameters(p);
        auto x = tone(90.0, -6.0, rate, 1.0);
        for (auto& v : x) v *= gain;
        return render(tube, x);
    };
    const auto a = run(1.0f), b = run(0.25f);
    double worst = 0.0;
    for (size_t i = 0; i < a.size(); ++i)
        worst = std::max(worst, std::abs(static_cast<double>(a[i]) - 4.0 * static_cast<double>(b[i])));
    std::printf("drive 0 linearity: worst deviation %.2e\n", worst);
    check(worst < 2e-5, "Drive 0 is a linear path");
}

void knobSweepHasNoStep()
{
    // A 1 kHz tone while the low boost jumps from 0 to 10: the audio may change level, but
    // no single sample step may exceed what the loudest steady tone itself steps by.
    const double rate = 48000.0;
    MultiQTube tube;
    tube.prepare(rate, 256, 2);
    MultiQTube::Parameters p;
    p.lfBoostFreq = 100.0f;
    tube.setParameters(p);
    auto x = tone(1000.0, -12.0, rate, 1.0);
    std::vector<float> y(x.size());
    float* ch[2] = { x.data(), y.data() };
    std::vector<float> scratch(x);
    ch[1] = scratch.data();
    const int n = static_cast<int>(x.size());
    for (int pos = 0; pos < n; pos += 64)
    {
        if (pos >= n / 2) { p.lfBoostGain = 10.0f; p.hfBoostGain = 10.0f; tube.setParameters(p); }
        float* blk[2] = { ch[0] + pos, ch[1] + pos };
        tube.process(blk, 2, std::min(64, n - pos));
    }
    double steady = 0.0, moving = 0.0;
    for (int i = n / 4; i < n / 2 - 1; ++i) steady = std::max(steady, std::abs(static_cast<double>(x[static_cast<size_t>(i + 1)] - x[static_cast<size_t>(i)])));
    double after = 0.0;
    for (int i = n - n / 8; i < n - 1; ++i) after = std::max(after, std::abs(static_cast<double>(x[static_cast<size_t>(i + 1)] - x[static_cast<size_t>(i)])));
    for (int i = n / 2 - 2; i < n - n / 8; ++i) moving = std::max(moving, std::abs(static_cast<double>(x[static_cast<size_t>(i + 1)] - x[static_cast<size_t>(i)])));
    std::printf("knob jump: largest step while moving %.5f, steady before %.5f, steady after %.5f\n", moving, steady, after);
    check(moving <= 1.25 * std::max(steady, after), "a knob jump leaves no step in the audio");
}

void midOffLeavesThePath()
{
    // With the mid section off its settings must not matter.
    const double rate = 48000.0;
    auto run = [&](float lowPeak)
    {
        MultiQTube tube;
        tube.prepare(rate, 256, 2);
        MultiQTube::Parameters p;
        p.midEnabled = false;
        p.midLowPeak = lowPeak; p.midDip = lowPeak;
        tube.setParameters(p);
        return render(tube, tone(500.0, -12.0, rate, 0.5));
    };
    const auto a = run(0.0f), b = run(10.0f);
    bool same = true;
    for (size_t i = 0; i < a.size(); ++i) same = same && a[i] == b[i];
    check(same, "mid settings are inert while the mid section is off");
}
} // namespace

int main()
{
    responseRows(48000.0, 21000.0);
    responseRows(96000.0, 21000.0);
    responseRows(44100.0, 15000.0);
    harmonicRows();
    driveZeroIsLinear();
    knobSweepHasNoStep();
    midOffLeavesThePath();
    std::printf(failures == 0 ? "PASS\n" : "FAILED: %d check(s)\n", failures);
    return failures == 0 ? 0 : 1;
}
