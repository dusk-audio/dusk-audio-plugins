// Copyright (C) 2026 Dusk Audio — GNU GPL v3.0 or later (see repository LICENSE).
//
// MultiQTubeAmp.hpp — the amplifier behind each network of the Tube character, both
// channels at once.
//
// The amplifier works per sample and both channels run the same model, so the two channels
// are the two lanes of one value: a NEON register on arm64, a pair of doubles elsewhere
// (which the compiler vectorizes where it can). Every lane operation is the IEEE operation a
// scalar step would perform, so each channel's output is what a one-channel amplifier gives.
//
// The model, with v the level the amplifier works at, in order:
//
//   core    p = one-pole low-pass of v + t (y2 - v), y2 the second stage's output before the
//           bias term (above its corner, about a hertz: integrated, i.e. the flux)
//           x = v G(p + p0) / G(p0), G one of two laws:
//             (1 + fa u^2) / (1 + fb u^2 + fc u^6)
//             1 + (k2 u + k4 u^3) / (1 + (u/qo)^2)^2 + (k3 u^2 + k5 u^4) / (1 + (u/qp)^2)^1.5
//   stage 1 l = x through the first stage's swing limits
//   grid    w = l - b;  above c1 the next grid conducts:  g = w - (1 - s1) ramp(w - c1)
//   valve   s = g + a2 g^2 + a3 g^3 + a5 g^5
//   stage 2 y = s through the second stage's limits, + (1 - r) b'
//   bias    b += kc ramp(w - c1) - kd b,  b' = b through the cathode bypass corner
//   out     one-pole high-pass of y
//
// The core's gain moves with the flux, so the transformer's distortion rises toward low
// frequencies; its odd part makes the second harmonic, a quarter cycle off the valve's. The flux
// leaks at the unit's own low-frequency corner (about a hertz, as each reference unit's response
// and the onset of its distortion measure), so the harmonics it makes sit where the reference's
// do (the third in or against the phase of the fundamental's cube, the second a quarter cycle
// off), and a tone's first cycle leaves an offset that adds second harmonic for about half a
// second. The program unit's flux also takes part of what its stages add (t): the DC its valve's
// curvature rectifies offsets the core, and from about +12 dBFS that turns its second harmonic
// down and over (20 Hz to 200 Hz), as on the reference. The
// program unit's core is the polynomial law: k2 and k3 are its distortion at everyday levels,
// k4 and k5 speed the second and third harmonics up as the core is driven; past qo the second
// falls away and past qp the third grows 1 dB/dB while the low end expands, as the reference's
// do past -6 dBFS at 20 Hz. The midrange unit's is the rational law: where its core runs out
// (fc) the response collapses into pulses, as the reference's does below 100 Hz when driven
// far past full scale. The grid current that bends the conducting side also charges the
// coupling capacitor (b): the stage biases itself back as it is driven, which moves the signal
// toward the second stage's cutoff and leaves a slow swing at the output after an overload;
// the cathode network passes that bias at r of the audio gain. Fitted per unit to the
// reference's steady tones (fundamental and H2..H7 from -18 to +36 dBFS, 20 Hz to 3 kHz) and to
// 1 kHz bursts (the swing they leave, the gain after them). The limits are C1 knees, not
// polynomials: driven into them some of their products fold back, as the reference's do.

#pragma once

#include "MultiQTubeNetwork.hpp"

#include <cmath>
// DUSK_TUBE_AMP_PORTABLE forces the portable pair on arm64 too (to check the two agree).
#if defined(__aarch64__) && ! defined(DUSK_TUBE_AMP_PORTABLE)
#define DUSK_TUBE_AMP_NEON 1
#include <arm_neon.h>
#endif

