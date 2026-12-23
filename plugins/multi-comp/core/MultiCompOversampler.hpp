// Copyright (C) 2026 Dusk Audio, GNU GPL v3.0 or later (see repository LICENSE).
// Polyphase form of DuskOversampler's halfband 2x / 4x oversampler for Multi-Comp 2.
//
// Same tap sets, latency and history semantics as OversamplerT (the 2x stage is
// the 127-tap wide set or the 47-tap classic set, the 4x inner stage the 15-tap
// set), and the same arithmetic: every output is OversamplerT's, bit for bit
// (the plugin builds with -ffp-contract=off), except across a factor change that
// steps a stage again after it idled: setFactor() restarts it from rest, where
// OversamplerT keeps its old history. What differs otherwise is the work:
//   - zero-stuffing is implicit. Each stage keeps the dense histories it reads
//     (host-rate inputs going up; the two phase streams coming down), so the
//     zero slots are never read. The terms they contributed to
//     HalfbandFIR::out()'s running sum were +0 or -0 and never changed it;
//   - over a block, four consecutive outputs run in the lanes of one register,
//     each lane performing out()'s running sum in its order.
#pragma once

#include "../../shared-daf/dsp/DuskOversampler.hpp"

#include <algorithm>
#include <array>
#include <cstring>
#if defined(__aarch64__)
#include <arm_neon.h>
#include <type_traits>
#endif

namespace duskaudio
{
// A mirrored ring keeps the FIR window contiguous across wraparound.
// Block and sample paths share one chronological window. The scalar
// path reads symmetric tap pairs outwards from its centre.
template <int NSide>
class HalfbandHistory
{
public:
    static constexpr int kSpan = 2 * NSide;
    static constexpr int kRing = kSpan <= 8 ? 8 : kSpan <= 16 ? 16 : kSpan <= 32 ? 32 : kSpan <= 64 ? 64 : 128;
    static_assert(kSpan <= kRing, "halfband history too short");

