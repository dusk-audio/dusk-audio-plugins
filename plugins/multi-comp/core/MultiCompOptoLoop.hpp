// Copyright (C) 2026 Dusk Audio, GNU GPL v3.0 or later (see repository LICENSE).
// OPTO's cell: the feedback side chain and the photocell of the reference leveler, one circuit for every
// position of Peak Reduction and both positions of Compress / Limit.
//
//   key  -> sub-audio high-pass -> x K(PR) (a g + b), g the gain of the step before
//        -> grid conduction (one side of the wave, harder the nearer the knob is to its end)
//        -> two shelves -> saturator -> two shelves -> |y| -> light
//   cell: free carriers N and three kinds of traps T1..T3
//        N'  = light - K0 N - sum Ci N (1 - Ti / Mi) + sum Ei Ti
//        Ti' = Ci N (1 - Ti / Mi) - Ei Ti
//        g   = 1 / (1 + N)
//
// Compress feeds the cell's output back alone (a = 1, b = 0); Limit takes a part of the cell's input as well.
// A stereo link is the brighter channel's light on both cells.
//
// The constants (MultiCompOptoLoopLaw.hpp) are fitted to the reference's gain read at every sample. The loop
// runs at 88.2 / 96 kHz: at the mode rate, at every second phase of a 176.4 / 192 kHz one, or twice a host
// sample when a 44.1 / 48 kHz host turns oversampling off (see OptoKeyDoubler). At half that rate the
// saturator's harmonics fold and the reduction is off by up to a dB.
//
// The input element (MultiCompOptoElement.hpp) sits on the audio alone, ahead of the gain.
#pragma once
#include "MultiCompOptoElement.hpp"
#include "MultiCompOptoLoopLaw.hpp"
#include "MultiCompOptoShelf.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>

namespace duskaudio
{
// Monotone cubic interpolation (Fritsch-Carlson slopes, one-sided three-point ends), the form the laws were fitted in.
template <size_t N>
inline double monotoneCubic(const std::array<double, N>& x, const std::array<double, N>& y, double at) noexcept
{
    static_assert(N >= 3, "needs three points");
    if (at <= x.front()) return y.front();
    if (at >= x.back()) return y.back();
    size_t k = 0;
    while (k + 2 < N && at >= x[k + 1]) ++k;
    const auto h = [&x](size_t i) noexcept { return x[i + 1] - x[i]; };
    const auto d = [&](size_t i) noexcept { return (y[i + 1] - y[i]) / h(i); };
    const auto end = [](double h0, double h1, double d0, double d1) noexcept {
        const double m = ((2.0 * h0 + h1) * d0 - h0 * d1) / (h0 + h1);
        if (m * d0 <= 0.0) return 0.0;
        return d0 * d1 <= 0.0 && std::abs(m) > 3.0 * std::abs(d0) ? 3.0 * d0 : m;
    };
    const auto slope = [&](size_t i) noexcept {
        if (i == 0) return end(h(0), h(1), d(0), d(1));
        if (i == N - 1) return end(h(N - 2), h(N - 3), d(N - 2), d(N - 3));
        if (d(i - 1) * d(i) <= 0.0) return 0.0;
        const double w1 = 2.0 * h(i) + h(i - 1), w2 = h(i) + 2.0 * h(i - 1);
        return (w1 + w2) / (w1 / d(i - 1) + w2 / d(i));
    };
    const double t = (at - x[k]) / h(k), u = 1.0 - t;
    return y[k] * (1.0 + 2.0 * t) * u * u + slope(k) * h(k) * t * u * u
         + y[k + 1] * t * t * (3.0 - 2.0 * t) - slope(k + 1) * h(k) * t * t * u;
}

// The two curves of the side chain over even steps of the input's size, built once.
class OptoLoopCurves
{
public:
    static constexpr int kPoints = 2049;
    static constexpr double kSaturatorTop = 8.0, kLightTop = 4.0;   // both flat above