namespace duskaudio
{
namespace tubeamp
{

// ---- two lanes: the left and right channel
#if defined(DUSK_TUBE_AMP_NEON)
struct Pair
{
    float64x2_t v;
    Pair() noexcept : v(vdupq_n_f64(0.0)) {}
    Pair(double x) noexcept : v(vdupq_n_f64(x)) {}   // NOLINT: both lanes the same value
    Pair(double a, double b) noexcept : v(float64x2_t{ a, b }) {}
    explicit Pair(float64x2_t x) noexcept : v(x) {}
    double lane(int k) const noexcept { return k == 0 ? vgetq_lane_f64(v, 0) : vgetq_lane_f64(v, 1); }
};
inline Pair operator+(Pair a, Pair b) noexcept { return Pair(vaddq_f64(a.v, b.v)); }
inline Pair operator-(Pair a, Pair b) noexcept { return Pair(vsubq_f64(a.v, b.v)); }
inline Pair operator*(Pair a, Pair b) noexcept { return Pair(vmulq_f64(a.v, b.v)); }
inline Pair operator/(Pair a, Pair b) noexcept { return Pair(vdivq_f64(a.v, b.v)); }
inline Pair operator-(Pair a) noexcept { return Pair(vnegq_f64(a.v)); }
// fmax / fmin semantics (a NaN lane loses to a number), as the scalar step's std::fmax / fmin.
inline Pair vmax(Pair a, Pair b) noexcept { return Pair(vmaxnmq_f64(a.v, b.v)); }
inline Pair vmin(Pair a, Pair b) noexcept { return Pair(vminnmq_f64(a.v, b.v)); }
inline Pair vsqrt(Pair a) noexcept { return Pair(vsqrtq_f64(a.v)); }
inline double maxLane(Pair a) noexcept { return vmaxvq_f64(a.v); }
inline double maxAbs(Pair a) noexcept { return vmaxvq_f64(vabsq_f64(a.v)); }
#else
struct Pair
{
    double v[2];
    Pair() noexcept : v{ 0.0, 0.0 } {}
    Pair(double x) noexcept : v{ x, x } {}   // NOLINT: both lanes the same value
    Pair(double a, double b) noexcept : v{ a, b } {}
    double lane(int k) const noexcept { return v[k]; }
};
#define DUSK_TUBE_PAIR_OP(op)                                                                   \
    inline Pair operator op(Pair a, Pair b) noexcept { return Pair(a.v[0] op b.v[0], a.v[1] op b.v[1]); }
DUSK_TUBE_PAIR_OP(+)
DUSK_TUBE_PAIR_OP(-)
DUSK_TUBE_PAIR_OP(*)
DUSK_TUBE_PAIR_OP(/)
#undef DUSK_TUBE_PAIR_OP
inline Pair operator-(Pair a) noexcept { return Pair(-a.v[0], -a.v[1]); }
inline Pair vmax(Pair a, Pair b) noexcept { return Pair(std::fmax(a.v[0], b.v[0]), std::fmax(a.v[1], b.v[1])); }
inline Pair vmin(Pair a, Pair b) noexcept { return Pair(std::fmin(a.v[0], b.v[0]), std::fmin(a.v[1], b.v[1])); }
inline Pair vsqrt(Pair a) noexcept { return Pair(std::sqrt(a.v[0]), std::sqrt(a.v[1])); }
inline double maxLane(Pair a) noexcept { return std::fmax(a.v[0], a.v[1]); }
inline double maxAbs(Pair a) noexcept { return std::fmax(std::fabs(a.v[0]), std::fabs(a.v[1])); }
#endif
inline Pair& operator+=(Pair& a, Pair b) noexcept { return a = a + b; }
inline Pair& operator-=(Pair& a, Pair b) noexcept { return a = a - b; }
inline Pair& operator*=(Pair& a, Pair b) noexcept { return a = a * b; }

// ---- the amplifier, both channels
class Amp
{
public:
    void reset() noexcept
    {
        dc = flux = bias = cathode = Pair(0.0);
        gain = Pair(1.0);
        refresh = 0;
    }

    void configure(double rate, const tubenet::AmpFit& f) noexcept
    {
        const auto pole = [rate](double hz) { return 1.0 - std::exp(-2.0 * tubenet::kPi * hz / rate); };
        fit = f;
        hpCoeff = pole(f.highPassHz);
        fluxCoeff = pole(f.fluxHz);
        fluxTapCoeff = fluxCoeff * f.fluxTap;
        cathodeCoeff = f.cathodeHz > 0.0 ? pole(f.cathodeHz) : 1.0;
        chargeCoeff = 1.0 - std::exp(-f.kc / rate);
        leakCoeff = 1.0 - std::exp(-f.kd / rate);
        polyCore = f.qp > 0.0;
        invQp2 = polyCore ? 1.0 / (f.qp * f.qp) : 0.0;
        invQo2 = polyCore && f.qo > 0.0 ? 1.0 / (f.qo * f.qo) : 0.0;
        // A knee divides by its width; the widths are fixed, so their inverses are taken here.
        invWp = 0.25 / f.wp;
        invWn = 0.25 / f.wn;
        invWs = 0.25 / f.ws;
        invW2p = 0.25 / f.w2p;
        invW2n = 0.25 / f.w2n;
        // A unit whose grid never conducts (no charge, full slope) has no bias to carry.
        grid = f.kc > 0.0 || f.s1 < 1.0;
        // Below where its knees start a limit passes the signal unchanged, so a sample whose
        // lanes are all below that skips the knees (the result is the same to the bit).
        stage1Start = std::fmin(f.tp, f.tn);
        stage2Start = std::fmin(f.t2p, f.t2n);
        coreNorm = 1.0 / coreGain(Pair(f.phi0)).lane(0);
    }