    void reset() noexcept { forward.fill(0.0f); write = 0; }
    void push(float x) noexcept
    {
        write = (write + 1) & (kRing - 1);
        forward[static_cast<size_t>(write)] = x;
        forward[static_cast<size_t>(write + kRing)] = x;
    }
    // The final window in block scratch includes any older samples
    // still needed for a short block. End it at the wrap so the next
    // kRing pushes replace both copies before the read wraps again.
    void setWindow(const float* oldest) noexcept
    {
        std::copy_n(oldest, kSpan, forward.data() + (kRing + 1 - kSpan));
        write = 0;
    }
    const float* window() const noexcept { return forward.data() + (write + kRing + 1 - kSpan); }
    const float* nearHalf() const noexcept { return window() + NSide; }
    // The sample `age` pushes back (0 = newest), age < kSpan.
    float at(int age) const noexcept { return forward[static_cast<size_t>(write + kRing - age)]; }

private:
    std::array<float, 2 * kRing> forward{};
    int write = 0;
};

// HalfbandFIR::out()'s running sum over a dense stream x (x[k] = the sample k back):
//   start, then + taps[i] * (x[NSide - 1 - i] + x[NSide + i]) for i = 0 .. NSide - 1,
// the pair at distances (2i + 1) / 2 either side of the centre. start is the centre
// term: 0.5 x the centre sample, or +0 where the centre is a stuffed zero.
// centre[i] = x[NSide - 1 - i] and centre[-1 - i] = x[NSide + i].
template <int NSide>
inline float halfbandSum(float start, const float* centre, const float* taps) noexcept
{
    float acc = start;
    for (int i = 0; i < NSide; ++i) acc += taps[i] * (centre[i] + centre[-1 - i]);
    return acc;
}

// halfbandSum() for n consecutive outputs of a linear stream: output k's
// centre start[k], near half at line + NSide + 1 + k (upward) and far half at
// line + NSide + k (downward), i.e. sample k is line[2 NSide + k]. Four outputs
// share each instruction, each in its own lane, in halfbandSum()'s order.
// The plain FIR leaves a gap for its centre tap. Interpolation starts
// from zero and writes both phases directly. Decimation starts with
// half of the even phase. Neither needs a block of temporary sums.
enum class HalfbandOperation { Filter, Interpolate, Decimate };
template <int NSide, HalfbandOperation Op = HalfbandOperation::Filter>
inline void halfbandSums(const float* start, const float* line, int n, const float* taps, float* out) noexcept
{
    constexpr int Gap = Op == HalfbandOperation::Filter ? 1 : 0;
    int k = 0;
#if defined(__aarch64__)
    // Run up to four independent sums per tap. Each output keeps the
    // scalar accumulation order, including the short block tail.
    const auto groups = [&](auto width) noexcept {
        constexpr int count = decltype(width)::value;
        for (; k + 4 * count <= n; k += 4 * count)
        {
            float32x4_t sum[count];
            for (int g = 0; g < count; ++g)
            {
                if constexpr (Op == HalfbandOperation::Interpolate)
                    sum[g] = vdupq_n_f32(0.0f);
                else if constexpr (Op == HalfbandOperation::Decimate)
                    sum[g] = vmulq_n_f32(vld1q_f32(start + k + 4 * g), 0.5f);
                else
                    sum[g] = vld1q_f32(start + k + 4 * g);
            }
            for (int i = 0; i < NSide; ++i)
            {
                const float32x4_t tap = vdupq_n_f32(taps[i]);
                const float* nearSamples = line + NSide + 1 + k + i;
                const float* farSamples = line + NSide - Gap + k - i;
                for (int g = 0; g < count; ++g)
                {
                    const auto pair = vaddq_f32(vld1q_f32(nearSamples + 4 * g), vld1q_f32(farSamples + 4 * g));
                    sum[g] = vaddq_f32(sum[g], vmulq_f32(tap, pair));
                }
            }
            for (int g = 0; g < count; ++g)
            {
                const int i = k + 4 * g;
                if constexpr (Op == HalfbandOperation::Interpolate)
                {
                    const auto centre = vmulq_n_f32(vld1q_f32(line + NSide + 1 + i), 0.5f);
                    const float32x4x2_t phases{{vmulq_n_f32(sum[g], 2.0f),
                        vmulq_n_f32(vaddq_f32(centre, vdupq_n_f32(0.0f)), 2.0f)}};
                    vst2q_f32(out + 2 * i, phases);
                }
                else
                    vst1q_f32(out + i, sum[g]);
            }
        }
    };
    groups(std::integral_constant<int, 4>{});
    groups(std::integral_constant<int, 2>{});
    groups(std::integral_constant<int, 1>{});
#endif
    for (; k < n; ++k)
    {
        float acc = 0.0f;
        if constexpr (Op == HalfbandOperation::Decimate) acc = 0.5f * start[k];
        else if constexpr (Op == HalfbandOperation::Filter) acc = start[k];
        for (int i = 0; i < NSide; ++i) acc += taps[i] * (line[NSide + 1 + k + i] + line[NSide - Gap + k - i]);
        if constexpr (Op == HalfbandOperation::Interpolate)
        {
            out[2 * k] = 2.0f * acc;
            out[2 * k + 1] = 2.0f * (0.5f * line[NSide + 1 + k] + 0.0f);
        }
        else
            out[k] = acc;
    }
}

template <int NSide>
class PolyphaseHalfband
{
public:
    void reset() noexcept { upHistory.reset(); downEven.reset(); downOdd.reset(); }

    // Upsample one sample: the two output phases, already scaled by 2.
    void up(float x, const float* taps, float& phase0, float& phase1) noexcept
    {
        upHistory.push(x);
        // The real phase's centre is a stuffed zero: out() starts from 0.5 x 0 = +0.
        phase0 = 2.0f * halfbandSum<NSide>(0.0f, upHistory.nearHalf(), taps);
        // The stuffed phase is the centre tap alone: 0.5 x[n - (NSide - 1)].
        phase1 = 2.0f * (0.5f * upHistory.at(NSide - 1) + 0.0f);
    }

