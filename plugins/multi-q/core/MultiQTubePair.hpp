// Copyright (C) 2026 Dusk Audio — GNU GPL v3.0 or later (see repository LICENSE).
//
// MultiQTubePair.hpp — the two channels of the Tube character as the two lanes of one value:
// a NEON register on arm64, a pair of doubles elsewhere.
//
// Both channels run the same networks and amplifiers, so each step works on both lanes at
// once. Every lane operation is the IEEE operation a scalar step performs, so each channel's
// output is what a one-channel step gives. mulAdd is a * b + c fused into one rounding on the
// NEON path; the portable path writes a * b + c, which compilers fuse wherever they fuse the
// scalar expression (clang and GCC do by default on arm64), so the two paths agree there.

#pragma once

#include <cmath>
// DUSK_TUBE_PAIR_PORTABLE forces the portable pair on arm64 too (to check the two agree).
#if defined(__aarch64__) && ! defined(DUSK_TUBE_PAIR_PORTABLE)
#define DUSK_TUBE_PAIR_NEON 1
#include <arm_neon.h>
#endif

namespace duskaudio
{
namespace tubenet
{

#if defined(DUSK_TUBE_PAIR_NEON)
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
inline Pair mulAdd(Pair a, Pair b, Pair c) noexcept { return Pair(vfmaq_f64(c.v, a.v, b.v)); }
// fmax / fmin semantics (a NaN lane loses to a number), as the scalar step's std::fmax / fmin;
// the lane reductions too (vmaxvq_f64 would return the NaN where std::fmax returns the number).
inline Pair vmax(Pair a, Pair b) noexcept { return Pair(vmaxnmq_f64(a.v, b.v)); }
inline Pair vmin(Pair a, Pair b) noexcept { return Pair(vminnmq_f64(a.v, b.v)); }
inline Pair vsqrt(Pair a) noexcept { return Pair(vsqrtq_f64(a.v)); }
inline double maxLane(Pair a) noexcept { return vmaxnmvq_f64(a.v); }
inline double maxAbs(Pair a) noexcept { return vmaxnmvq_f64(vabsq_f64(a.v)); }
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
inline Pair mulAdd(Pair a, Pair b, Pair c) noexcept { return Pair(a.v[0] * b.v[0] + c.v[0], a.v[1] * b.v[1] + c.v[1]); }
inline Pair vmax(Pair a, Pair b) noexcept { return Pair(std::fmax(a.v[0], b.v[0]), std::fmax(a.v[1], b.v[1])); }
inline Pair vmin(Pair a, Pair b) noexcept { return Pair(std::fmin(a.v[0], b.v[0]), std::fmin(a.v[1], b.v[1])); }
inline Pair vsqrt(Pair a) noexcept { return Pair(std::sqrt(a.v[0]), std::sqrt(a.v[1])); }
inline double maxLane(Pair a) noexcept { return std::fmax(a.v[0], a.v[1]); }
inline double maxAbs(Pair a) noexcept { return std::fmax(std::fabs(a.v[0]), std::fabs(a.v[1])); }
#endif
inline Pair& operator+=(Pair& a, Pair b) noexcept { return a = a + b; }
inline Pair& operator-=(Pair& a, Pair b) noexcept { return a = a - b; }
inline Pair& operator*=(Pair& a, Pair b) noexcept { return a = a * b; }

} // namespace tubenet
} // namespace duskaudio