    // Drive scales the level the nonlinearity sees and scales its product back, so the
    // small-signal response does not move. 0 switches the nonlinearity off. The flux and the
    // bias are held at the level the amplifier works at, so they are rescaled with it:
    // otherwise a bias charged at Drive 1 would come back 1/Drive times larger as Drive ramps
    // down, and at 0 they are cleared (nothing the old drive left plays later).
    void setDrive(double scale) noexcept
    {
        const Pair k(drive > 0.0 ? scale / drive : 0.0);
        flux *= k;
        bias *= k;
        cathode *= k;
        drive = scale;
        invDrive = scale > 0.0 ? 1.0 / scale : 0.0;
    }

    Pair process(Pair x) noexcept
    {
        // Fitted to +36 dBFS; past +48 dBFS the level is held, not extrapolated. The flux and
        // the bias follow the signal even with Drive at 0 (they then decay to rest), so what
        // they held is gone by the time Drive comes back up.
        const Pair v = vmin(vmax(x * Pair(drive), Pair(-kLimit)), Pair(kLimit));
        // The core's gain follows the flux as it stood before this sample, refreshed every
        // other sample: the flux (a low-pass at about a hertz) moves slowly enough that the gain
        // it sets moves by a few parts in ten thousand per sample up to +12 dBFS, and the square root
        // and the division stay off the path from this sample's input to its output.
        if ((refresh ^= 1) != 0)
            gain = coreGain(flux + Pair(fit.phi0)) * Pair(coreNorm);
        flux += Pair(fluxCoeff) * (v - flux);
        if (drive > 0.0)
        {
            const auto& f = fit;
            const Pair core = v * gain;
            // Both sides of a limit at once: only one of the two knees is ever past its start.
            Pair l = core;
            if (maxAbs(core) > stage1Start)
                l = core - ramp(core - Pair(f.tp), f.wp, invWp) + ramp(-core - Pair(f.tn), f.wn, invWn);
            Pair w = l, conduct(0.0);
            if (grid)
            {
                cathode += Pair(cathodeCoeff) * (bias - cathode);
                w = l - bias;
                if (maxLane(w) > f.c1)
                    conduct = ramp(w - Pair(f.c1), f.ws, invWs);
            }
            const Pair g = w - Pair(1.0 - f.s1) * conduct;
            const Pair g2 = g * g;
            const Pair s = g + Pair(f.a2) * g2 + Pair(f.a3) * g2 * g + Pair(f.a5) * g2 * g2 * g;
            Pair y = s;
            if (maxAbs(s) > stage2Start)
                y = s - ramp(s - Pair(f.t2p), f.w2p, invW2p) + ramp(-s - Pair(f.t2n), f.w2n, invW2n);
            // The flux also takes fluxTap of what the stages added, DC included (0 for a unit
            // whose core sees only its input: the flux is then what it was).
            flux += Pair(fluxTapCoeff) * (y - v);
            if (grid)
            {
                y += Pair(1.0 - f.r) * cathode;
                bias += Pair(chargeCoeff) * conduct - Pair(leakCoeff) * bias;
            }
            x += (y - v) * Pair(invDrive);
        }
        else if (grid)
        {
            cathode += Pair(cathodeCoeff) * (bias - cathode);
            bias -= Pair(leakCoeff) * bias;
        }
        dc += Pair(hpCoeff) * (x - dc);
        return x - dc;
    }

private:
    Pair coreGain(Pair u) const noexcept
    {
        const auto& f = fit;
        const Pair u2 = u * u;
        if (polyCore)
        {
            // One division: odd / e^2 + even / d^1.5 over their common denominator.
            const Pair d = Pair(1.0) + u2 * Pair(invQp2), e = Pair(1.0) + u2 * Pair(invQo2);
            const Pair e2 = e * e, d3 = d * vsqrt(d);
            return Pair(1.0) + ((Pair(f.k2) * u + Pair(f.k4) * u2 * u) * d3 + (Pair(f.k3) * u2 + Pair(f.k5) * u2 * u2) * e2) / (e2 * d3);
        }
        return (Pair(1.0) + Pair(f.fa) * u2) / (Pair(1.0) + Pair(f.fb) * u2 + Pair(f.fc) * u2 * u2 * u2);
    }

