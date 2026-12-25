// Copyright (C) 2026 Dusk Audio, GNU GPL v3.0 or later (see repository LICENSE).
// OPTO's cell: the feedback side chain and the photocell of the reference leveler, one circuit for every
// position of Peak Reduction and both positions of Compress / Limit.
//
//   key  -> sub-audio high-pass -> input element (MultiCompOptoElement.hpp, the same strength as on the audio)
//        -> K(PR) (a (its share through the cell: x g, less the cell's bend) + b x), g the gain of the step before
//        -> three filter sections -> dead zone -> one section, clipped at its node -> two sections -> |y|
//        -> light = L y^2 / (1 + (y / Y)^4)^(1/4)
//   cell: free carriers N and three kinds of traps T1..T3
//        N'  = light - K0 N - sum Ci N (1 - Ti / Mi) + sum Ei Ti
//        Ti' = Ci N (1 - Ti / Mi) - Ei Ti
//        g   = 1 / (1 + N)
//
// The clip sits on the node that the section behind the dead zone drives. The section's capacitor charges to the clipped
// voltage, not to the one the dead zone would have driven it to, and what the clip takes off comes back through one pole
// to the dead zone's input. So the half waves after a loud one start from where the clip left the capacitor, which sets
// how fast a loud tone is taken down from its first sample. With nothing clipped the section is a plain shelf.
//
// Compress feeds the cell's output back alone (a = 1, b = 0); Limit takes a part of the cell's input as well.
// A stereo link is the brighter channel's light on both cells.
//
// The structure was read off the light itself: the reference's gain is known at every sample, so the cell's equation
// gives the light it must have had through each cycle of a settled tone, and one order of blocks alone reproduces those
// waves from 30 Hz to 22 kHz at every knob position. The constants (MultiCompOptoLoopLaw.hpp) are then fitted to the
// gain of the closed loop. The loop runs at 88.2 / 96 kHz: at the mode rate, at every second phase of a 176.4 /
// 192 kHz one, or twice a host sample when a 44.1 / 48 kHz host turns oversampling off (see OptoKeyDoubler).
#pragma once
#include "MultiCompOptoElement.hpp"
#include "MultiCompOptoLoopLaw.hpp"
#include "MultiCompOptoShelf.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <cstddef>
#include <utility>

namespace duskaudio
{
// A digital filter section for an analogue one: the analogue poles mapped exactly, the numerator fitted to the analogue
// response from 0 to 22 kHz (relative error, unity held at DC), so that nothing bends towards the top at any rate.
template <int Taps, int Poles>
struct OptoSection
{
    static_assert(Taps > Poles && Poles >= 1 && Poles <= 2, "one or two poles and at least one tap more");
    std::array<double, Taps> b{};
    std::array<double, Poles> a{};

    OPTO_FORCE_INLINE double run(double x, std::array<double, Taps - 1>& z) const noexcept
    {
        const double y = b[0] * x + z[0];
        for (int k = 1; k < Taps - 1; ++k)
            z[static_cast<size_t>(k - 1)] = b[static_cast<size_t>(k)] * x + z[static_cast<size_t>(k)]
                - (k <= Poles ? a[static_cast<size_t>(k - 1)] * y : 0.0);
        z[Taps - 2] = b[Taps - 1] * x - (Taps - 1 <= Poles ? a[Poles - 1] * y : 0.0);
        return y;
    }
};

// Designs the sections. No allocation: the sampling rate can change under automated oversampling.
class OptoSectionDesigner
{
public:
    using Complex = std::complex<double>;
    static constexpr int kPoints = 251;

    explicit OptoSectionDesigner(double sampleRate) noexcept : step(1.0 / sampleRate)
    {
        for (int k = 0; k < kPoints; ++k)
        {
            const double hz = k == 0 ? 0.0 : k <= 160 ? 5.0 * std::pow(4400.0, (k - 1) / 159.0) : 500.0 + (k - 161) * 21500.0 / 89.0;
            s[static_cast<size_t>(k)] = {0.0, 2.0 * kPi * hz};
            delay[static_cast<size_t>(k)] = std::exp(-s[static_cast<size_t>(k)] * step);
        }
    }
    using Response = std::array<Complex, kPoints>;