    // Decimate one pair of phases (pushed in order) to one sample.
    float down(float phase0, float phase1, const float* taps) noexcept
    {
        downEven.push(phase0);
        downOdd.push(phase1);
        return halfbandSum<NSide>(0.5f * downEven.at(NSide - 1), downOdd.nearHalf(), taps);
    }

    // up() for each of n samples into phases[2i], phases[2i + 1], and down()
    // for each of n interleaved pairs: the same sums on the same values, read
    // from linear copies of the history and the block (halfbandSums()), so no
    // window load waits on a sample just stored. Scratch: blockScratch(n) floats.
    static constexpr int kSpan = 2 * NSide;
    static constexpr int blockScratch(int n) noexcept { return 2 * (n + kSpan); }

    void upBlock(const float* x, int n, const float* taps, float* phases, float* scratch) noexcept
    {
        float* forward = scratch;            // history then block, oldest first
        fillLinear(upHistory, x, n, forward);
        halfbandSums<NSide, HalfbandOperation::Interpolate>(nullptr, forward, n, taps, phases);
        upHistory.setWindow(forward + n);
    }

    void downBlock(const float* pairs, int n, const float* taps, float* out, float* scratch) noexcept
    {
        const int m = n + kSpan;
        float* even = scratch;
        float* odd = scratch + m;
        int i = 0;
#if defined(__aarch64__)
        for (; i + 4 <= n; i += 4)
        {
            const auto phases = vld2q_f32(pairs + 2 * i);
            vst1q_f32(even + kSpan + i, phases.val[0]);
            vst1q_f32(odd + kSpan + i, phases.val[1]);
        }
#endif
        for (; i < n; ++i)
        {
            even[kSpan + i] = pairs[2 * i];
            odd[kSpan + i] = pairs[2 * i + 1];
        }
        fillHistory(downEven, even);
        fillHistory(downOdd, odd);
        halfbandSums<NSide, HalfbandOperation::Decimate>(even + NSide + 1, odd, n, taps, out);
        downEven.setWindow(even + n);
        downOdd.setWindow(odd + n);
    }

private:
    static void fillHistory(const HalfbandHistory<NSide>& history, float* linear) noexcept
    {
        std::copy_n(history.window(), kSpan, linear);
    }
    static void fillLinear(const HalfbandHistory<NSide>& history, const float* x, int n, float* linear) noexcept
    {
        fillHistory(history, linear);
        std::memcpy(linear + kSpan, x, static_cast<size_t>(n) * sizeof(float));
    }
    HalfbandHistory<NSide> upHistory, downEven, downOdd;
};

// Drop-in for OversamplerT<Stage> (factor 1 / 2 / 4, processSample, the split
// upsampleSample / downsampleSample form, latency()); see setFactor() for the one
// difference.
template <class Stage>
class PolyphaseOversampler
{
public:
    // A stage that did not run still holds the audio from before it stopped, which a 1x mode (Studio VCA; Opto and
    // vintage FET from 88.2 kHz up) or a spell at a lower Oversampling setting can make minutes old: leaving factor 1
    // starts both stages from rest, a rise from 2x to 4x the inner one (it idles at 2x).
    void setFactor(int f) noexcept
    {
        const int next = (f == 4) ? 4 : (f == 2 ? 2 : 1);
        if (factor == 1 && next != 1) reset();
        else if (factor == 2 && next == 4) inner.reset();
        factor = next;
    }
    int getFactor() const noexcept { return factor; }
    void reset() noexcept { outer.reset(); inner.reset(); }

    static constexpr float kStageALatency = static_cast<float>(Stage::L - 1) / 2.0f;
    static constexpr float kMaxLatency = kStageALatency + 3.5f;
    float latency() const noexcept
    {
        if (factor == 4) return kMaxLatency;
        if (factor == 2) return kStageALatency;
        return 0.0f;
    }

    // How many host samples ago what stands in phase `k` of upsampleBlock()'s newest sample went in.
    float upsamplingDelay(int k) const noexcept
    {
        constexpr float stage = static_cast<float>(Stage::NSide - 1);
        if (factor == 4) return stage + 1.5f + 0.25f * static_cast<float>(3 - k);
        return factor == 2 ? stage + 0.5f * static_cast<float>(1 - k) : 0.0f;
    }