    static const OptoLoopCurves& shared()
    {
        static const OptoLoopCurves curves;
        return curves;
    }
    // Linear between the points, the last one's value above (and for a size that is not a number).
    OPTO_FORCE_INLINE static double read(const std::array<float, kPoints>& table, double perUnit, double size) noexcept
    {
        const double at = std::min(static_cast<double>(kPoints - 1), size * perUnit);
        const int k = std::min(static_cast<int>(at), kPoints - 2);
        const double low = table[static_cast<size_t>(k)], high = table[static_cast<size_t>(k) + 1];
        return low + (high - low) * (at - k);
    }
    OPTO_FORCE_INLINE double saturated(double v) const noexcept
    {
        return std::copysign(read(saturator, (kPoints - 1) / kSaturatorTop, std::abs(v)), v);
    }
    OPTO_FORCE_INLINE double lightOf(double y) const noexcept
    {
        return read(light, (kPoints - 1) / kLightTop, std::abs(y));
    }

private:
    OptoLoopCurves()
    {
        fill(saturator, kSaturatorTop, optoLoopLaw::kSaturatorOctave, optoLoopLaw::kSaturatorLog);
        fill(light, kLightTop, optoLoopLaw::kLightOctave, optoLoopLaw::kLightLog);
    }
    // ln of the output over log2 of the input; proportional below the first point.
    template <size_t N>
    static void fill(std::array<float, kPoints>& table, double top, const std::array<double, N>& octave,
                     const std::array<double, N>& logOut)
    {
        const double first = std::exp2(octave.front());
        for (int k = 0; k < kPoints; ++k)
        {
            const double size = top * k / (kPoints - 1);
            table[static_cast<size_t>(k)] = static_cast<float>(size < first
                ? std::exp(logOut.front()) * size / first
                : std::exp(monotoneCubic(octave, logOut, std::log2(size))));
        }
    }
    std::array<float, kPoints> saturator{}, light{};
};

class OptoLoop
{
public:
    static constexpr int kChannels = 2;

    // Coefficients at the rate process() is called at; history is kept. halfRate: the loop steps on every second call.
    void setRate(double sr, bool halfRate = false) noexcept
    {
        halfDetectorRate = halfRate;
        detectorPhase = {};
        const double rate = halfRate ? 0.5 * sr : sr;
        using namespace optoLoopLaw;
        OptoSubsonicHighPass coupling;
        coupling.prepare(rate, kOptoPreHighPassHz, kOptoPreHighPassQ);
        highPass = coupling.coefficients();
        for (size_t k = 0; k < shelves.size(); ++k) shelves[k] = Shelf(kShelfHz[k], kShelfGain[k], rate);
        const double dt = 1.0 / rate;
        lightStep = dt;
        recombine = kRecombination * dt;
        for (size_t k = 0; k < kTraps; ++k)
        {
            capture[k] = kCapture[k] * dt;
            emit[k] = kEmission[k] * dt;
        }
    }

    void setLinkWeight(float weight) noexcept { linkWeight = weight; }
    bool linked() const noexcept { return linkWeight > 0.0f; }

    void reset() noexcept
    {
        cells = {};
        detectorPhase = {};
        cachedPr = -1.0f;
    }

    // The gain for the next sample.
    float gain(int ch) const noexcept { return cells[static_cast<size_t>(ch)].gain; }

    // One channel on its own: mono, or a pair with no link.
    void process(int ch, float key, bool limit, float peakReduction) noexcept
    {
        if (halfDetectorRate)
        {
            auto& phase = detectorPhase[static_cast<size_t>(ch)];
            phase = !phase;
            if (phase) return;
        }
        step(ch, key, limit, peakReduction);
    }
    // A pair; returns the gains to apply to this sample, as they were before it.
    std::array<float, 2> processPair(const std::array<float, 2>& key, bool limit, float peakReduction) noexcept
    {
        const std::array<float, 2> before{{cells[0].gain, cells[1].gain}};
        if (halfDetectorRate)
        {
            detectorPhase[0] = !detectorPhase[0];
            detectorPhase[1] = detectorPhase[0];
            if (detectorPhase[0]) return before;
        }
        stepPair(key, limit, peakReduction);
        return before;
    }

    // Whether the block paths may take both phases of a half-rate step at once, and a pair in one call: an odd mono block
    // can leave the channels on opposite halves of a step.
    bool canStepTwoPhases() const noexcept { return halfDetectorRate && !detectorPhase[0] && !detectorPhase[1]; }
    bool phasesAgree() const noexcept { return detectorPhase[0] == detectorPhase[1]; }

