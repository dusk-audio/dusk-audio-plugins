// Copyright (C) 2026 Dusk Audio — GNU GPL v3.0 or later (see repository LICENSE).
//
// MultiQTubeNetwork.hpp — the two passive networks of the Tube character.
//
// The Tube character is a passive program equalizer (low shelves, a resonant high
// boost with bandwidth, a high shelf cut) followed by a passive midrange equalizer
// (two resonant peaks and a resonant dip), each with a makeup amplifier. Both are
// modelled as the R/L/C networks they are, with component values and pot laws
// fitted to the reference units (MultiQTubeFit.inc). Every interaction between the
// controls then comes from the network itself rather than from per-control filters.
//
// From settings to audio:
//   1. buildEqp / buildMeq   settings -> netlist -> state space  x' = A x + B u, y = C x + D u
//                            (states: capacitor voltages and inductor currents); with a
//                            unit's IN switch off, what that unit plays instead
//   2. design                P = exp(A T): every pole lands exactly where the analog
//                            one is, so nothing is warped toward Nyquist. The input
//                            coupling is the exact response to a piecewise-linear
//                            input (first-order hold), and a 6-tap input FIR, fitted
//                            by least squares, removes what the hold leaves over
//                            the audio band and carries the amplifier's gain and
//                            roll-off (and is held near the analog response above it).
//                            At a host rate of another family than the fit's (44.1 or
//                            32 kHz) the curve is first moved to where the reference
//                            plays it at that rate (Voicing).
//   3. NetworkFilter         x[n+1] = P x[n] + g u[n],  y[n] = c x[n] + d u[n],
//                            both channels at once (one in each lane of a Pair)
//
// Steps 1 and 2 run only when a setting changes, at control rate; coefficients then
// ramp linearly to the new design. Nothing here allocates.

#pragma once

#include "MultiQTubePair.hpp"

#include <algorithm>
#include <cmath>

namespace duskaudio
{
namespace tubenet
{

// The fitted large-signal model of one unit's amplifier; tubeamp::Amp (MultiQTubeAmp.hpp) runs it.
struct AmpFit
{
    double fluxHz;                          // transformer core: corner of the flux one-pole
    double phi0, fa, fb, fc;                // core gain law, rational form (qp = 0)
    double k2, k3, k4, k5, qp, qo;          // core gain law, flux polynomial form (qp > 0)
    double tp, wp, tn, wn;                  // first stage's swing limits (knee start, half-width)
    double c1, s1, ws;                      // next grid's conduction: threshold, slope above, half-width
    double a2, a3, a5;                      // valve curvature
    double t2p, w2p, t2n, w2n;              // second stage's limits
    double kc, kd, r, cathodeHz;            // bias: charge and discharge rates (1/s), slow-gain ratio, bypass corner
    double highPassHz;                      // output coupling
    double fluxTap;                         // share of what the stages add (DC included) the core's flux integrates
};

#include "MultiQTubeFit.inc"

inline constexpr int kMaxStates = 6;
inline constexpr int kMaxMna = 16;    // node voltages plus capacitor currents
inline constexpr int kMaxElements = 24;
inline constexpr int kFirTaps = 6;
inline constexpr int kFitPoints = 24;     // in the audio band
inline constexpr int kGuardPoints = 12;   // from 20 kHz to Nyquist
inline constexpr int kFitRows = 2 * (kFitPoints + kGuardPoints);
inline constexpr double kPi = 3.14159265358979323846;
// A closed rheostat or a wiper at the end of its travel: small against every other
// resistance in the network (its effect on the response is below 0.005 dB) and large
// enough that the state matrix stays well inside what the exponential handles.
inline constexpr double kMinOhms = 0.05;

// ------------------------------------------------------------------ settings

struct EqpSettings
{
    int lfFreq = 2, hfFreq = 3, hfAttenFreq = 1;              // switch positions
    double lfBoost = 0, lfAtten = 0, hfBoost = 0, hfBandwidth = 0, hfAtten = 0; // knobs 0..10
    bool in = true;                                           // IN switch; off plays the out path

    bool operator==(const EqpSettings& o) const noexcept
    {
        return lfFreq == o.lfFreq && hfFreq == o.hfFreq && hfAttenFreq == o.hfAttenFreq
            && lfBoost == o.lfBoost && lfAtten == o.lfAtten && hfBoost == o.hfBoost
            && hfBandwidth == o.hfBandwidth && hfAtten == o.hfAtten && in == o.in;
    }
};

struct MeqSettings
{
    int lowFreq = 2, dipFreq = 3, highFreq = 2;               // switch positions
    double lowPeak = 0, dip = 0, highPeak = 0;                // knobs 0..10
    bool in = true;                                           // IN switch; off plays the network at rest

    bool operator==(const MeqSettings& o) const noexcept
    {
        return lowFreq == o.lowFreq && dipFreq == o.dipFreq && highFreq == o.highFreq
            && lowPeak == o.lowPeak && dip == o.dip && highPeak == o.highPeak && in == o.in;
    }
};

// A pot law, sampled every quarter division, read at any knob position.
inline double readLaw(const double* table, double knob) noexcept
{
    const double pos = std::clamp(knob, 0.0, 10.0) * 4.0;
    const int i = std::min(static_cast<int>(pos), kLawPoints - 2);
    const double t = pos - i;
    return table[i] + (table[i + 1] - table[i]) * t;
}

// ------------------------------------------------------------------ netlist -> state space

struct Element
{
    int a = 0, b = 0;   // node index, kGround or kSource
    char kind = 'R';    // 'R', 'C' or 'L'
    double value = 0.0;
};
inline constexpr int kGround = -1;
inline constexpr int kSource = -2;

struct Netlist
{
    Element el[kMaxElements];
    int count = 0;
    int nodes = 0;