    // (gain s + w) / (s + w)
    Response shelf(double hz, double gain) const noexcept
    {
        Response r;
        const double w = 2.0 * kPi * hz;
        for (size_t k = 0; k < r.size(); ++k) r[k] = (gain * s[k] + w) / (s[k] + w);
        return r;
    }
    // (top p^2 + middle p + 1) / (p^2 + p / Q + 1), p = s / w
    Response second(const optoLoopLaw::Second& q) const noexcept
    {
        Response r;
        for (size_t k = 0; k < r.size(); ++k)
        {
            const Complex p = s[k] / (2.0 * kPi * q.hz);
            r[k] = (q.top * p * p + q.middle * p + 1.0) / (p * p + p / q.q + 1.0);
        }
        return r;
    }
    std::array<double, 1> pole(double hz) const noexcept { return {{-std::exp(-2.0 * kPi * hz * step)}}; }
    std::array<double, 2> poles(const optoLoopLaw::Second& q) const noexcept
    {
        const double w = 2.0 * kPi * q.hz * step, half = 0.5 * w / q.q, under = 1.0 - 0.25 / (q.q * q.q);
        const double swing = under >= 0.0 ? std::cos(w * std::sqrt(under)) : std::cosh(w * std::sqrt(-under));
        return {{-2.0 * std::exp(-half) * swing, std::exp(-2.0 * half)}};
    }
    // The section with these poles nearest to `target`; `target` leaves with what the section does not reach.
    template <int Taps, int Poles>
    OptoSection<Taps, Poles> fit(Response& target, const std::array<double, Poles>& a) const noexcept
    {
        constexpr auto n = static_cast<size_t>(Taps);
        std::array<std::array<double, n + 1>, n> m{};
        std::array<Complex, n> row;
        const auto basis = [&](size_t k) noexcept {
            Complex below = 1.0, power = 1.0;
            for (const double c : a) { power *= delay[k]; below += c * power; }
            row[0] = 1.0 / below;
            for (size_t t = 1; t < n; ++t) row[t] = row[t - 1] * delay[k];
        };
        for (size_t k = 0; k < target.size(); ++k)
        {
            basis(k);
            const double weight = (k == 0 ? 900.0 : 1.0) / std::norm(target[k]);
            for (size_t i = 0; i < n; ++i)
            {
                for (size_t j = 0; j < n; ++j) m[i][j] += weight * (std::conj(row[i]) * row[j]).real();
                m[i][n] += weight * (std::conj(row[i]) * target[k]).real();
            }
        }
        for (size_t i = 0; i < n; ++i)   // Gauss-Jordan with pivoting
        {
            size_t p = i;
            for (size_t r = i + 1; r < n; ++r) if (std::abs(m[r][i]) > std::abs(m[p][i])) p = r;
            std::swap(m[i], m[p]);
            for (size_t r = 0; r < n; ++r)
            {
                if (r == i) continue;
                const double f = m[r][i] / m[i][i];
                for (size_t c = i; c <= n; ++c) m[r][c] -= f * m[i][c];
            }
        }
        OptoSection<Taps, Poles> section;
        section.a = a;
        for (size_t i = 0; i < n; ++i) section.b[i] = m[i][n] / m[i][i];
        for (size_t k = 0; k < target.size(); ++k)
        {
            basis(k);
            Complex reached = 0.0;
            for (size_t i = 0; i < n; ++i) reached += section.b[i] * row[i];
            target[k] /= reached;
        }
        return section;
    }

private:
    static constexpr double kPi = 3.14159265358979323846;
    double step;
    Response s{}, delay{};
};

class OptoLoop
{
public:
    static constexpr int kChannels = 2;