    // A complete step of the loop.
    void step(int ch, float key, bool limit, float peakReduction) noexcept
    {
        if (peakReduction != cachedPr) turn(peakReduction);
        auto& cell = cells[static_cast<size_t>(ch)];
        advance(cell, lightFor(cell, key, limit));
    }
    OPTO_FORCE_INLINE void stepPair(const std::array<float, 2>& key, bool limit, float peakReduction) noexcept
    {
        if (peakReduction != cachedPr) turn(peakReduction);
        const double own0 = lightFor(cells[0], key[0], limit), own1 = lightFor(cells[1], key[1], limit);
        const double weight = static_cast<double>(linkWeight);
        advance(cells[0], std::max(own0, weight * own1));
        advance(cells[1], std::max(own1, weight * own0));
    }

private:
    static constexpr size_t kTraps = 3;
    // First order, unity at DC, `gain` at the top.
    struct Shelf
    {
        double b0 = 1.0, b1 = 0.0, a1 = 0.0;
        Shelf() = default;
        Shelf(double hz, double gain, double rate) noexcept
        {
            const double w = std::tan(3.14159265358979323846 * hz / rate);
            b0 = (gain + w) / (1.0 + w);
            b1 = (w - gain) / (1.0 + w);
            a1 = (w - 1.0) / (1.0 + w);
        }
        OPTO_FORCE_INLINE double run(double x, double& z) const noexcept
        {
            const double y = b0 * x + z;
            z = b1 * x - a1 * y;
            return y;
        }
    };
    struct Cell
    {
        double coupling1 = 0.0, coupling2 = 0.0;
        std::array<double, 4> shelf{};
        double carriers = 0.0;
        std::array<double, kTraps> traps{};
        float gain = 1.0f;
    };

    OPTO_FORCE_INLINE double lightFor(Cell& c, float key, bool limit) const noexcept
    {
        using namespace optoLoopLaw;
        // Far above any level a host sends; keeps a wild sample from ringing in the high-pass for half a minute.
        const double x = std::clamp(static_cast<double>(key), -kKeyLimit, kKeyLimit);
        const double coupled = highPass.b0 * x + c.coupling1;
        c.coupling1 = highPass.b1 * x - highPass.a1 * coupled + c.coupling2;
        c.coupling2 = highPass.b2 * x - highPass.a2 * coupled;
        const double g = c.gain;
        double v = drive * (limit ? kLimitOutput * g + kLimitInput : g) * coupled;
        v -= conduction * std::max(v - kConductionAt, 0.0);
        const double y = curves.saturated(shelves[1].run(shelves[0].run(v, c.shelf[0]), c.shelf[1]));
        return curves.lightOf(shelves[3].run(shelves[2].run(y, c.shelf[2]), c.shelf[3]));
    }
    OPTO_FORCE_INLINE void advance(Cell& c, double light) const noexcept
    {
        const double n = c.carriers;
        double moved = 0.0;
        for (size_t k = 0; k < kTraps; ++k)
        {
            const double net = capture[k] * n * (1.0 - c.traps[k] * optoLoopLaw::kTrapsInverse[k]) - emit[k] * c.traps[k];
            c.traps[k] += net;
            moved += net;
        }
        c.carriers = n + (lightStep * light - recombine * n - moved);
        c.gain = static_cast<float>(1.0 / (1.0 + c.carriers));
    }
    void turn(float peakReduction) noexcept
    {
        cachedPr = peakReduction;
        const double pr = std::clamp(static_cast<double>(peakReduction), 0.0, 100.0);
        drive = monotoneCubic(optoLoopLaw::kKnob, optoLoopLaw::kDrive, pr);
        conduction = 1.0 / (optoLoopLaw::kConductionTop + optoLoopLaw::kConductionPerStep * std::max(95.0 - pr, 0.0));
    }