    int node() noexcept { return nodes++; }
    // An element past the end is dropped and marks the netlist bad (toStateSpace refuses it).
    void add(Element e) noexcept { if (count < kMaxElements) el[count++] = e; else overflow = true; }
    void r(int a, int b, double ohms) noexcept { add({ a, b, 'R', std::max(ohms, kMinOhms) }); }
    void c(int a, int b, double farads) noexcept { add({ a, b, 'C', farads }); }
    void l(int a, int b, double henries) noexcept { add({ a, b, 'L', henries }); }
    bool overflow = false;
    // Series R + L + C branch from a to b.
    void rlc(int a, int b, double ohms, double henries, double farads) noexcept
    {
        const int n1 = node(), n2 = node();
        r(a, n1, ohms);
        l(n1, n2, henries);
        c(n2, b, farads);
    }
};

struct StateSpace
{
    int n = 0;
    double A[kMaxStates][kMaxStates] = {};
    double B[kMaxStates] = {};
    double C[kMaxStates] = {};
    double D = 0.0;
};

// Replace every capacitor with a voltage source and every inductor with a current
// source, solve the resistive network that is left for each source in turn (modified
// nodal analysis), and read the state derivatives off the capacitor currents and
// inductor voltages. Returns false if the network is singular.
inline bool toStateSpace(const Netlist& net, int outNode, StateSpace& ss) noexcept
{
    if (net.overflow)
        return false;
    int caps[kMaxStates], inds[kMaxStates];
    int nc = 0, nl = 0;
    for (int i = 0; i < net.count; ++i)
    {
        if (net.el[i].kind != 'C' && net.el[i].kind != 'L')
            continue;
        if (nc + nl >= kMaxStates)
            return false;
        if (net.el[i].kind == 'C') caps[nc++] = i;
        else inds[nl++] = i;
    }
    const int nn = net.nodes, dim = nn + nc, n = nc + nl, cols = 1 + n;
    if (dim > kMaxMna)
        return false;

    double M[kMaxMna][kMaxMna] = {};
    double S[kMaxMna][1 + kMaxStates] = {};
    for (int i = 0; i < net.count; ++i)
    {
        const Element& e = net.el[i];
        if (e.kind != 'R')
            continue;
        const double g = 1.0 / e.value;
        if (e.a >= 0) { M[e.a][e.a] += g; if (e.b >= 0) M[e.a][e.b] -= g; else if (e.b == kSource) S[e.a][0] += g; }
        if (e.b >= 0) { M[e.b][e.b] += g; if (e.a >= 0) M[e.b][e.a] -= g; else if (e.a == kSource) S[e.b][0] += g; }
    }
    for (int j = 0; j < nc; ++j)
    {
        const Element& e = net.el[caps[j]];
        const int row = nn + j;   // unknown: the branch current, a -> b; equation: v_a - v_b = v_cap
        if (e.a >= 0) { M[e.a][row] += 1.0; M[row][e.a] += 1.0; }
        if (e.b >= 0) { M[e.b][row] -= 1.0; M[row][e.b] -= 1.0; }
        if (e.a == kSource) S[row][0] -= 1.0;
        if (e.b == kSource) S[row][0] += 1.0;
        S[row][1 + j] = 1.0;
    }
    for (int j = 0; j < nl; ++j)
    {
        const Element& e = net.el[inds[j]];   // current a -> b
        if (e.a >= 0) S[e.a][1 + nc + j] -= 1.0;
        if (e.b >= 0) S[e.b][1 + nc + j] += 1.0;
    }

    // Gaussian elimination with partial pivoting, all right-hand sides at once.
    for (int k = 0; k < dim; ++k)
    {
        int piv = k;
        for (int i = k + 1; i < dim; ++i)
            if (std::abs(M[i][k]) > std::abs(M[piv][k])) piv = i;
        if (std::abs(M[piv][k]) < 1e-300)
            return false;
        if (piv != k)
        {
            for (int j = 0; j < dim; ++j) std::swap(M[k][j], M[piv][j]);
            for (int j = 0; j < cols; ++j) std::swap(S[k][j], S[piv][j]);
        }
        const double inv = 1.0 / M[k][k];
        for (int i = k + 1; i < dim; ++i)
        {
            const double f = M[i][k] * inv;
            if (f == 0.0) continue;
            for (int j = k + 1; j < dim; ++j) M[i][j] -= f * M[k][j];
            for (int j = 0; j < cols; ++j) S[i][j] -= f * S[k][j];
        }
    }
    for (int k = dim - 1; k >= 0; --k)
    {
        const double inv = 1.0 / M[k][k];
        for (int j = 0; j < cols; ++j)
        {
            double v = S[k][j];
            for (int i = k + 1; i < dim; ++i) v -= M[k][i] * S[i][j];
            S[k][j] = v * inv;
        }
    }

    // S[node][col] is now that node's voltage per unit of source `col` (input, then states).
    auto voltage = [&](int node, int col) noexcept
    {
        if (node >= 0) return S[node][col];
        return (node == kSource && col == 0) ? 1.0 : 0.0;
    };
    ss = StateSpace {};
    ss.n = n;
    for (int j = 0; j < nc; ++j)
    {
        const double inv = 1.0 / net.el[caps[j]].value;   // dv/dt = i / C
        ss.B[j] = S[nn + j][0] * inv;
        for (int c = 0; c < n; ++c) ss.A[j][c] = S[nn + j][1 + c] * inv;
    }
    for (int j = 0; j < nl; ++j)
    {
        const Element& e = net.el[inds[j]];
        const double inv = 1.0 / e.value;                 // di/dt = v / L
        ss.B[nc + j] = (voltage(e.a, 0) - voltage(e.b, 0)) * inv;
        for (int c = 0; c < n; ++c)
            ss.A[nc + j][c] = (voltage(e.a, 1 + c) - voltage(e.b, 1 + c)) * inv;
    }
    ss.D = voltage(outNode, 0);
    for (int c = 0; c < n; ++c) ss.C[c] = voltage(outNode, 1 + c);
    return true;
}

// Program EQ out path, the IN switch off. The unit takes the network out and keeps its
// amplifier in, so it plays one fixed curve whatever its knobs and switches say: a pad
// with a gentle lift toward 10 kHz (with the amplifier, +1.18 dB low and +1.87 dB at
// 10 kHz on the reference).
//
//   src -Rs0- IN -(Rp || Cp)- Y = out,   Y -(Rl || Cl)- ground
inline bool buildEqpOut(StateSpace& ss) noexcept
{
    Netlist n;
    const int in = n.node(), y = n.node();
    n.r(kSource, in, kEqpRs0);
    n.r(in, y, kEqpOutRp);
    n.c(in, y, kEqpOutCp);
    n.r(y, kGround, kEqpOutRl);
    n.c(y, kGround, kEqpOutCl);
    return toStateSpace(n, y, ss);
}

// Program EQ network:
//
//   src -Rs0- IN --[boost pot Rhb: IN..W..X]-- X --(Ra || Ca)-- Y = out
//              |               |                |
//              +-- r, L, C ----+ (to wiper W)   [atten pot R2: X..HW..Z],  HW -Cha- Z
//                                               Y -R1- Z ,  Z -(Rb || Cb)- ground
inline bool buildEqp(const EqpSettings& s, StateSpace& ss) noexcept
{
    if (! s.in)
        return buildEqpOut(ss);
    const int lf = std::clamp(s.lfFreq, 0, 3), hf = std::clamp(s.hfFreq, 0, 6), ha = std::clamp(s.hfAttenFreq, 0, 2);
    const double xb = readLaw(kEqpLawXb, s.hfBoost);
    const double xa = readLaw(kEqpLawXa, s.hfAtten);
    Netlist n;
    const int in = n.node(), w = n.node(), x = n.node(), y = n.node(), hw = n.node(), z = n.node();
    n.r(kSource, in, kEqpRs0);
    n.r(in, w, xb * kEqpRhb);
    n.r(w, x, (1.0 - xb) * kEqpRhb);
    n.rlc(in, w, readLaw(kEqpLawRq, s.hfBandwidth) + kEqpRdc[hf], kEqpL[hf], kEqpC[hf]);
    n.r(x, y, readLaw(kEqpLawRa, s.lfAtten));
    n.c(x, y, kEqpCa[lf]);
    n.r(y, z, kEqpR1);
    n.r(x, hw, (1.0 - xa) * kEqpR2);
    n.r(hw, z, xa * kEqpR2);
    n.c(hw, z, kEqpCha[ha]);
    n.r(z, kGround, readLaw(kEqpLawRb, s.lfBoost));
    n.c(z, kGround, kEqpCb[lf]);
    return toStateSpace(n, y, ss);
}

// Midrange network:
//
//   src --[P1: src..W1..N1]-- N1 --[P2: N1..W2..N2]-- N2 = out
//     |          |             |          |            |
//     +- LC1 ----+             +-- LC2 ---+            Rb
//                              |
//                   [P3: N1..W3..ground],  W3 -LC3- ground
inline bool buildMeq(const MeqSettings& s, StateSpace& ss) noexcept
{
    const int i1 = std::clamp(s.lowFreq, 0, 4), i2 = std::clamp(s.highFreq, 0, 4), i3 = std::clamp(s.dipFreq, 0, 10);
    // With the IN switch off the unit plays this network at rest, whatever its knobs say
    // (measured on the reference: identical to every knob at 0).
    const double x1 = readLaw(kMeqLawX1, s.in ? s.lowPeak : 0.0);
    const double x2 = readLaw(kMeqLawX2, s.in ? s.highPeak : 0.0);
    const double x3 = readLaw(kMeqLawX3, s.in ? s.dip : 0.0);
    Netlist n;
    const int w1 = n.node(), n1 = n.node(), w3 = n.node(), w2 = n.node(), n2 = n.node();
    n.r(kSource, w1, x1 * kMeqP1);
    n.r(w1, n1, (1.0 - x1) * kMeqP1);
    n.rlc(kSource, w1, kMeqR1[i1], kMeqL1[i1], kMeqC1[i1]);
    n.r(n1, w3, (1.0 - x3) * kMeqP3);
    n.r(w3, kGround, x3 * kMeqP3);
    n.rlc(w3, kGround, kMeqR3[i3], kMeqL3[i3], kMeqC3[i3]);
    n.r(n1, w2, x2 * kMeqP2);
    n.r(w2, n2, (1.0 - x2) * kMeqP2);
    n.rlc(n1, w2, kMeqR2[i2], kMeqL2[i2], kMeqC2[i2]);
    n.r(n2, kGround, kMeqRb);
    return toStateSpace(n, n2, ss);
}

// ------------------------------------------------------------------ small complex helpers

struct Cx
{
    double re = 0.0, im = 0.0;
};
inline Cx operator+(Cx a, Cx b) noexcept { return { a.re + b.re, a.im + b.im }; }
inline Cx operator-(Cx a, Cx b) noexcept { return { a.re - b.re, a.im - b.im }; }
inline Cx operator*(Cx a, Cx b) noexcept { return { a.re * b.re - a.im * b.im, a.re * b.im + a.im * b.re }; }
inline Cx operator/(Cx a, Cx b) noexcept
{
    const double d = 1.0 / (b.re * b.re + b.im * b.im);
    return { (a.re * b.re + a.im * b.im) * d, (a.im * b.re - a.re * b.im) * d };
}
inline double norm2(Cx a) noexcept { return a.re * a.re + a.im * a.im; }

// c (lambda I - M)^-1 b + d for an n x n real M.
inline Cx resolvent(const double M[kMaxStates][kMaxStates], const double* b, const double* c, double d, int n, Cx lambda) noexcept
{
    Cx m[kMaxStates][kMaxStates + 1];
    for (int i = 0; i < n; ++i)
    {
        for (int j = 0; j < n; ++j) m[i][j] = { -M[i][j], 0.0 };
        m[i][i] = m[i][i] + lambda;
        m[i][n] = { b[i], 0.0 };
    }
    for (int k = 0; k < n; ++k)
    {
        int piv = k;
        for (int i = k + 1; i < n; ++i)
            if (norm2(m[i][k]) > norm2(m[piv][k])) piv = i;
        if (piv != k)
            for (int j = k; j <= n; ++j) std::swap(m[k][j], m[piv][j]);
        if (norm2(m[k][k]) < 1e-300)
            return { d, 0.0 };
        for (int i = k + 1; i < n; ++i)
        {
            const Cx f = m[i][k] / m[k][k];
            for (int j = k + 1; j <= n; ++j) m[i][j] = m[i][j] - f * m[k][j];
        }
    }
    Cx x[kMaxStates];
    Cx acc { d, 0.0 };
    for (int k = n - 1; k >= 0; --k)
    {
        Cx v = m[k][n];
        for (int i = k + 1; i < n; ++i) v = v - m[k][i] * x[i];
        x[k] = v / m[k][k];
        acc = acc + Cx { c[k], 0.0 } * x[k];
    }
    return acc;
}

// Analog response of a state-space network at hz.
inline Cx analogResponse(const StateSpace& ss, double hz) noexcept
{
    return resolvent(ss.A, ss.B, ss.C, ss.D, ss.n, { 0.0, 2.0 * kPi * hz });
}

// Linear response of a unit's amplifier (makeup gain and one-pole roll-off; its 1 Hz
// high-pass is realised separately, as the DC blocker behind the nonlinearity).
inline Cx ampResponse(double gain, double lowPassHz, double hz) noexcept
{
    return Cx { gain, 0.0 } / Cx { 1.0, hz / lowPassHz };
}

// ------------------------------------------------------------------ discrete design

struct Discrete
{
    double P[kMaxStates][kMaxStates] = {};
    double g[kMaxStates] = {};
    double c[kMaxStates] = {};
    double d = 0.0;
    double fir[kFirTaps] = {};
};

namespace detail
{
inline constexpr int kAug = kMaxStates + 2;

// exp(M) for an m x m matrix: scale to a small norm, Taylor series, square back.
inline void expm(double M[kAug][kAug], int m) noexcept
{
    double norm = 0.0;
    for (int j = 0; j < m; ++j)
    {
        double col = 0.0;
        for (int i = 0; i < m; ++i) col += std::abs(M[i][j]);
        norm = std::max(norm, col);
    }
    int squarings = 0;
    if (norm > 0.25)
        squarings = std::min(60, static_cast<int>(std::ceil(std::log2(norm / 0.25))));
    const double scale = std::ldexp(1.0, -squarings);
    double X[kAug][kAug], term[kAug][kAug], sum[kAug][kAug], tmp[kAug][kAug];
    for (int i = 0; i < m; ++i)
        for (int j = 0; j < m; ++j)
        {
            X[i][j] = M[i][j] * scale;
            term[i][j] = sum[i][j] = (i == j) ? 1.0 : 0.0;
        }
    for (int k = 1; k <= 12; ++k)
    {
        const double inv = 1.0 / k;
        for (int i = 0; i < m; ++i)
            for (int j = 0; j < m; ++j)
            {
                double v = 0.0;
                for (int q = 0; q < m; ++q) v += term[i][q] * X[q][j];
                tmp[i][j] = v * inv;
            }
        for (int i = 0; i < m; ++i)
            for (int j = 0; j < m; ++j)
            {
                term[i][j] = tmp[i][j];
                sum[i][j] += tmp[i][j];
            }
    }
    for (int s = 0; s < squarings; ++s)
    {
        for (int i = 0; i < m; ++i)
            for (int j = 0; j < m; ++j)
            {
                double v = 0.0;
                for (int q = 0; q < m; ++q) v += sum[i][q] * sum[q][j];
                tmp[i][j] = v;
            }
        for (int i = 0; i < m; ++i)
            for (int j = 0; j < m; ++j) sum[i][j] = tmp[i][j];
    }
    for (int i = 0; i < m; ++i)
        for (int j = 0; j < m; ++j) M[i][j] = sum[i][j];
}

// Least squares min |R x - t| for a rows x kFirTaps real system (Householder QR, in place).
inline void leastSquares(double R[kFitRows][kFirTaps], double t[kFitRows], int rows, double x[kFirTaps]) noexcept
{
    for (int k = 0; k < kFirTaps; ++k)
    {
        double norm = 0.0;
        for (int i = k; i < rows; ++i) norm += R[i][k] * R[i][k];
        norm = std::sqrt(norm);
        if (norm == 0.0)
            continue;
        const double alpha = R[k][k] > 0.0 ? -norm : norm;
        const double v0 = R[k][k] - alpha;
        double vnorm2 = v0 * v0;
        for (int i = k + 1; i < rows; ++i) vnorm2 += R[i][k] * R[i][k];
        if (vnorm2 == 0.0)
            continue;
        const double beta = 2.0 / vnorm2;
        auto reflect = [&](auto&& get, auto&& set) noexcept
        {
            double dot = v0 * get(k);
            for (int i = k + 1; i < rows; ++i) dot += R[i][k] * get(i);
            dot *= beta;
            set(k, get(k) - dot * v0);
            for (int i = k + 1; i < rows; ++i) set(i, get(i) - dot * R[i][k]);
        };
        for (int j = k + 1; j < kFirTaps; ++j)
            reflect([&](int i) noexcept { return R[i][j]; }, [&](int i, double v) noexcept { R[i][j] = v; });
        reflect([&](int i) noexcept { return t[i]; }, [&](int i, double v) noexcept { t[i] = v; });
        R[k][k] = alpha;   // the vector below the diagonal stays in place; only the diagonal is needed
    }
    for (int k = kFirTaps - 1; k >= 0; --k)
    {
        double v = t[k];
        for (int j = k + 1; j < kFirTaps; ++j) v -= R[k][j] * x[j];
        x[k] = R[k][k] != 0.0 ? v / R[k][k] : 0.0;
    }
}

// Frequencies the input FIR is fitted on. In the audio band: sparse where the hold is
// already exact, every kilohertz where it is not. Above it, kGuardPoints more up to
// Nyquist at a small weight: without them nothing holds the taps there, and at high
// rates (where six taps span little of the band) they grow until the filter boosts
// the ultrasonic range by tens of dB.
inline constexpr double kGuardWeight = 0.02;
inline double fitHz(int i, double rate) noexcept
{
    static constexpr double low[6] = { 30.0, 100.0, 300.0, 700.0, 1500.0, 2200.0 };
    if (i < 6) return low[i];
    if (i < kFitPoints) return 3000.0 + 1000.0 * (i - 6);
    return 20000.0 * std::pow(0.5 * rate / 20000.0, (i - kFitPoints + 1) / static_cast<double>(kGuardPoints));
}

// P, g, c and d of a network at `rate`: exact pole mapping, first-order hold.
inline void realise(const StateSpace& ss, double rate, Discrete& out) noexcept
{
    const int n = ss.n;
    const double T = 1.0 / rate;

    // One exponential of [[A T, B T, 0], [0, 0, 1], [0, 0, 0]] gives P and both input
    // integrals of a piecewise-linear input (Van Loan), without inverting A:
    //   x[n+1] = P x[n] + (g1 - g2) u[n] + g2 u[n+1]
    double aug[kAug][kAug] = {};
    for (int i = 0; i < n; ++i)
    {
        for (int j = 0; j < n; ++j) aug[i][j] = ss.A[i][j] * T;
        aug[i][n] = ss.B[i] * T;
    }
    aug[n][n + 1] = 1.0;
    expm(aug, n + 2);

    out = Discrete {};
    double gNext[kMaxStates] = {};
    for (int i = 0; i < n; ++i)
    {
        for (int j = 0; j < n; ++j) out.P[i][j] = aug[i][j];
        gNext[i] = aug[i][n + 1];
    }
    // Move the u[n+1] term into the state (xs = x - gNext u), which leaves the standard form.
    out.d = ss.D;
    for (int i = 0; i < n; ++i)
    {
        double v = aug[i][n] - gNext[i];
        for (int j = 0; j < n; ++j) v += out.P[i][j] * gNext[j];
        out.g[i] = v;
        out.c[i] = ss.C[i];
        out.d += ss.C[i] * gNext[i];
    }
}

// Input FIR of a realised network (n states): least squares on the relative error against
// goal(hz), the curve it is to play (the analog response times the amplifier), over the
// audio band.
template <class Goal>
inline void fitInputFir(int n, double rate, Goal&& goal, Discrete& out) noexcept
{
    const double T = 1.0 / rate;
    double R[kFitRows][kFirTaps];
    double t[kFitRows];
    for (int i = 0; i < kFitPoints + kGuardPoints; ++i)
    {
        const double hz = fitHz(i, rate);
        const double w = 2.0 * kPi * hz * T;
        const Cx z { std::cos(w), std::sin(w) };
        const Cx held = resolvent(out.P, out.g, out.c, out.d, n, z);
        const Cx target = goal(hz);
        const double weight = (i < kFitPoints ? 1.0 : kGuardWeight) / std::sqrt(std::max(norm2(target), 1e-300));
        const Cx zinv { z.re, -z.im };
        Cx basis { held.re * weight, held.im * weight };
        for (int k = 0; k < kFirTaps; ++k)
        {
            R[2 * i][k] = basis.re;
            R[2 * i + 1][k] = basis.im;
            basis = basis * zinv;
        }
        t[2 * i] = target.re * weight;
        t[2 * i + 1] = target.im * weight;
    }
    leastSquares(R, t, kFitRows, out.fir);
}

// M X = Y for n x n M and n x cols Y, in place (Y becomes X): Gaussian elimination with
// partial pivoting. False if M is singular or the result is not finite.
inline bool solve(double M[kMaxStates][kMaxStates], double Y[kMaxStates][kMaxStates], int n, int cols) noexcept
{
    for (int k = 0; k < n; ++k)
    {
        int piv = k;
        for (int i = k + 1; i < n; ++i)
            if (std::abs(M[i][k]) > std::abs(M[piv][k])) piv = i;
        if (std::abs(M[piv][k]) < 1e-300)
            return false;
        if (piv != k)
        {
            for (int j = 0; j < n; ++j) std::swap(M[k][j], M[piv][j]);
            for (int j = 0; j < cols; ++j) std::swap(Y[k][j], Y[piv][j]);
        }
        for (int i = k + 1; i < n; ++i)
        {
            const double f = M[i][k] / M[k][k];
            if (f == 0.0) continue;
            for (int j = k + 1; j < n; ++j) M[i][j] -= f * M[k][j];
            for (int j = 0; j < cols; ++j) Y[i][j] -= f * Y[k][j];
        }
    }
    for (int k = n - 1; k >= 0; --k)
        for (int j = 0; j < cols; ++j)
        {
            double v = Y[k][j];
            for (int i = k + 1; i < n; ++i) v -= M[k][i] * Y[i][j];
            Y[k][j] = v / M[k][k];
            if (! std::isfinite(Y[k][j]))
                return false;
        }
    return true;
}
} // namespace detail

// Discrete realisation of a network at `rate`, times an amplifier response.
inline void design(const StateSpace& ss, double rate, double ampGain, double ampLowPassHz, Discrete& out) noexcept
{
    detail::realise(ss, rate, out);
    detail::fitInputFir(ss.n, rate, [&](double hz) noexcept
    {
        return analogResponse(ss, hz) * ampResponse(ampGain, ampLowPassHz, hz);
    }, out);
}

// ------------------------------------------------------------------ host-rate family
//
// The reference plays each unit's network as a bilinear-transform design at four times a
// base rate would (measured, the tools harness's fit_family.py): the base is the host rate
// at 32, 44.1 and 48 kHz and half or a quarter of it at 88.2/96 and 176.4/192 kHz, so a unit
// plays one curve at every rate of a family (88.2 and 176.4 kHz play the 44.1 kHz curve, 96
// and 192 kHz the 48 kHz one, to 0.005 dB up to 18 kHz) and, toward the top of the band, a
// slightly different one in each.
// The fit is the 48 kHz family's. At a host rate of the 44.1 or the 32 kHz family the
// networks are played as the reference plays them there:
//   - each curve is read at warpHz(f): where the bilinear transform at 4 x 48 kHz puts what
//     the one at 4 x base puts at f (0.66 % above f at 20 kHz in the 44.1 kHz family);
//   - the program unit with its IN switch in also falls by kEqpDroopDb (f / 2 base)^2, less
//     what it falls at 48 kHz: a stage of the reference whose response follows the rate;
//   - the program unit's out path (IN off) moves whole, f -> f x 48 kHz / base: on the
//     reference a filter whose coefficients do not follow the rate.
// Against the reference at each rate (283 settings, below 20 kHz and 0.45 of the rate), the
// median worst error goes from 0.21 to 0.06 dB at 32 kHz (max 0.87 -> 0.43), 0.13 -> 0.09 at
// 44.1 kHz and 0.15 -> 0.10 at 88.2 kHz. Not followed: the band edge the reference has at a
// 44.1 kHz host rate, steeper than the input FIR can carry (0.14 dB down at 20 kHz, 3.3 dB at
// 21 kHz; at 88.2 kHz it lies above the band).
inline constexpr double kFitBaseHz = 48000.0;
inline constexpr double kNetworkRateMultiple = 4.0;
inline constexpr double kEqpDroopDb = 7.674;

// What a unit plays at a host rate, against the fit (all zero / one: the fit as it is).
struct Voicing
{
    double networkRate = 0.0;     // the reference's bilinear rate at this host rate (0: the fit's)
    double droopDbPerHz2 = 0.0;   // the program unit's extra droop: dB per Hz squared
    double scale = 1.0;           // the out path: the whole curve read at f x scale