    // The rates setRate() will be asked for. Designing the sections takes longer than a short audio block leaves, so
    // setRate() only looks them up.
    static constexpr size_t kRates = 3;
    void prepare(const std::array<double, kRates>& rates) noexcept
    {
        for (size_t k = 0; k < kRates; ++k)
        {
            const auto end = designs.begin() + static_cast<std::ptrdiff_t>(k);
            const auto same = std::find_if(designs.begin(), end, [&](const Sections& s) noexcept { return s.rate == rates[k]; });
            designs[k] = same != end ? *same : design(rates[k]);
        }
    }
    // Coefficients at the rate the loop steps at; history is kept. halfRate: only every second call is a step.
    void setRate(double rate, bool halfRate = false) noexcept
    {
        halfDetectorRate = halfRate;
        detectorPhase = {};
        using namespace optoLoopLaw;
        OptoSubsonicHighPass coupling;
        coupling.prepare(rate, kOptoPreHighPassHz, kOptoPreHighPassQ);
        highPass = coupling.coefficients();
        const auto known = std::find_if(designs.begin(), designs.end(), [rate](const Sections& s) noexcept { return s.rate == rate; });
        sections = known != designs.end() ? *known : design(rate);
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
    struct Cell
    {
        double coupling1 = 0.0, coupling2 = 0.0;
        std::array<double, 2> low{};
        std::array<double, 1> rise{}, fast{}, slow{};
        std::array<double, 4> treble{};
        double rest = 0.0, excess = 0.0;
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
        // The input element takes z / (1 + z) of what is over its kink, z its strength times the gain.
        const double z = element * g, over = std::max(coupled - OptoInputElement::kThreshold, 0.0);
        const double let = coupled - over * z / (1.0 + z);
        const double output = g * (let - OptoInputElement::bend(bendDepth, coupled, c.gain));
        const Sections& q = sections;
        const double driven = drive * (limit ? kLimitOutput * output + kLimitInput * let : output);
        const double v = q.treble.run(q.rise.run(q.low.run(driven, c.low), c.rise), c.treble) + c.excess;
        // Nothing below the foot; from kCornerWidth above it the straight line of slope 1 through 1; a cubic between them.
        const double size = std::abs(v) - kDeadFoot, into = std::clamp(size, 0.0, kCornerWidth);
        const double through = into * into * (kCornerSquare + kCornerCube * into) + std::max(size - kCornerWidth, 0.0);
        // The capacitor charges to the clipped node; what the clip takes off goes back to the stage's input.
        const double node = q.stage.direct * std::copysign(through, v) + c.rest;
        const double clipped = std::clamp(node, -kClip, kClip);
        c.excess = q.stage.fade * c.excess + q.stage.back * (node - clipped);
        c.rest = q.stage.keep * c.rest + q.stage.charge * clipped;
        const double y = std::abs(q.slow.run(q.fast.run(clipped, c.fast), c.slow));
        // Light: the square of y up to a knee, in proportion to y above it.
        const double square = y * y, past = square * kLightKneeInverse;
        return kLight * square / std::sqrt(std::sqrt(1.0 + past * past));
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
    // The side chain's gain at a position of the knob, 0 to 100.
    static double driveAt(double peakReduction) noexcept
    {
        using namespace optoLoopLaw;
        const double position = (peakReduction - kKnobFirst) / kKnobStep;
        if (position <= 0.0) return 0.0;
        const auto node = std::min(static_cast<size_t>(position), kKnobDb.size() - 2);
        const double share = std::min(position - static_cast<double>(node), 1.0);
        return kFullDrive * std::pow(10.0, (kKnobDb[node] + share * (kKnobDb[node + 1] - kKnobDb[node])) * 0.05);
    }
    void turn(float peakReduction) noexcept
    {
        cachedPr = peakReduction;
        drive = driveAt(std::clamp(static_cast<double>(peakReduction), 0.0, 100.0));
        element = OptoInputElement::strengthAt(peakReduction);
        bendDepth = OptoInputElement::bendDepthAt(peakReduction);
    }
    // The clipped section: node = direct x dead zone + the capacitor's share (Cell::rest), which keeps `keep` of itself and
    // gains `charge` of the clipped node a step. Cell::excess is what the clip took off on its way back to the input.
    struct Stage { double direct = 1.0, keep = 0.0, charge = 0.0, fade = 0.0, back = 0.0; };
    struct Sections
    {
        double rate = 0.0;
        OptoSection<3, 2> low;
        OptoSection<2, 1> rise, fast, slow;
        Stage stage;
        OptoSection<5, 2> treble;
    };
    static Sections design(double rate) noexcept
    {
        using namespace optoLoopLaw;
        const OptoSectionDesigner designer(rate);
        Sections made;
        made.rate = rate;
        auto ahead = designer.second(kLow);
        made.low = designer.fit<3, 2>(ahead, designer.poles(kLow));
        const auto add = [&ahead](const OptoSectionDesigner::Response& more) noexcept {
            for (size_t k = 0; k < ahead.size(); ++k) ahead[k] *= more[k];
        };
        // Each section is fitted to its own response alone; the last one ahead of the dead zone also takes up what the
        // first two have left.
        auto next = designer.shelf(kRiseHz, kRiseGain);
        made.rise = designer.fit<2, 1>(next, designer.pole(kRiseHz));
        add(next);
        add(designer.second(kTreble));
        add(designer.shelf(kTrebleCutHz, 0.0));
        made.treble = designer.fit<5, 2>(ahead, designer.poles(kTreble));
        const auto single = [&designer](double hz, double gain) noexcept {
            auto response = designer.shelf(hz, gain);
            return designer.fit<2, 1>(response, designer.pole(hz));
        };
        const auto shelf = single(kBetweenHz, kBetweenGain);
        made.stage.direct = shelf.b[0];
        made.stage.charge = (shelf.b[1] - shelf.a[0] * shelf.b[0]) / shelf.b[0];
        made.stage.keep = -shelf.a[0] - made.stage.charge;
        made.stage.fade = -designer.pole(kExcessHz)[0];
        made.stage.back = kExcessShare * (1.0 - made.stage.fade) / shelf.b[0];
        made.fast = single(kFastHz, kFastGain);
        made.slow = single(kSlowHz, kSlowGain);
        return made;
    }

    static constexpr double kKeyLimit = 256.0;
    std::array<Cell, kChannels> cells{};
    std::array<bool, kChannels> detectorPhase{};
    bool halfDetectorRate = false;
    float linkWeight = 0.0f;
    OptoSubsonicHighPass::Coefficients highPass{};
    Sections sections;
    std::array<Sections, kRates> designs{};
    double lightStep = 0.0, recombine = 0.0;
    std::array<double, kTraps> capture{}, emit{};
    float cachedPr = -1.0f;
    double drive = 0.0, element = 0.0, bendDepth = 0.0;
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
        move = kMove * 48000.0 / hostRate;
        reset();
    }
    void reset() noexcept
    {
        lines = {};
        position = -1.0;
        held = 0;
    }
    // The channels' next `count` samples, never in place. A turned knob moves the filter a step every kMoveSamples, over
    // up to 15 ms, and at the same samples whatever the blocks are.
    void process(const float* const* in, float* const* out, int channels, int count, float peakReduction) noexcept
    {
        const double target = (std::clamp(static_cast<double>(peakReduction), kFirst, kLast) - kFirst) / kStep;
        if (position < 0.0) position = target;
        for (int from = 0; from < count;)
        {
            if (held == 0 && position != target)
            {
                position += std::clamp(target - position, -move, move);
                held = kMoveSamples;
            }
            const int n = held > 0 ? std::min(count - from, held) : count - from;
            held = std::max(0, held - n);
            const Section section = at(position);
            for (int ch = 0; ch < channels; ++ch)
                run(section, position <= 0.0, lines[static_cast<size_t>(ch)], in[ch] + from, out[ch] + from, n);
            from += n;
        }
    }

private:
    static constexpr double kFirst = 40.0, kLast = 95.0, kStep = 5.0;
    static constexpr double kMove = 0.25;   // of a step, every kMoveSamples at 48 kHz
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
    double position = -1.0, move = kMove;
    int held = 0;   // samples left at this position
};
} // namespace duskaudio