    template <class Fn>
    float processSample(float x, Fn&& f) noexcept
    {
        if (factor == 1) return f(x);
        float a0, a1;
        outer.up(x, Stage::taps, a0, a1);
        if (factor == 2)
        {
            const float y0 = f(a0);
            const float y1 = f(a1);
            return outer.down(y0, y1, Stage::taps);
        }
        const float y0 = processInner(a0, f);
        const float y1 = processInner(a1, f);
        return outer.down(y0, y1, Stage::taps);
    }

    void upsampleSample(float x, float* phases) noexcept
    {
        if (factor == 1)
        {
            phases[0] = x;
            return;
        }
        float a0, a1;
        outer.up(x, Stage::taps, a0, a1);
        if (factor == 2)
        {
            phases[0] = a0;
            phases[1] = a1;
            return;
        }
        inner.up(a0, hbtaps::kB, phases[0], phases[1]);
        inner.up(a1, hbtaps::kB, phases[2], phases[3]);
    }

    // upsampleSample() / downsampleSample() over a block (phases interleaved
    // per sample). Scratch: blockScratch(n) floats.
    static constexpr int blockScratch(int n) noexcept
    {
        return 2 * n + PolyphaseHalfband<Stage::NSide>::blockScratch(n)
             + PolyphaseHalfband<4>::blockScratch(2 * n);
    }
    void upsampleBlock(const float* x, int n, float* phases, float* scratch) noexcept
    {
        if (factor == 1)
        {
            std::memcpy(phases, x, static_cast<size_t>(n) * sizeof(float));
            return;
        }
        if (factor == 2)
        {
            outer.upBlock(x, n, Stage::taps, phases, scratch);
            return;
        }
        float* stream = scratch;   // the 2x samples, in order
        outer.upBlock(x, n, Stage::taps, stream, scratch + 2 * n);
        inner.upBlock(stream, 2 * n, hbtaps::kB, phases, scratch + 2 * n);
    }
    void downsampleBlock(const float* phases, int n, float* out, float* scratch) noexcept
    {
        if (factor == 1)
        {
            std::memcpy(out, phases, static_cast<size_t>(n) * sizeof(float));
            return;
        }
        if (factor == 2)
        {
            outer.downBlock(phases, n, Stage::taps, out, scratch);
            return;
        }
        float* stream = scratch;   // the decimated 2x samples, in order
        inner.downBlock(phases, 2 * n, hbtaps::kB, stream, scratch + 2 * n);
        outer.downBlock(stream, n, Stage::taps, out, scratch + 2 * n);
    }

    float downsampleSample(const float* phases) noexcept
    {
        if (factor == 1) return phases[0];
        if (factor == 2) return outer.down(phases[0], phases[1], Stage::taps);
        const float a0 = inner.down(phases[0], phases[1], hbtaps::kB);
        const float a1 = inner.down(phases[2], phases[3], hbtaps::kB);
        return outer.down(a0, a1, Stage::taps);
    }

private:
    static_assert(Stage::L == 4 * Stage::NSide - 1, "halfband length must be 4 NSide - 1");

    template <class Fn>
    float processInner(float s, Fn&& f) noexcept
    {
        float b0, b1;
        inner.up(s, hbtaps::kB, b0, b1);
        const float y0 = f(b0);
        const float y1 = f(b1);
        return inner.down(y0, y1, hbtaps::kB);
    }

    int factor = 2;
    PolyphaseHalfband<Stage::NSide> outer;   // base <-> 2x
    PolyphaseHalfband<4> inner;              // 2x <-> 4x, the 15-tap kB set
};

using MultiCompOversampler = PolyphaseOversampler<hbtaps::StageA>;           // 47-tap, 23-sample stage
using MultiCompOversamplerWide = PolyphaseOversampler<hbtaps::StageAwide>;   // 127-tap, 63-sample stage
} // namespace duskaudio