    bool asFitted() const noexcept { return networkRate == 0.0 && droopDbPerHz2 == 0.0 && scale == 1.0; }
};

enum class Unit { program, programOut, midrange };

// The reference's base rate at a host rate: the host rate halved down to 48 kHz or below.
inline double familyBase(double hostRate) noexcept
{
    double base = hostRate;
    while (base > kFitBaseHz * 1.0001)
        base *= 0.5;
    return base;
}

// The families measured on the reference are 44.1 kHz (44.1, 88.2 and 176.4) and 32 kHz; every
// other host rate (the fit's own family, and rates the reference was not measured at) plays
// the fit as it is, and so does a rate that is not a rate (zero, negative, not finite).
inline Voicing voicingFor(double hostRate, Unit unit) noexcept
{
    Voicing v;
    if (! (hostRate > 0.0) || ! std::isfinite(hostRate))
        return v;
    const double base = familyBase(hostRate);
    if (std::abs(base - 44100.0) > 0.5 && std::abs(base - 32000.0) > 0.5)
        return v;
    if (unit == Unit::programOut)
    {
        v.scale = kFitBaseHz / base;
        return v;
    }
    v.networkRate = kNetworkRateMultiple * base;
    if (unit == Unit::program)
        v.droopDbPerHz2 = kEqpDroopDb * (1.0 / (4.0 * base * base) - 1.0 / (4.0 * kFitBaseHz * kFitBaseHz));
    return v;
}

// Where the fit's curve is read for f at a host rate whose network rate is `networkRate`; f
// itself from 0.45 of that rate up, past any band the reference passes.
inline double warpHz(double hz, double networkRate) noexcept
{
    const double fitRate = kNetworkRateMultiple * kFitBaseHz;
    if (hz >= 0.45 * networkRate)
        return hz;
    return fitRate / kPi * std::atan(networkRate / fitRate * std::tan(kPi * hz / networkRate));
}

// The same warp on the state space, so the realisation has the moved resonances and notches
// before the input FIR trims what is left. To third order the warp is s -> s - k s^3 with
// k = (1 / networkRate^2 - 1 / fitRate^2) / 12: a pole lambda moves to lambda + k lambda^3
// and its residue scales by 1 + 3 k lambda^2. Both are taken as rational functions of A,
// the poles as A (I + 2X)(I + X)^-1 and the output as C (I + 6X)(I + 3X)^-1 with X = k A^2:
// the same to first order, and a fast pole (a rheostat at the end of its travel, megahertz)
// is doubled, its residue with it, where the cubic would throw it about. D then keeps the
// gain at DC. False, with the state space as it was, if a solve fails.
inline bool warpStates(StateSpace& ss, double k) noexcept
{
    using detail::solve;
    const int n = ss.n;
    double A2[kMaxStates][kMaxStates] = {}, A3[kMaxStates][kMaxStates] = {};
    for (int i = 0; i < n; ++i)
        for (int j = 0; j < n; ++j)
            for (int q = 0; q < n; ++q) A2[i][j] += ss.A[i][q] * ss.A[q][j];
    for (int i = 0; i < n; ++i)
        for (int j = 0; j < n; ++j)
            for (int q = 0; q < n; ++q) A3[i][j] += ss.A[i][q] * A2[q][j];

    // (I + X) Aw = A + 2 k A^3 (all of them functions of A, so the order does not matter).
    double M[kMaxStates][kMaxStates], Aw[kMaxStates][kMaxStates];
    for (int i = 0; i < n; ++i)
        for (int j = 0; j < n; ++j)
        {
            M[i][j] = (i == j ? 1.0 : 0.0) + k * A2[i][j];
            Aw[i][j] = ss.A[i][j] + 2.0 * k * A3[i][j];
        }
    if (! solve(M, Aw, n, n))
        return false;

    // c (I + 3X) = C (I + 6X), as (I + 3X)^T c^T = (I + 6X)^T C^T.
    double c[kMaxStates][kMaxStates] = {};
    for (int i = 0; i < n; ++i)
    {
        double v = ss.C[i];
        for (int j = 0; j < n; ++j)
        {
            M[i][j] = (i == j ? 1.0 : 0.0) + 3.0 * k * A2[j][i];
            v += 6.0 * k * A2[j][i] * ss.C[j];
        }
        c[i][0] = v;
    }
    if (! solve(M, c, n, 1))
        return false;

    // DC gain D - C A^-1 B, kept: D' = D - C A^-1 B + c Aw^-1 B.
    double y[kMaxStates][kMaxStates] = {}, yw[kMaxStates][kMaxStates] = {}, Awc[kMaxStates][kMaxStates];
    for (int i = 0; i < n; ++i)
    {
        y[i][0] = yw[i][0] = ss.B[i];
        for (int j = 0; j < n; ++j) { M[i][j] = ss.A[i][j]; Awc[i][j] = Aw[i][j]; }
    }
    if (! solve(M, y, n, 1) || ! solve(Awc, yw, n, 1))
        return false;
    double d = ss.D;
    for (int i = 0; i < n; ++i) d += c[i][0] * yw[i][0] - ss.C[i] * y[i][0];
    if (! std::isfinite(d))
        return false;

    for (int i = 0; i < n; ++i)
    {
        for (int j = 0; j < n; ++j) ss.A[i][j] = Aw[i][j];
        ss.C[i] = c[i][0];
    }
    ss.D = d;
    return true;
}

// A network times an amplifier response at hz, as the reference plays it at the host rate
// `voicing` was made for: the curve design() fits its input FIR to, and the one a display
// of the path draws.
inline Cx voicedResponse(const StateSpace& ss, double ampGain, double ampLowPassHz,
                         const Voicing& voicing, double hz) noexcept
{
    const double f = voicing.networkRate > 0.0 ? warpHz(hz, voicing.networkRate) : hz * voicing.scale;
    Cx response = analogResponse(ss, f) * ampResponse(ampGain, ampLowPassHz, f);
    if (voicing.droopDbPerHz2 != 0.0)
        response = response * Cx { std::pow(10.0, -voicing.droopDbPerHz2 * hz * hz / 20.0), 0.0 };
    return response;
}

// Discrete realisation of a network at `rate`, times an amplifier response, as the reference
// plays it at the host rate `voicing` was made for.
inline void design(const StateSpace& ss, double rate, double ampGain, double ampLowPassHz,
                   const Voicing& voicing, Discrete& out) noexcept
{
    if (voicing.asFitted())
    {
        design(ss, rate, ampGain, ampLowPassHz, out);
        return;
    }
    StateSpace played = ss;
    if (voicing.scale != 1.0)
    {
        // H(j w scale) = C (j w I - A / scale)^-1 (B / scale) + D: exact.
        const double inv = 1.0 / voicing.scale;
        for (int i = 0; i < ss.n; ++i)
        {
            for (int j = 0; j < ss.n; ++j) played.A[i][j] *= inv;
            played.B[i] *= inv;
        }
    }
    if (voicing.networkRate > 0.0)
    {
        const double fitRate = kNetworkRateMultiple * kFitBaseHz;
        const double k = (1.0 / (voicing.networkRate * voicing.networkRate) - 1.0 / (fitRate * fitRate)) / 12.0;
        warpStates(played, k);   // if it fails, the input FIR carries the warp alone
    }
    detail::realise(played, rate, out);
    detail::fitInputFir(ss.n, rate, [&](double hz) noexcept
    {
        return voicedResponse(ss, ampGain, ampLowPassHz, voicing, hz);
    }, out);
}

// ------------------------------------------------------------------ realtime filter

// One network on up to two channels that share coefficients. Coefficients ramp
// linearly to a new design over a given number of samples. Ramp only between
// designs that are close (a knob gliding): the blend of two stable matrices that are
// far apart, such as two positions of a frequency switch on a sharp resonance, need
// not be stable. For those the caller sets the new design without a ramp and crossfades
// the outputs of the old and the new filter instead.
class NetworkFilter
{
public:
    void reset() noexcept
    {
        for (Pair& v : state) v = Pair(0.0);
        for (Pair& v : history) v = Pair(0.0);
        rampLeft = 0;
    }

