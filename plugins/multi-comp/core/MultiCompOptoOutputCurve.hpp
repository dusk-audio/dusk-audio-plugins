// Copyright (C) 2026 Dusk Audio, GNU GPL v3.0 or later (see repository LICENSE).
// The Opto output stage's transfer (the cells of MultiCompOptoOutputStage.hpp) evaluated one sample at a time or four at
// once. Both forms perform the same IEEE single-precision operations in the same order (separate multiply and add, no
// fusion; the plugin builds with -ffp-contract=off), so a sample's value does not depend on which form computed it.
#pragma once

#include "MultiCompOptoOutputStage.hpp"

#include <array>
#include <cstddef>
#if defined(__aarch64__)
#include <arm_neon.h>
#endif

namespace duskaudio::optocurve
{
inline constexpr float kFirst = static_cast<float>(kOptoOutputFirstCell), kLast = static_cast<float>(kOptoOutputLastCell);

// The output stage's transfer for one sample. NaN fails both comparisons and lands on the first cell, a finite value.
inline float curve(float x) noexcept
{
    const float raw = x * kOptoOutputCellsPerUnit;
    const float position = raw > kFirst ? (raw < kLast ? raw : kLast) : kFirst;
    const int cell = static_cast<int>(position + (position < 0.0f ? -0.5f : 0.5f));
    const float t = position - static_cast<float>(cell);
    const auto& c = kOptoOutputCells[static_cast<size_t>(cell - kOptoOutputFirstCell)];
    return c[0] + t * (c[1] + t * (c[2] + t * c[3]));
}

// curve() for four samples (out[k] = curve(x[k])).
inline void curve4(const float* x, float* out) noexcept
{
#if defined(__aarch64__)
    const float32x4_t raw = vmulq_f32(vld1q_f32(x), vdupq_n_f32(kOptoOutputCellsPerUnit));
    // The numeric maximum sends NaN to the first cell, as curve() does.
    const float32x4_t position = vminq_f32(vmaxnmq_f32(raw, vdupq_n_f32(kFirst)), vdupq_n_f32(kLast));
    const float32x4_t half = vbslq_f32(vcltzq_f32(position), vdupq_n_f32(-0.5f), vdupq_n_f32(0.5f));
    const int32x4_t cell = vcvtq_s32_f32(vaddq_f32(position, half));
    const float32x4_t t = vsubq_f32(position, vcvtq_f32_s32(cell));
    const int32x4_t row = vsubq_s32(cell, vdupq_n_s32(kOptoOutputFirstCell));
    const float32x4_t r0 = vld1q_f32(kOptoOutputCells[static_cast<size_t>(vgetq_lane_s32(row, 0))].data());
    const float32x4_t r1 = vld1q_f32(kOptoOutputCells[static_cast<size_t>(vgetq_lane_s32(row, 1))].data());
    const float32x4_t r2 = vld1q_f32(kOptoOutputCells[static_cast<size_t>(vgetq_lane_s32(row, 2))].data());
    const float32x4_t r3 = vld1q_f32(kOptoOutputCells[static_cast<size_t>(vgetq_lane_s32(row, 3))].data());
    // Transpose: c[j] = {r0[j], r1[j], r2[j], r3[j]}
    const float32x4_t lo01 = vzip1q_f32(r0, r1), hi01 = vzip2q_f32(r0, r1);
    const float32x4_t lo23 = vzip1q_f32(r2, r3), hi23 = vzip2q_f32(r2, r3);
    const float32x4_t c0 = vreinterpretq_f32_f64(vzip1q_f64(vreinterpretq_f64_f32(lo01), vreinterpretq_f64_f32(lo23)));
    const float32x4_t c1 = vreinterpretq_f32_f64(vzip2q_f64(vreinterpretq_f64_f32(lo01), vreinterpretq_f64_f32(lo23)));
    const float32x4_t c2 = vreinterpretq_f32_f64(vzip1q_f64(vreinterpretq_f64_f32(hi01), vreinterpretq_f64_f32(hi23)));
    const float32x4_t c3 = vreinterpretq_f32_f64(vzip2q_f64(vreinterpretq_f64_f32(hi01), vreinterpretq_f64_f32(hi23)));
    float32x4_t y = vaddq_f32(c2, vmulq_f32(t, c3));
    y = vaddq_f32(c1, vmulq_f32(t, y));
    vst1q_f32(out, vaddq_f32(c0, vmulq_f32(t, y)));
#else
    for (int k = 0; k < 4; ++k) out[k] = curve(x[k]);
#endif
}

// The curve as the stage oversampler takes it: one sample, or four.
struct OutputCurve
{
    float operator()(float x) const noexcept { return curve(x); }
    static void four(const float* x, float* out) noexcept { curve4(x, out); }
};
} // namespace duskaudio::optocurve
