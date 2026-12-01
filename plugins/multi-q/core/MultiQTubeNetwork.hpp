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
} // namespace detail

// Discrete realisation of a network at `rate`, times an amplifier response.
inline void design(const StateSpace& ss, double rate, double ampGain, double ampLowPassHz, Discrete& out) noexcept
{
    using namespace detail;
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

    // Input FIR: least squares on the relative error against the analog response times
    // the amplifier, over the audio band.
    double R[kFitRows][kFirTaps];
    double t[kFitRows];
    for (int i = 0; i < kFitPoints + kGuardPoints; ++i)
    {
        const double hz = fitHz(i, rate);
        const double w = 2.0 * kPi * hz * T;
        const Cx z { std::cos(w), std::sin(w) };
        const Cx held = resolvent(out.P, out.g, out.c, out.d, n, z);
        const Cx target = analogResponse(ss, hz) * ampResponse(ampGain, ampLowPassHz, hz);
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