    void set(const Discrete& target, int rampSamples) noexcept
    {
        if (rampSamples <= 0)
        {
            cur = target;
            rampLeft = 0;
            return;
        }
        const double inv = 1.0 / rampSamples;
        for (int i = 0; i < kMaxStates; ++i)
        {
            for (int j = 0; j < kMaxStates; ++j) step.P[i][j] = (target.P[i][j] - cur.P[i][j]) * inv;
            step.g[i] = (target.g[i] - cur.g[i]) * inv;
            step.c[i] = (target.c[i] - cur.c[i]) * inv;
        }
        step.d = (target.d - cur.d) * inv;
        for (int k = 0; k < kFirTaps; ++k) step.fir[k] = (target.fir[k] - cur.fir[k]) * inv;
        goal = target;
        rampLeft = rampSamples;
    }

    // Call once per sample frame, before tick().
    inline void advance() noexcept
    {
        if (rampLeft <= 0)
            return;
        if (--rampLeft == 0)
        {
            cur = goal;   // land exactly on the design
            return;
        }
        for (int i = 0; i < kMaxStates; ++i)
        {
            for (int j = 0; j < kMaxStates; ++j) cur.P[i][j] += step.P[i][j];
            cur.g[i] += step.g[i];
            cur.c[i] += step.c[i];
        }
        cur.d += step.d;
        for (int k = 0; k < kFirTaps; ++k) cur.fir[k] += step.fir[k];
    }

    // Both channels, one in each lane. Per lane these are the operations of a one-channel
    // step in the same order (each multiply-accumulate a mulAdd, formed as the scalar
    // a * b + c is), so a lane gives what that step gives.
    inline Pair tick(Pair in) noexcept
    {
        for (int k = kFirTaps - 1; k > 0; --k) history[k] = history[k - 1];
        history[0] = in;
        Pair u(0.0);
        for (int k = 0; k < kFirTaps; ++k) u = mulAdd(Pair(cur.fir[k]), history[k], u);

        Pair y = Pair(cur.d) * u;
        Pair next[kMaxStates];
        for (int i = 0; i < kMaxStates; ++i)
        {
            y = mulAdd(Pair(cur.c[i]), state[i], y);
            Pair v = Pair(cur.g[i]) * u;
            for (int j = 0; j < kMaxStates; ++j) v = mulAdd(Pair(cur.P[i][j]), state[j], v);
            next[i] = v;
        }
        for (int i = 0; i < kMaxStates; ++i) state[i] = next[i];
        return y;
    }

private:
    Discrete cur, step, goal;
    int rampLeft = 0;
    Pair state[kMaxStates];
    Pair history[kFirTaps];
};

} // namespace tubenet
} // namespace duskaudio
