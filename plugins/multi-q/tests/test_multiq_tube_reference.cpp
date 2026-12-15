// Copyright (C) 2026 Dusk Audio — GNU GPL v3.0 or later (see repository LICENSE).
//
// The Tube character against the reference units it models.
//
// MultiQTubeReferenceFixtures.hpp holds settings and the reference path's measured
// small-signal magnitude at 16 frequencies, plus harmonic levels of tones. This test runs
// the same settings through MultiQTube (the whole path: oversampler, both networks, both
// amplifiers) and holds it to:
//
//   response   every point within 0.5 dB of the reference, at 44.1, 48 and 96 kHz against
//              the reference at 48 kHz, and at 44.1 and 32 kHz against the reference at
//              that rate
//   harmonics  second and third within 3 dB of the reference wherever the reference is
//              above -100 dBc, at 48 kHz and at 192 kHz with 4x oversampling (the
//              highest internal rate, where an unconstrained input FIR once boosted
//              the oversampler's images into the amplifier)
//
// It also checks what the model promises on its own: the curve display reads the response
// the path plays at the host rate, in every sample-rate family; Drive 0 is a linear path; a knob
// jump, a switch turn and a Drive jump leave no step in the audio; a frequency switch on
// a sharp resonance does not burst; the mid section leaves the path when it is off; with
// a unit's IN switch off its knobs do nothing, and turning IN leaves no step; a sample
// that is not audio leaves nothing behind.

#include "../../shared-daf/tests/DuskTestGroups.hpp"
#include "../core/MultiQTube.hpp"
#include "../core/MultiQTubeTransfer.hpp"
#include "MultiQTubeReferenceFixtures.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <vector>

using duskaudio::MultiQTube;