    static constexpr double kKeyLimit = 256.0;
    const OptoLoopCurves& curves = OptoLoopCurves::shared();
    std::array<Cell, kChannels> cells{};
    std::array<bool, kChannels> detectorPhase{};
    bool halfDetectorRate = false;
    float linkWeight = 0.0f;
    OptoSubsonicHighPass::Coefficients highPass{};
    std::array<Shelf, 4> shelves{};
    double lightStep = 0.0, recombine = 0.0;
    std::array<double, kTraps> capture{}, emit{};
    float cachedPr = -1.0f;
    double drive = 0.0, conduction = 0.0;
};

// What turning Peak Reduction does to the audio with no compression at all: the knob loads the audio's own path, which
// lifts 7 kHz by up to .2 dB and takes up to 1.65 dB off 22 kHz (at 95 and above; nothing up to 40). Measured on the
// reference at -86 dBFS; it stays the same at every reduction, in Compress and in Limit. One section at the host rate,
// the reference's at 48 kHz within .08 dB; elsewhere the same circuit through the same bilinear transform.
class OptoKnobLoad
{
public:
    void prepare(double hostRate) noexcept
    {
        using namespace optoLoopLaw;
        for (size_t k = 0; k < kLoadZero.size(); ++k)
        {
            const double scale = 48000.0 / hostRate;
            const auto zero = polynomial(kLoadZero[k] * scale, kLoadZeroQ[k]), pole = polynomial(kLoadPole[k] * scale, kLoadPoleQ[k]);
            const double unity = (1.0 + pole[0] + pole[1]) / (1.0 + zero[0] + zero[1]);
            table[k + 1] = {unity * zero[0], unity * zero[1], pole[0], pole[1]};
        }
        table[0] = {table[1][2], table[1][3], table[1][2], table[1][3]};   // at 40: zeros on the poles
        reset();
    }
    void reset() noexcept
    {
        lines = {};
        position = -1.0;
    }
    // The channels' next `count` samples, never in place. A turned knob moves the filter over about 20 ms.
    void process(const float* const* in, float* const* out, int channels, int count, float peakReduction) noexcept
    {
        const double target = (std::clamp(static_cast<double>(peakReduction), kFirst, kLast) - kFirst) / kStep;
        if (position < 0.0) position = target;
        for (int from = 0; from < count;)
        {
            const bool moving = position != target;
            const int n = moving ? std::min(count - from, kMoveSamples) : count - from;
            if (moving) position += std::clamp(target - position, -kMove, kMove);
            const Section section = at(position);
            for (int ch = 0; ch < channels; ++ch)
                run(section, position <= 0.0, lines[static_cast<size_t>(ch)], in[ch] + from, out[ch] + from, n);
            from += n;
        }
    }

private:
    static constexpr double kFirst = 40.0, kLast = 95.0, kStep = 5.0, kMove = 0.25;
    static constexpr int kMoveSamples = 16;
    using Coefficients = std::array<double, 4>;   // b1, b2, a1, a2; b0 makes it unity at DC
    struct Section { double b0, b1, b2, a1, a2; };
    struct Line { double x1 = 0.0, x2 = 0.0, y1 = 0.0, y2 = 0.0; };

    static std::array<double, 2> polynomial(double t, double q) noexcept
    {
        const double norm = 1.0 / (1.0 + t / q + t * t);
        return {{2.0 * (t * t - 1.0) * norm, (1.0 - t / q + t * t) * norm}};
    }
    // Between two positions the coefficients go in a straight line: stable, and within .06 dB of the reference there.
    Section at(double where) const noexcept
    {
        const size_t k = std::min(static_cast<size_t>(where), table.size() - 2);
        const double part = where - static_cast<double>(k);
        Coefficients c{};
        for (size_t n = 0; n < c.size(); ++n) c[n] = table[k][n] + part * (table[k + 1][n] - table[k][n]);
        return {1.0 + c[2] + c[3] - c[0] - c[1], c[0], c[1], c[2], c[3]};
    }
    static void run(const Section& s, bool idle, Line& line, const float* in, float* out, int n) noexcept
    {
        Line l = line;
        if (idle && std::abs(l.x1 - l.y1) < 1.0e-9 && std::abs(l.x2 - l.y2) < 1.0e-9)
        {
            std::copy_n(in, n, out);
            for (int i = std::max(0, n - 2); i < n; ++i) { l.x2 = l.x1; l.x1 = in[i]; }
            l.y1 = l.x1;
            l.y2 = l.x2;
        }
        else
            for (int i = 0; i < n; ++i)
            {
                const double x = in[i];
                double y = s.b0 * x + s.b1 * l.x1 + s.b2 * l.x2 - s.a1 * l.y1 - s.a2 * l.y2;
                if (std::abs(y) < 1.0e-30) y = 0.0;
                l.x2 = l.x1; l.x1 = x;
                l.y2 = l.y1; l.y1 = y;
                out[i] = static_cast<float>(y);
            }
        line = l;
    }

    std::array<Coefficients, optoLoopLaw::kLoadZero.size() + 1> table{};
    std::array<Line, OptoLoop::kChannels> lines{};
    double position = -1.0;
};
} // namespace duskaudio