    // 0 below 0, quadratic over [0, 2h], d - h beyond (C1): how far past a threshold.
    static Pair ramp(Pair d, double h, double inv4h) noexcept
    {
        const Pair c = vmin(vmax(d, Pair(0.0)), Pair(2.0 * h));
        return c * c * Pair(inv4h) + vmax(d - Pair(2.0 * h), Pair(0.0));
    }

    static constexpr double kLimit = 256.0;   // +48 dBFS
    tubenet::AmpFit fit {};
    double hpCoeff = 0.0, fluxCoeff = 0.0, fluxTapCoeff = 0.0, cathodeCoeff = 1.0, chargeCoeff = 0.0, leakCoeff = 0.0;
    double invQp2 = 0.0, invQo2 = 0.0, invWp = 0.0, invWn = 0.0, invWs = 0.0, invW2p = 0.0, invW2n = 0.0;
    double coreNorm = 1.0, stage1Start = 0.0, stage2Start = 0.0;
    bool polyCore = false, grid = true;
    double drive = 1.0, invDrive = 1.0;
    Pair dc, flux, bias, cathode, gain { 1.0 };
    int refresh = 0;
};

// ---- the amplifier at twice the path's rate
//
// The midrange amplifier clips hard when driven, and at the path's rate (88.2 kHz and up)
// its harmonics fold back into the audio band well above the reference's (which falls to
// -100 dBc only by its 14th harmonic). So it runs at twice the rate: a linear-phase halfband
// interpolates, the amplifier runs twice, the same halfband decimates. The halfband has 23
// taps (13 non-zero: 0.5 in the middle, six pairs either side), flat within 0.0001 dB to 0.125
// of the doubled rate (24 kHz at 192 kHz) and at least 98.7 dB down from 0.375 (where the
// audio band's images lie, and what would fold into it on the way down). Each filter delays 11
// samples at the doubled rate, the pair kDelay = 11 at the path's rate; its odd phase is the
// middle tap alone, a plain delay.
class Amp2x
{
public:
    static constexpr int kDelay = 11;   // samples at the path's rate

    void reset() noexcept
    {
        amp.reset();
        for (Pair& p : in) p = Pair(0.0);
        for (Pair& p : even) p = Pair(0.0);
        for (Pair& p : odd) p = Pair(0.0);
        pos = 0;
    }

    void configure(double rate, const tubenet::AmpFit& f) noexcept { amp.configure(2.0 * rate, f); }
    void setDrive(double scale) noexcept { amp.setDrive(scale); }

    Pair process(Pair x) noexcept
    {
        // Histories run newest first: in[pos + k] is the input k samples back (k = 0..11),
        // kept twice so a window never wraps.
        pos = (pos + kHistory - 1) % kHistory;
        in[pos] = in[pos + kHistory] = x;
        // Interpolate: the even sample is the halfband's side taps over the last 12 inputs,
        // the odd one the input 5 samples back (the middle tap: 2 x 0.5).
        Pair a(0.0);
        for (int j = 0; j < kSide; ++j)
            a += Pair(2.0 * kSideTaps[j]) * (in[pos + 5 - j] + in[pos + 6 + j]);
        const Pair b = in[pos + 5];
        even[pos] = even[pos + kHistory] = amp.process(a);
        odd[pos] = odd[pos + kHistory] = amp.process(b);
        // Decimate: the middle tap on the odd phase 6 pairs back, the side taps on the even.
        Pair y = Pair(0.5) * odd[pos + 6];
        for (int j = 0; j < kSide; ++j)
            y += Pair(kSideTaps[j]) * (even[pos + 5 - j] + even[pos + 6 + j]);
        return y;
    }

private:
    static constexpr int kSide = 6, kHistory = 12;
    // The side taps at 1, 3, ..., 11 samples from the middle (they sum to 0.25: unity at DC).
    // remez(23, [0, 0.125, 0.375, 0.5], [1, 0]), even offsets forced to 0, the middle to 0.5.
    static constexpr double kSideTaps[kSide] = {
        0.30942332575971537, -0.081984549837328072, 0.030554924308217005,
        -0.010160475621904757, 0.0025138451588347598, -0.00034706976753433219
    };
    Amp amp;
    Pair in[2 * kHistory], even[2 * kHistory], odd[2 * kHistory];
    int pos = 0;
};

} // namespace tubeamp
} // namespace duskaudio