namespace
{
int failures = 0;

// Bound on the curvature of the output during a knob jump, as a multiple of the curvature
// of the tone it ends on. A glided jump stays at that tone's own curvature (measured 1.00);
// with the knob glide removed it is 7.6 times, with the coefficient ramp removed 25 times.
constexpr double kKnobJumpCurvatureRatio = 2.0;
// The same bound for a switch turn (1.07 crossfaded; 1288 with the coefficients set outright)
// and for a Drive jump (1.10 ramped; 21.9 applied once per control interval).
constexpr double kSwitchTurnCurvatureRatio = 2.0;
// Transfer to Digital, worst difference between what the transferred bands play and the Tube
// curve, 20 Hz to 20 kHz. Ordinary settings measure up to 1.5 dB (a first-order shelf against
// a biquad one; a bell 2 kHz under Nyquist at 44.1 kHz). Read without regard to what the
// Digital designer realises, a default high boost was 13.5 dB off at 48 kHz; with the high
// pair read off the two controls together but not fitted, 160 of 945 pairs were over 2 dB.
// High boost at 10 and sharp against the high cut at 10 is what bells and shelves cannot
// carry: 5.7 dB as built on the 8 kHz / 5 kHz pair, 18.7 dB when the two were read apart and summed.
constexpr double kTransferBoundDb = 2.0;
constexpr double kTransferResonanceBoundDb = 7.0;
// The same corner on every pair of the two high switches: up to 7.7 dB (boost and cut both
// on 5 kHz).
constexpr double kTransferCornerSweepBoundDb = 8.0;
constexpr double kDriveJumpCurvatureRatio = 2.0;
// Tube curve display (responseDb) against the path's rendered response, over every fixture
// row. With Oversampling Off the 95th percentile measures 0.047 dB at 48 kHz, 0.048 at 44.1,
// 0.050 at 88.2 and 0.016 at 32; read without the host rate's voicing, 0.072 at 44.1 and
// 88.2 and 0.152 at 32. The worst point is what the input FIR leaves of a sharp high boost
// (row 61), 0.300 dB at 48 kHz and up to 0.331 at 88.2; without the voicing, 0.842 dB at
// 32 kHz (row 28). Where the path runs faster (2x at 88.2 kHz, 4x everywhere) the FIR leaves
// less: 95th percentile 0.011 to 0.020 dB, worst 0.030 to 0.143 dB.
constexpr double kDisplayP95BoundDb = 0.06;
constexpr double kDisplayWorstBoundDb = 0.35;

void check(bool ok, const char* what)
{
    if (! ok)
    {
        ++failures;
        std::printf("FAIL  %s\n", what);
    }
}

// The larger of `worst` and `value`. A non-finite value makes it infinite and keeps it
// there: std::max drops a NaN, so a broken render would otherwise read as a small error.
double worstOf(double worst, double value)
{
    return std::isfinite(value) ? std::max(worst, value) : std::numeric_limits<double>::infinity();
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
    p.programIn = r.programIn != 0;
    p.midIn = r.midIn != 0;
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

// Magnitude in dB of `h` at `hz`: one DFT bin, its phasor advanced by a rotation each sample
// rather than read from cos and sin (in double, it drifts by about 1e-10 over a few hundred
// thousand samples).
double magnitudeDb(const std::vector<float>& h, double hz, double rate)
{
    const double w = 2.0 * 3.14159265358979323846 * hz / rate;
    const double stepRe = std::cos(w), stepIm = -std::sin(w);
    double zRe = 1.0, zIm = 0.0, re = 0.0, im = 0.0;
    for (const float x : h)
    {
        re += x * zRe;
        im += x * zIm;
        const double nextRe = zRe * stepRe - zIm * stepIm;
        zIm = zRe * stepIm + zIm * stepRe;
        zRe = nextRe;
    }
    return 10.0 * std::log10(std::max(re * re + im * im, 1e-30));
}

// Every row against the reference measured at 48 kHz, or, with `family`, against the same rows
// measured at the rate of another of the reference's sample-rate families.
void responseRows(double rate, double topHz, const tubefixture::FamilyResponse* family = nullptr)
{
    if (family != nullptr)
        topHz = std::min(topHz, family->maxMeasuredHz);

    double worst = 0.0;
    int worstRow = -1;
    double worstHz = 0.0;
    int row = 0;
    for (const auto& r : tubefixture::kTubeResponse)
    {
        const double* reference = family != nullptr ? family->rows[row].db : r.db;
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
            double err = std::abs(magnitudeDb(h, hz, rate) - reference[k]);
            if (! std::isfinite(err)) err = std::numeric_limits<double>::infinity();
            if (err > worst) { worst = err; worstRow = row; worstHz = hz; }
        }
        ++row;
    }
    std::printf("response at %.0f Hz%s: worst %.3f dB (row %d at %.0f Hz) over %d rows\n", rate,
                family != nullptr ? " (reference at this rate)" : "", worst, worstRow, worstHz, row);
    check(worst <= 0.5, "response within 0.5 dB of the reference");
}

// The `q` quantile of `v` (a non-finite entry reads as infinite; so does an empty `v`, which
// measured nothing).
double quantile(std::vector<double> v, double q)
{
    if (v.empty())
        return std::numeric_limits<double>::infinity();
    for (double& x : v)
        if (! std::isfinite(x)) x = std::numeric_limits<double>::infinity();
    const auto at = v.begin() + static_cast<std::ptrdiff_t>(q * static_cast<double>(v.size() - 1));
    std::nth_element(v.begin(), at, v.end());
    return *at;
}

// The Tube curve display and Transfer to Digital (responseDb) read the response the path
// plays at the host rate, in each of the reference's sample-rate families: every fixture
// row, 20 Hz to 20 kHz or 0.45 of the rate, at every Oversampling setting (the display does
// not depend on it; the path designs its networks at the rate it runs at, which is 1x, 2x or
// 4x of the host rate depending on both). Read without the rate (the 48 kHz family's curve,
// as the display once did at every rate) is printed alongside, for the record.
void displayIsThePathsResponse()
{
    constexpr int kDisplayPoints = 40;
    for (const double rate : { 48000.0, 44100.0, 32000.0, 88200.0 })
        for (int mode = 0; mode < 3; ++mode)
        {
            const double topHz = std::min(20000.0, 0.45 * rate);
            float hz[kDisplayPoints];
            for (int k = 0; k < kDisplayPoints; ++k)
                hz[k] = static_cast<float>(20.0 * std::pow(topHz / 20.0, k / (kDisplayPoints - 1.0)));
            std::vector<double> errors, unvoicedErrors;
            double worst = 0.0, worstHz = hz[0];
            int row = 0, worstRow = 0;
            for (const auto& r : tubefixture::kTubeResponse)
            {
                auto p = paramsFor(r);
                p.tubeDrive = 0.0f;   // the display is the small-signal response
                MultiQTube tube;
                tube.prepare(rate, 256, 2);
                tube.setOversampling(mode);
                tube.setParameters(p);
                std::vector<float> in(static_cast<size_t>(rate * 2.0), 0.0f);
                in[0] = 1.0f;
                const auto h = render(tube, in);
                float shown[kDisplayPoints], unvoiced[kDisplayPoints];
                MultiQTube::responseDb(p, rate, hz, kDisplayPoints, shown);
                MultiQTube::responseDb(p, 48000.0, hz, kDisplayPoints, unvoiced);
                for (int k = 0; k < kDisplayPoints; ++k)
                {
                    const double played = magnitudeDb(h, hz[k], rate);
                    const double err = std::abs(played - shown[k]);
                    if (! (err <= worst)) { worstRow = row; worstHz = hz[k]; }
                    worst = worstOf(worst, err);
                    errors.push_back(err);
                    unvoicedErrors.push_back(std::abs(played - unvoiced[k]));
                }
                ++row;
            }
            const double p95 = quantile(errors, 0.95);
            std::printf("display against the path at %.0f Hz, Oversampling %d: 95th percentile %.3f dB, worst %.3f dB"
                        " (row %d at %.0f Hz); read without the rate %.3f / %.3f dB\n", rate, mode, p95, worst, worstRow,
                        worstHz, quantile(unvoicedErrors, 0.95), quantile(unvoicedErrors, 1.0));
            check(p95 <= kDisplayP95BoundDb && worst <= kDisplayWorstBoundDb,
                  "the Tube display is the response the path plays at the host rate");
        }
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

void harmonicRows(double rate, int oversampling)
{
    double worst = 0.0;
    for (const auto& r : tubefixture::kTubeHarmonics)
    {
        MultiQTube tube;
        tube.prepare(rate, 256, 2);
        tube.setOversampling(oversampling);
        MultiQTube::Parameters p;
        p.lfBoostFreq = MultiQTube::kLfHz[r.lfFreq];
        p.lfBoostGain = static_cast<float>(r.lfBoost);
        p.midEnabled = r.mid != 0;
        p.programIn = r.programIn != 0;
        p.tubeDrive = 0.3f;   // the reference units' own level
        tube.setParameters(p);
        const auto y = render(tube, tone(r.toneHz, r.levelDb, rate, 3.0));
        const Tone t = harmonics(y, r.toneHz, rate);
        const double h2 = t.h2 - t.h1, h3 = t.h3 - t.h1;
        std::printf("harmonics %6.0f/%d %5.0f Hz %+4.0f dBFS boost %g mid %d in %d:  H2 %7.2f (ref %7.2f)  H3 %7.2f (ref %7.2f)\n",
                    rate, oversampling, r.toneHz, r.levelDb, r.lfBoost, r.mid, r.programIn, h2, r.h2Dbc, h3, r.h3Dbc);
        const double inf = std::numeric_limits<double>::infinity();
        if (r.h2Dbc > -100.0) worst = std::max(worst, std::isfinite(h2) ? std::abs(h2 - r.h2Dbc) : inf);
        if (r.h3Dbc > -100.0) worst = std::max(worst, std::isfinite(h3) ? std::abs(h3 - r.h3Dbc) : inf);
    }
    std::printf("harmonics at %.0f Hz, oversampling %d: worst %.2f dB\n", rate, oversampling, worst);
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
        worst = worstOf(worst, std::abs(static_cast<double>(a[i]) - 4.0 * static_cast<double>(b[i])));
    std::printf("drive 0 linearity: worst deviation %.2e\n", worst);
    check(worst < 2e-5, "Drive 0 is a linear path");
}

// Largest second difference of x over [from, to): a step in the audio or in its slope
// shows here long before it shows in the level.
double curvature(const std::vector<float>& x, int from, int to)
{
    double worst = 0.0;
    for (int i = from + 1; i < to - 1; ++i)
        worst = worstOf(worst, std::abs(static_cast<double>(x[static_cast<size_t>(i + 1)]) - 2.0 * static_cast<double>(x[static_cast<size_t>(i)])
                                         + static_cast<double>(x[static_cast<size_t>(i - 1)])));
    return worst;
}

void knobJumpIsGlided()
{
    // A 100 Hz tone while the low boost jumps from 0 to 10 (a 16 dB rise at 100 Hz). The
    // knob glides over tens of milliseconds and the coefficients ramp between control
    // updates, so the curvature of the output stays at that of the boosted tone itself.
    // Without the glide the rise takes one control interval; without the ramp each
    // update is a step.
    const double rate = 48000.0;
    MultiQTube tube;
    tube.prepare(rate, 256, 2);
    MultiQTube::Parameters p;
    p.lfBoostFreq = 100.0f;
    p.tubeDrive = 0.0f;
    tube.setParameters(p);
    std::vector<float> l = tone(100.0, -12.0, rate, 1.5), r = l;
    const int n = static_cast<int>(l.size());
    const int jump = n / 3;
    for (int pos = 0; pos < n; pos += 64)
    {
        if (pos >= jump) { p.lfBoostGain = 10.0f; tube.setParameters(p); }
        float* blk[2] = { l.data() + pos, r.data() + pos };
        tube.process(blk, 2, std::min(64, n - pos));
    }
    const double moving = curvature(l, jump - 64, n - n / 6);
    const double after = curvature(l, n - n / 6, n);
    std::printf("knob jump: curvature while moving %.3e, of the boosted tone %.3e (ratio %.2f)\n", moving, after, moving / after);
    check(std::isfinite(after) && moving <= kKnobJumpCurvatureRatio * after, "a knob jump is glided, not stepped");
}

// Runs a tone through the Tube path, applies `change` to the parameters a third of the way
// in, and returns the curvature around the change over the larger of the steady curvatures
// before and after it.
template <class Change>
double curvatureAcross(double rate, double toneHz, double levelDb, MultiQTube::Parameters p, Change&& change)
{
    MultiQTube tube;
    tube.prepare(rate, 256, 2);
    tube.setParameters(p);
    std::vector<float> l = tone(toneHz, levelDb, rate, 1.5), r = l;
    const int n = static_cast<int>(l.size());
    const int at = n / 3;
    bool changed = false;
    for (int pos = 0; pos < n; pos += 64)
    {
        if (pos >= at && ! changed) { change(p); tube.setParameters(p); changed = true; }
        float* blk[2] = { l.data() + pos, r.data() + pos };
        tube.process(blk, 2, std::min(64, n - pos));
    }
    const double steady = std::max(curvature(l, at / 2, at - 64), curvature(l, n - n / 6, n));
    const double around = curvature(l, at - 64, n - n / 6);
    return std::isfinite(steady) && std::isfinite(around) && steady > 0.0
        ? around / steady : std::numeric_limits<double>::infinity();
}

void switchTurnIsCrossfaded()
{
    // A 100 Hz tone through a half-way dip while the dip switch goes from 200 Hz to 7 kHz:
    // the level at 100 Hz changes by a few dB. The old design fades out under the new one
    // over 10 ms; set outright, the coefficients step the audio.
    MultiQTube::Parameters p;
    p.tubeDrive = 0.0f;
    p.midDip = 5.0f; p.midDipFreq = 200.0f; p.midLowFreq = 1000.0f;
    const double ratio = curvatureAcross(44100.0, 100.0, -12.0, p, [](MultiQTube::Parameters& q) { q.midDipFreq = 7000.0f; });
    std::printf("switch turn: curvature ratio %.2f\n", ratio);
    check(ratio <= kSwitchTurnCurvatureRatio, "a switch turn is crossfaded, not stepped");
}

void driveJumpIsRamped()
{
    // A 40 Hz tone at -6 dBFS with the mid section in, Drive from 0.3 to 1: the distortion
    // products grow, the tone itself does not move. Drive ramps per sample; applied once per
    // control interval it is a stair.
    MultiQTube::Parameters p;
    p.tubeDrive = 0.3f;
    const double ratio = curvatureAcross(48000.0, 40.0, -6.0, p, [](MultiQTube::Parameters& q) { q.tubeDrive = 1.0f; });
    std::printf("drive jump: curvature ratio %.2f\n", ratio);
    check(ratio <= kDriveJumpCurvatureRatio, "a Drive jump is ramped, not stepped");
}

// Drive turned to 0 after loud bass, left there through silence, then turned up again on new
// audio: the transformer's flux has run down, so the new audio plays as it does through a
// path that never had the bass. Held at Drive 0, the flux would put the bass's level on its
// first cycles.
void driveZeroLetsFluxRunDown()
{
    const double rate = 48000.0;
    auto run = [&](bool bass)
    {
        MultiQTube tube;
        tube.prepare(rate, 256, 2);
        MultiQTube::Parameters p;
        p.lfBoostGain = 6.0f;
        p.tubeDrive = 0.3f;
        tube.setParameters(p);
        auto first = tone(40.0, 0.0, rate, 1.0);
        if (! bass) std::fill(first.begin(), first.end(), 0.0f);
        render(tube, first);
        p.tubeDrive = 0.0f;
        tube.setParameters(p);
        render(tube, std::vector<float>(static_cast<size_t>(3.0 * rate), 0.0f));
        p.tubeDrive = 0.3f;
        tube.setParameters(p);
        return render(tube, tone(100.0, -6.0, rate, 0.25));
    };
    const auto withBass = run(true), without = run(false);
    double worst = 0.0;
    for (size_t i = 0; i < withBass.size(); ++i)
        worst = worstOf(worst, std::abs(static_cast<double>(withBass[i]) - static_cast<double>(without[i])));
    std::printf("drive 0 after bass: worst difference on the new audio %.2e\n", worst);
    check(worst < 1e-5, "the flux runs down at Drive 0");
}

void switchOnSharpResonanceDoesNotBurst()
{
    // High boost 10 at its sharpest with the high cut at 10: the network's most resonant
    // corner. Turning the boost frequency switch there must not blow up; ramping the state
    // matrix between the two designs did (against that version this check reads 121 times
    // the steady peak).
    const double rate = 44100.0;
    MultiQTube tube;
    tube.prepare(rate, 256, 2);
    MultiQTube::Parameters p;
    p.midEnabled = false;
    p.hfBoostGain = 10.0f; p.hfBoostBandwidth = 0.0f; p.hfBoostFreq = 16000.0f;
    p.hfAttenGain = 10.0f; p.hfAttenFreq = 5000.0f;
    tube.setParameters(p);
    const int n = static_cast<int>(rate * 1.5);
    std::vector<float> l(static_cast<size_t>(n)), r;
    uint32_t state = 12345u;
    for (auto& v : l)
    {
        state = state * 1664525u + 1013904223u;
        v = static_cast<float>(static_cast<double>(state >> 8) / 16777216.0 - 0.5);
    }
    r = l;
    const int flip = n / 3, back = 2 * n / 3;
    for (int pos = 0; pos < n; pos += 64)
    {
        p.hfBoostFreq = (pos >= flip && pos < back) ? 10000.0f : 16000.0f;
        tube.setParameters(p);
        float* blk[2] = { l.data() + pos, r.data() + pos };
        tube.process(blk, 2, std::min(64, n - pos));
    }
    auto peak = [&](int from, int to)
    {
        double m = 0.0;
        for (int i = from; i < to; ++i) m = worstOf(m, std::abs(static_cast<double>(l[static_cast<size_t>(i)])));
        return m;
    };
    const int settle = static_cast<int>(0.1 * rate);
    const double steady = std::max(peak(settle, flip), peak(flip + settle, back));
    const double turning = std::max(peak(flip, flip + settle), peak(back, back + settle));
    std::printf("switch on a sharp resonance: peak while turning %.3f, steady %.3f (ratio %.2f)\n", turning, steady, turning / steady);
    check(std::isfinite(steady) && turning <= 2.0 * steady, "a frequency switch on a sharp resonance does not burst");
}

void fluxDecaysAtDriveZero()
{
    // Drive 1 on loud bass, then Drive 0 through four seconds of silence, then Drive 0.3
    // on new audio. The transformer's flux has to have decayed meanwhile: from the moment
    // the new audio starts, the output must match a path that sat at Drive 0 on silence
    // all along. With the flux held while Drive was at 0 this check reads 8.8e-5, which
    // does not shrink with longer silence; with it decaying, what is left after four seconds is
    // the amplifiers' 1 Hz coupling filters letting go of the DC the hot bass made (3e-6
    // after two seconds, 1e-7 after four: float rounding).
    const double rate = 48000.0;
    const int block = 256;
    auto run = [&](bool loudFirst)
    {
        MultiQTube tube;
        tube.prepare(rate, block, 2);
        MultiQTube::Parameters p;
        p.lfBoostGain = 6.0f;
        p.tubeDrive = loudFirst ? 1.0f : 0.0f;
        tube.setParameters(p);
        std::vector<float> l, r;
        auto feed = [&](const std::vector<float>& x, bool keep)
        {
            std::vector<float> a(x), b(x);
            for (size_t pos = 0; pos < a.size(); pos += block)
            {
                float* blk[2] = { a.data() + pos, b.data() + pos };
                tube.process(blk, 2, (int) std::min<size_t>(block, a.size() - pos));
            }
            if (keep) l = a;
        };
        feed(loudFirst ? tone(40.0, -3.0, rate, 0.5) : std::vector<float>((size_t) (rate * 0.5), 0.0f), false);
        p.tubeDrive = 0.0f;
        tube.setParameters(p);
        feed(std::vector<float>((size_t) (rate * 4.0), 0.0f), false);
        p.tubeDrive = 0.3f;
        tube.setParameters(p);
        feed(tone(100.0, -6.0, rate, 0.5), true);
        return l;
    };
    const auto withHistory = run(true), fresh = run(false);
    double worst = 0.0;
    for (size_t i = 0; i < withHistory.size(); ++i)
        worst = worstOf(worst, std::abs(static_cast<double>(withHistory[i]) - static_cast<double>(fresh[i])));
    std::printf("flux at Drive 0: largest difference from a path without the old bass %.2e\n", worst);
    check(worst < 1e-6, "the transformer flux decays while Drive is at 0");
}

// Drive turned to 0 just after the mid section was overloaded. The bias the overload charged
// leaves the path with the Drive, and the output must not step where it leaves: clearing it in
// one sample under the swing it was making once stepped the output by 0.75 at 48 kHz and 0.86
// at 96 kHz. With Drive left where it is, the largest one-sample change over the same span is
// 4.5e-4 at 48 kHz and 1.7e-4 at 96 kHz (the swing itself).
void driveToZeroAfterOverloadDoesNotStep()
{
    for (const double rate : { 48000.0, 96000.0 })
    {
        MultiQTube tube;
        tube.prepare(rate, 256, 2);
        MultiQTube::Parameters p;   // Drive 0.3: the reference units' own level
        tube.setParameters(p);
        std::vector<float> l = tone(1000.0, 12.0, rate, 0.3);
        l.resize(static_cast<size_t>(rate), 0.0f);
        std::vector<float> r = l;
        const int n = static_cast<int>(l.size());
        const int turn = static_cast<int>(0.32 * rate);
        bool turned = false;
        for (int pos = 0; pos < n; pos += 64)
        {
            if (pos >= turn && ! turned) { p.tubeDrive = 0.0f; tube.setParameters(p); turned = true; }
            float* blk[2] = { l.data() + pos, r.data() + pos };
            tube.process(blk, 2, std::min(64, n - pos));
        }
        double worst = 0.0;
        for (int i = turn + 1; i < n; ++i)
            worst = worstOf(worst, std::abs(static_cast<double>(l[static_cast<size_t>(i)]) - static_cast<double>(l[static_cast<size_t>(i - 1)])));
        std::printf("drive to 0 after an overload at %.0f Hz: largest one-sample change %.2e\n", rate, worst);
        check(worst < 1e-3, "turning Drive to 0 after an overload does not step the output");
    }
}

// Driven past its input limit (kLimit at the level the amplifier works at, +48 dBFS) an
// amplifier holds its output where the limit puts it. It once let the input's own part through
// there: with input gain +12, low boost 10 at 60 Hz and Drive 1, a 60 Hz tone at 0 dBFS came
// out at 5.93 (+15.5 dBFS) against 1.13 at -4 dBFS.
void limitHoldsPastTheClamp()
{
    const double rate = 96000.0;
    auto peakAt = [&](double levelDb)
    {
        MultiQTube tube;
        tube.prepare(rate, 256, 2);
        MultiQTube::Parameters p;
        p.midEnabled = false;
        p.inputGain = 12.0f;
        p.lfBoostFreq = 60.0f; p.lfBoostGain = 10.0f;
        p.tubeDrive = 1.0f;
        tube.setParameters(p);
        const auto y = render(tube, tone(60.0, levelDb, rate, 1.0));
        double peak = 0.0;
        for (size_t i = y.size() / 2; i < y.size(); ++i)
            peak = worstOf(peak, std::abs(static_cast<double>(y[i])));
        return peak;
    };
    const double held = peakAt(-4.0), past = peakAt(6.0);
    std::printf("amplifier input limit: output peak %.3f at -4 dBFS, %.3f at +6 dBFS\n", held, past);
    // Held means the same peak, within 1 dB either way, from an output that is there at all: the
    // limit puts it near 1.1, so under half of that is a path that collapsed, which a one-sided
    // "no louder" bound would pass along with silence.
    const double ratioDb = 20.0 * std::log10(past / held);
    check(std::isfinite(held) && std::isfinite(past) && held > 0.5 && std::abs(ratioDb) <= 1.0,
          "an amplifier holds its output past its input limit");
}

// A sample that is not audio (non-finite, or at or above the input ceiling of DuskInputGuard.hpp,
// +60.2 dBFS) is silence for that sample and leaves nothing behind. One finite sample near 1e38,
// at +12 dB input gain, once overflowed the oversampler and left the networks' state NaN behind
// the amplifiers' clamps, which made the output a finite silence: the path played nothing from
// then on, and its own non-finite check never fired. A 1 kHz tone at -20 dBFS with a burst at 1 s
// must play at its level again 1.5 s later (unguarded, 5 of these cases did not: -24 to -37 dB,
// or +637 dB while a 3e38 impulse rang down at Drive 0), and every output sample must be finite.
// Loud input under the ceiling plays, and must not latch either.
void badInputLeavesNothingBehind()
{
    const float nan = std::numeric_limits<float>::quiet_NaN();
    const float inf = std::numeric_limits<float>::infinity();
    struct Case { double rate; float bad; int length; float drive; float inputDb; };
    const Case cases[] = {
        { 48000.0, 1.0e38f, 1, 0.3f, 0.0f },
        { 48000.0, 1.0e38f, 1, 0.3f, 12.0f },
        { 48000.0, 2.0e38f, 8, 0.3f, 0.0f },
        { 48000.0, 5.0e37f, 4, 0.3f, 12.0f },
        { 96000.0, 3.0e38f, 1, 0.0f, 0.0f },
        { 96000.0, 1.0e38f, 1, 0.3f, 12.0f },
        { 44100.0, 2048.0f, 64, 1.0f, 12.0f },
        { 44100.0, 1000.0f, 64, 1.0f, 12.0f },   // under the ceiling: it plays
        { 48000.0, nan, 1, 0.3f, 0.0f },
        { 48000.0, inf, 1, 0.3f, 0.0f },
        { 48000.0, -inf, 8, 0.3f, 12.0f },
    };
    for (const Case& c : cases)
    {
        MultiQTube tube;
        tube.prepare(c.rate, 256, 2);
        MultiQTube::Parameters p;
        p.tubeDrive = c.drive;
        p.inputGain = c.inputDb;
        tube.setParameters(p);
        auto x = tone(1000.0, -20.0, c.rate, 3.0);
        const size_t at = static_cast<size_t>(c.rate) + 100;
        for (int i = 0; i < c.length; ++i)
            x[at + static_cast<size_t>(i)] = c.bad;
        const auto y = render(tube, x);
        bool finite = true;
        for (const float v : y)
            finite = finite && std::isfinite(v);
        auto rmsOver = [&](double fromSeconds, double toSeconds)
        {
            const size_t from = static_cast<size_t>(fromSeconds * c.rate), to = static_cast<size_t>(toSeconds * c.rate);
            double sum = 0.0;
            for (size_t i = from; i < to; ++i)
                sum += static_cast<double>(y[i]) * static_cast<double>(y[i]);
            return std::sqrt(sum / static_cast<double>(to - from));
        };
        const double changeDb = 20.0 * std::log10(rmsOver(2.5, 3.0) / rmsOver(0.5, 1.0));
        const bool ok = finite && std::abs(changeDb) <= 0.1;
        if (! ok)
            std::printf("  %.0f Hz, %g x%d, drive %.1f, input %+.0f dB: level %+.2f dB 1.5 s after, output finite %d\n",
                        c.rate, static_cast<double>(c.bad), c.length, static_cast<double>(c.drive),
                        static_cast<double>(c.inputDb), changeDb, static_cast<int>(finite));
        check(ok, "a sample that is not audio leaves nothing behind");
    }
}

// Low-passed noise for measuring a delay: its correlation peak is broad enough to interpolate.
std::vector<float> delayNoise(double rate)
{
    std::vector<float> x(static_cast<size_t>(rate));
    const double a = std::exp(-2.0 * 3.14159265358979323846 * 2000.0 / rate);
    uint32_t state = 4242u;
    double y1 = 0.0, y2 = 0.0;
    for (auto& v : x)
    {
        state = state * 1664525u + 1013904223u;
        y1 = a * y1 + (1.0 - a) * (static_cast<double>(state >> 8) / 16777216.0 - 0.5);
        y2 = a * y2 + (1.0 - a) * y1;
        v = static_cast<float>(2.0 * y2);
    }
    return x;
}

// Delay of y against x in samples, from the cross-correlation peak over lags 0..400 with a
// parabola through it; infinite at a non-finite sample.
double delayBetween(const std::vector<float>& x, const std::vector<float>& y, double rate)
{
    const int from = static_cast<int>(0.2 * rate), to = static_cast<int>(0.8 * rate);
    if (x.size() < static_cast<size_t>(to) || y.size() < static_cast<size_t>(to + 401))
        return std::numeric_limits<double>::infinity();
    auto corr = [&](int lag)
    {
        double c = 0.0;
        for (int i = from; i < to; ++i)
            c += static_cast<double>(x[static_cast<size_t>(i)]) * static_cast<double>(y[static_cast<size_t>(i + lag)]);
        return c;
    };
    int best = 0;
    double bestC = corr(0);
    for (int lag = 1; lag <= 400; ++lag)
    {
        const double c = corr(lag);
        if (! std::isfinite(c)) return std::numeric_limits<double>::infinity();
        if (c > bestC) { bestC = c; best = lag; }
    }
    if (best == 0 || best == 400) return static_cast<double>(best);
    const double cm = corr(best - 1), cp = corr(best + 1), denom = cm - 2.0 * bestC + cp;
    return best + (denom != 0.0 ? 0.5 * (cm - cp) / denom : 0.0);
}

// The two networks alone at `rate`: no oversampler, no amplifier, no delay.
std::vector<float> networksOnly(const MultiQTube::Parameters& p, double rate, const std::vector<float>& x)
{
    namespace tn = duskaudio::tubenet;
    tn::StateSpace ss;
    tn::Discrete d;
    tn::NetworkFilter eqp, meq;
    if (! tn::buildEqp(MultiQTube::programSettings(p), ss))
        return {};
    tn::design(ss, rate, tn::kEqpAmpGain, tn::kEqpAmpLowPassHz, d);
    eqp.set(d, 0);
    const bool mid = p.midEnabled && tn::buildMeq(MultiQTube::midSettings(p), ss);
    if (mid)
    {
        tn::design(ss, rate, tn::kMeqAmpGain, tn::kMeqAmpLowPassHz, d);
        meq.set(d, 0);
    }
    std::vector<float> y(x.size());
    for (size_t i = 0; i < x.size(); ++i)
    {
        tn::Pair v = eqp.tick(tn::Pair(static_cast<double>(x[i])));
        if (mid)
            v = meq.tick(v);
        y[i] = static_cast<float>(v.lane(0));
    }
    return y;
}

// The delay the Tube path reports (oversamplingDelay) is its own, to the sample. Noise through
// the path lags the same noise through its two networks alone (their own phase, which the
// reference units have as well) by exactly that much, at every rate and Oversampling setting,
// with the mid section in and out. Measured against the input instead, the networks' own phase
// adds about half a sample at 96 kHz with the mid section in, and a whole one at 192 kHz.
void reportedDelayIsThePathsOwn()
{
    double worst = 0.0;
    for (const double rate : { 44100.0, 48000.0, 88200.0, 96000.0, 176400.0, 192000.0 })
        for (int mode = 0; mode < 3; ++mode)
            for (const bool mid : { false, true })
            {
                MultiQTube::Parameters p;
                p.midEnabled = mid;
                p.tubeDrive = 0.0f;   // a linear path: its delay, not its distortion
                MultiQTube tube;
                tube.prepare(rate, 256, 2);
                tube.setOversampling(mode);
                tube.setParameters(p);
                const auto x = delayNoise(rate);
                const double d = delayBetween(networksOnly(p, rate, x), render(tube, x), rate);
                const double err = std::abs(d - tube.oversamplingDelay(mode));
                worst = worstOf(worst, err);
                if (! (err <= 0.1))
                    std::printf("  delay at %.0f Hz, Oversampling %d, mid %s: rendered %.3f, reported %.3f\n",
                                rate, mode, mid ? "in" : "out", d, tube.oversamplingDelay(mode));
            }
    std::printf("reported delay against the rendered one: worst %.3f samples\n", worst);
    check(worst <= 0.1, "the Tube path reports its own delay, to the sample");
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
void inSwitchesIgnoreTheKnobs()
{
    // With a unit's IN switch off, its knobs must not reach the audio: the same render
    // with every knob of that unit at 0 and at 7.
    const double rate = 48000.0;
    auto run = [&](bool programIn, bool midIn, float knob)
    {
        MultiQTube tube;
        tube.prepare(rate, 256, 2);
        MultiQTube::Parameters p;
        p.programIn = programIn; p.midIn = midIn;
        if (! programIn) p.lfBoostGain = p.lfAttenGain = p.hfBoostGain = p.hfAttenGain = knob;
        if (! midIn) p.midLowPeak = p.midDip = p.midHighPeak = knob;
        tube.setParameters(p);
        return render(tube, tone(300.0, -12.0, rate, 0.5));
    };
    struct Case { const char* what; bool programIn, midIn; };
    for (const Case c : { Case { "program IN off: its knobs do nothing", false, true },
                          Case { "mid IN off: its knobs do nothing", true, false } })
    {
        const auto a = run(c.programIn, c.midIn, 0.0f), b = run(c.programIn, c.midIn, 7.0f);
        bool same = a.size() == b.size();
        for (size_t i = 0; same && i < a.size(); ++i) same = a[i] == b[i];
        check(same, c.what);
    }
}

void inSwitchTurnIsCrossfaded()
{
    // A 100 Hz tone with the low boost at 8 and the program IN switched off: the level drops
    // by several dB. The network fades out under the out path over 10 ms, as on a frequency
    // switch; the midrange IN off under a low-mid peak the same way.
    MultiQTube::Parameters p;
    p.tubeDrive = 0.0f;
    p.lfBoostGain = 8.0f; p.lfBoostFreq = 100.0f;
    const double program = curvatureAcross(48000.0, 100.0, -12.0, p, [](MultiQTube::Parameters& q) { q.programIn = false; });
    MultiQTube::Parameters m;
    m.tubeDrive = 0.0f;
    m.midLowPeak = 8.0f; m.midLowFreq = 200.0f;
    const double mid = curvatureAcross(48000.0, 200.0, -12.0, m, [](MultiQTube::Parameters& q) { q.midIn = false; });
    std::printf("IN switch turn: curvature ratio %.2f (program), %.2f (mid)\n", program, mid);
    check(program <= kSwitchTurnCurvatureRatio, "the program IN switch is crossfaded, not stepped");
    check(mid <= kSwitchTurnCurvatureRatio, "the mid IN switch is crossfaded, not stepped");
}

float curveAtRest(const MultiQTube::Parameters& p, double rate)
{
    const float hz = 1000.0f;
    float db = 0.0f;
    MultiQTube::responseDb(p, rate, &hz, 1, &db);
    return db;
}

// Worst difference, 20 Hz to 20 kHz, between what the transferred bands play at `rate` and
// the Tube curve they stand for (both relative to the path at rest).
double transferError(const MultiQTube::Parameters& p, double rate, double* atHz = nullptr)
{
    namespace tt = duskaudio::tubetransfer;
    const tt::Result r = tt::fromTube(p, rate);
    MultiQTube::Parameters rest = p;
    rest.lfBoostGain = rest.lfAttenGain = rest.hfBoostGain = rest.hfAttenGain = 0.0f;
    rest.midLowPeak = rest.midDip = rest.midHighPeak = 0.0f;
    double worst = 0.0;
    for (int i = 0; i < tt::kPoints; ++i)
    {
        const float hz = tt::gridHz(i);
        float a = 0.0f, b = 0.0f;
        MultiQTube::responseDb(p, rate, &hz, 1, &a);
        MultiQTube::responseDb(rest, rate, &hz, 1, &b);
        double err = std::abs(static_cast<double>(tt::realisedDb(r, hz, rate)) - static_cast<double>(a - b));
        if (! std::isfinite(err)) err = std::numeric_limits<double>::infinity();
        if (err > worst) { worst = err; if (atHz) *atHz = hz; }
    }
    return worst;
}

void transferReadsTheNetworks()
{
    // The transferred bands are judged by what the Digital designer plays for them at the
    // host rate, against the Tube curve.
    namespace tt = duskaudio::tubetransfer;
    const double rate = 48000.0;

    MultiQTube::Parameters p;
    p.midEnabled = false;
    p.inputGain = 3.0f; p.outputGain = -1.0f;
    tt::Result r = tt::fromTube(p, rate);
    check(! r.lowShelf.on && ! r.lowDip.on && ! r.highPeak.on && ! r.highShelf.on && ! r.midLow.on
          && ! r.midDip.on && ! r.midHigh.on, "transfer: a path at rest gets no band");
    check(std::abs(r.masterDb - curveAtRest(p, rate)) < 0.01f && r.masterDb > 2.5f,
          "transfer: master carries the level of the path at rest and the trims");

    struct Case { const char* name; MultiQTube::Parameters p; double bound; };
    auto make = [](auto&& set) { MultiQTube::Parameters q; q.midEnabled = false; set(q); return q; };
    const Case cases[] = {
        { "high boost 10 at 10 kHz, default bandwidth", make([](auto& q) { q.hfBoostGain = 10; q.hfBoostFreq = 10000; }), kTransferBoundDb },
        { "high boost 10 at 8 kHz, sharp", make([](auto& q) { q.hfBoostGain = 10; q.hfBoostBandwidth = 0; }), kTransferBoundDb },
        { "high boost 10 at 8 kHz, broad", make([](auto& q) { q.hfBoostGain = 10; q.hfBoostBandwidth = 1; }), kTransferBoundDb },
        { "high boost 5 at 16 kHz", make([](auto& q) { q.hfBoostGain = 5; q.hfBoostFreq = 16000; }), kTransferBoundDb },
        { "high cut 10 at 10 kHz", make([](auto& q) { q.hfAttenGain = 10; }), kTransferBoundDb },
        { "high boost 5 with high cut 5", make([](auto& q) { q.hfBoostGain = 5; q.hfAttenGain = 5; }), kTransferBoundDb },
        { "low boost 10 at 60 Hz", make([](auto& q) { q.lfBoostGain = 10; }), kTransferBoundDb },
        { "low cut 10 at 60 Hz", make([](auto& q) { q.lfAttenGain = 10; }), kTransferBoundDb },
        { "low boost 10 with low cut 10", make([](auto& q) { q.lfBoostGain = 10; q.lfAttenGain = 10; }), kTransferBoundDb },
        { "low cut 10 with low boost 4.35 at 100 Hz", make([](auto& q) { q.lfBoostFreq = 100; q.lfBoostGain = 4.35f; q.lfAttenGain = 10; }), kTransferBoundDb },
        { "mid dip 10 at 1 kHz, high-mid 6 at 3 kHz", make([](auto& q) { q.midEnabled = true; q.midDip = 10; q.midDipFreq = 1000; q.midHighPeak = 6; }), kTransferBoundDb },
        // The one the bands cannot carry: high boost resonating against the high cut.
        { "high boost 10 sharp with high cut 10 at 5 kHz", make([](auto& q) { q.hfBoostGain = 10; q.hfBoostBandwidth = 0; q.hfAttenGain = 10; q.hfAttenFreq = 5000; }), kTransferResonanceBoundDb },
    };
    for (const Case& c : cases)
        for (double sr : { 44100.0, 48000.0, 96000.0 })
        {
            double at = 0.0;
            const double err = transferError(c.p, sr, &at);
            std::printf("transfer %-46s %6.0f Hz: worst %.2f dB at %.0f Hz\n", c.name, sr, err, at);
            check(err <= c.bound, c.name);
        }

    p = MultiQTube::Parameters();
    p.midEnabled = true; p.midDip = 10.0f; p.midDipFreq = 1000.0f; p.midHighPeak = 6.0f; p.midHighFreq = 3000.0f;
    r = tt::fromTube(p, rate);
    check(r.midDip.on && std::abs(r.midDip.hz - 1000.0f) < 60.0f && r.midDip.gainDb < -9.0f, "transfer: mid dip band");
    check(r.midHigh.on && std::abs(r.midHigh.hz - 3000.0f) < 180.0f && r.midHigh.gainDb > 3.0f, "transfer: high-mid band");
    check(! r.midLow.on, "transfer: a mid knob at rest gets no band");
    p.midEnabled = false;
    r = tt::fromTube(p, rate);
    check(! r.midDip.on && ! r.midHigh.on, "transfer: the mid section off gets no bands");
    p = MultiQTube::Parameters(); p.midEnabled = false; p.lfAttenGain = 10.0f;
    check(! tt::fromTube(p, rate).lowDip.on, "transfer: one low control alone leaves no second band");

    // A unit with its IN switch off transfers no band, and the master carries its level.
    p = MultiQTube::Parameters();
    p.lfBoostGain = 8.0f; p.hfBoostGain = 6.0f; p.hfAttenGain = 4.0f; p.midDip = 7.0f; p.midLowPeak = 5.0f;
    p.programIn = false; p.midIn = false;
    r = tt::fromTube(p, rate);
    check(! r.lowShelf.on && ! r.lowDip.on && ! r.highPeak.on && ! r.highShelf.on && ! r.midLow.on
          && ! r.midDip.on && ! r.midHigh.on, "transfer: units with IN off get no band");
    check(std::abs(r.masterDb - curveAtRest(p, rate)) < 0.01f, "transfer: master carries the out path's level");
    for (double sr : { 44100.0, 48000.0, 96000.0 })
    {
        MultiQTube::Parameters q = p;
        q.programIn = true;                      // program in, mid IN off under its knobs
        const double e1 = transferError(q, sr);
        q.programIn = false; q.midIn = true;     // program IN off, mid in
        const double e2 = transferError(q, sr);
        std::printf("transfer with one IN off %6.0f Hz: mid off %.2f dB, program off %.2f dB\n", sr, e1, e2);
        check(e1 <= kTransferBoundDb && e2 <= kTransferBoundDb, "transfer: one unit's IN off");
    }
}

void transferSweeps()
{
    // Ordinary settings in bulk, judged the same way: the two high controls together over
    // every switch pair, the two low controls together, several mid knobs together.
    struct Tally { int count = 0, over = 0; double worst = 0.0; };
    auto report = [](const char* name, double rate, const Tally& t, double bound)
    {
        std::printf("transfer sweep %-22s %6.0f Hz: %4d settings, worst %.2f dB, over %.1f dB: %d\n",
                    name, rate, t.count, t.worst, bound, t.over);
    };
    for (double rate : { 44100.0, 48000.0, 96000.0 })
    {
        Tally high, low, mid;
        auto add = [&](Tally& t, const MultiQTube::Parameters& p)
        {
            const double e = transferError(p, rate);
            ++t.count;
            t.worst = std::max(t.worst, e);
            if (e > kTransferBoundDb) ++t.over;
        };
        for (float boost : { 3.0f, 5.0f, 7.0f })
            for (float bf : MultiQTube::kHfBoostHz)
                for (float bw : { 0.0f, 0.5f, 1.0f })
                    for (float cut : { 3.0f, 5.0f, 7.0f })
                        for (float cf : MultiQTube::kHfAttenHz)
                        {
                            MultiQTube::Parameters p;
                            p.midEnabled = false;
                            p.hfBoostGain = boost; p.hfBoostFreq = bf; p.hfBoostBandwidth = bw;
                            p.hfAttenGain = cut; p.hfAttenFreq = cf;
                            add(high, p);
                        }
        for (float lf : MultiQTube::kLfHz)
            for (float boost : { 0.0f, 3.0f, 5.0f, 7.0f, 10.0f })
                for (float cut : { 0.0f, 3.0f, 5.0f, 7.0f, 10.0f })
                {
                    MultiQTube::Parameters p;
                    p.midEnabled = false;
                    p.lfBoostFreq = lf; p.lfBoostGain = boost; p.lfAttenGain = cut;
                    add(low, p);
                }
        for (float lowPeak : { 0.0f, 4.0f, 7.0f })
            for (float dip : { 0.0f, 4.0f, 7.0f })
                for (float highPeak : { 0.0f, 4.0f, 7.0f })
                    for (float dipHz : { 300.0f, 1000.0f, 2000.0f, 5000.0f })
                    {
                        MultiQTube::Parameters p;
                        p.midLowPeak = lowPeak; p.midDip = dip; p.midHighPeak = highPeak; p.midDipFreq = dipHz;
                        p.midLowFreq = 1000.0f; p.midHighFreq = 1500.0f;   // the two peaks on neighbouring frequencies
                        add(mid, p);
                    }
        // The low pair with the low-mid peak up: the dip has to move to another mid band.
        Tally lowWithMid, corner;
        for (float lf : MultiQTube::kLfHz)
            for (float boost : { 3.0f, 5.5f, 7.0f })
                for (float cut : { 3.0f, 5.4f, 7.0f })
                    for (float lowPeak : { 1.5f, 5.0f })
                    {
                        MultiQTube::Parameters p;
                        p.lfBoostFreq = lf; p.lfBoostGain = boost; p.lfAttenGain = cut;
                        p.midLowPeak = lowPeak; p.midLowFreq = 1000.0f;
                        add(lowWithMid, p);
                    }
        // ... and with all three mid bands in use: it moves to a high band.
        Tally lowWithAllMid;
        for (float lf : MultiQTube::kLfHz)
            for (float boost : { 3.0f, 5.0f, 7.0f })
                for (float cut : { 3.0f, 5.0f, 7.0f })
                {
                    MultiQTube::Parameters p;
                    p.lfBoostFreq = lf; p.lfBoostGain = boost; p.lfAttenGain = cut;
                    p.midLowPeak = 7.0f; p.midDip = 7.0f; p.midHighPeak = 7.0f;
                    p.midLowFreq = 1000.0f; p.midDipFreq = 3000.0f; p.midHighFreq = 5000.0f;
                    add(lowWithAllMid, p);
                }
        report("low pair + all mid", rate, lowWithAllMid, kTransferBoundDb);
        check(lowWithAllMid.over == 0, "transfer sweep: low pair with all three mid bands in use");
        // The resonance corner on every switch pair, against its own bound.
        for (float bf : MultiQTube::kHfBoostHz)
            for (float cf : MultiQTube::kHfAttenHz)
            {
                MultiQTube::Parameters p;
                p.midEnabled = false;
                p.hfBoostGain = 10.0f; p.hfBoostBandwidth = 0.0f; p.hfBoostFreq = bf; p.hfAttenGain = 10.0f; p.hfAttenFreq = cf;
                const double e = transferError(p, rate);
                ++corner.count;
                corner.worst = std::max(corner.worst, e);
                if (e > kTransferCornerSweepBoundDb) ++corner.over;
            }
        report("low pair + low-mid", rate, lowWithMid, kTransferBoundDb);
        report("resonance corner", rate, corner, kTransferCornerSweepBoundDb);
        check(lowWithMid.over == 0, "transfer sweep: low pair with the low-mid peak up");
        check(corner.over == 0, "transfer sweep: resonance corner on every switch pair");
        report("high boost with cut", rate, high, kTransferBoundDb);
        report("low boost with cut", rate, low, kTransferBoundDb);
        report("mid knobs together", rate, mid, kTransferBoundDb);
        check(high.over == 0, "transfer sweep: high boost with cut");
        check(low.over == 0, "transfer sweep: low boost with cut");
        check(mid.over == 0, "transfer sweep: mid knobs together");
    }
}

void checkResponses()
{
    responseRows(48000.0, 21000.0);
    responseRows(96000.0, 21000.0);
    responseRows(44100.0, 21000.0);
    // Use the reference measured at each host rate, capped to its measured band in responseRows.
    responseRows(44100.0, 20000.0, &tubefixture::kTubeResponse44100);
    responseRows(32000.0, 20000.0, &tubefixture::kTubeResponse32000);
}

void checkDynamics()
{
    harmonicRows(48000.0, 0);
    harmonicRows(192000.0, 2);
    driveZeroIsLinear();
    knobJumpIsGlided();
    switchTurnIsCrossfaded();
    driveJumpIsRamped();
    driveZeroLetsFluxRunDown();
    switchOnSharpResonanceDoesNotBurst();
    midOffLeavesThePath();
    inSwitchesIgnoreTheKnobs();
    inSwitchTurnIsCrossfaded();
    fluxDecaysAtDriveZero();
    driveToZeroAfterOverloadDoesNotStep();
    limitHoldsPastTheClamp();
    badInputLeavesNothingBehind();
    reportedDelayIsThePathsOwn();
    transferReadsTheNetworks();
}
} // namespace

int main(int argc, char** argv)
{
    if (!DuskTests::runGroups(argc, argv, {checkResponses, displayIsThePathsResponse, checkDynamics, transferSweeps}))
        return 2;
    std::printf(failures == 0 ? "PASS\n" : "FAILED: %d check(s)\n", failures);
    return failures == 0 ? 0 : 1;
}
