// Copyright (C) 2026 Dusk Audio, GNU GPL v3.0 or later (see repository LICENSE).
// The feedback loop both FET modes run: one circuit, two sets of values (MultiCompFetCircuitTables.hpp).
//
//     u --x gain--> y --> the voice's colour, clamp and output stage (MultiCompModes)
//          ^        |
//          |        +--> full-wave rectifier --Attack resistor--> node capacitor <--> memory capacitor
//          +---------------------- gain law <---------------------- (half node, half memory)
//
// The loop runs once a host sample, whatever the Oversampling setting: so do the references'. A 5 kHz tone at 48 kHz
// leaves 2, 3, 7, 8, 13, 18 and 23 kHz in both of them, 58 to 90 dB below it: what the gain's ripple folds to at that
// rate. A loop at the host rate has every one of those lines within 0.3 dB, one at 96 kHz lacks 20 to 40 dB of them
// (2026-12-23). A faster host makes the attack slower for the same reason, as on the references: at 192 kHz 0.4 to 0.7 dB
// more of a hit gets through than at 48 with Attack halfway, 1.8 dB fully clockwise.
//
// The rectifier reads y ahead of the curves in the audio path, so the reduction does not depend on the colour. Its
// voltage, `detectorGain` times the level less the threshold, charges the node through the Attack resistor while it stands
// above it: through the whole of a sample, with the audio held and the gain falling as it charges. The node discharges
// through the Release resistor and shares its charge with a slower memory capacitor. The law turns half of each, over the
// ratio's bias, into decibels: a parabola across the knee and a line above it.
// On FET BLUE and on FET BLACK's All every charging sample loses a bit of its charge, by the reduction it lands on
// (`lostAt`).
// Charging stops dead at a ratio's `maximumDb` of reduction; only what the node still passes to the memory goes past that.
//
// Fitted on 2026-12-22 to recordings of the references alone: 1 kHz ladders, bursts and releases at 43 Attack and
// Release positions a Ratio. FET BLACK's envelope agrees within 0.003 to 0.03 dB rms. How it starts was read off one-sided
// ramps from rest, a sample at a time. Every term is a part of the circuit except one: `straight`, how much of the law's
// knee the charge ignores (charged()).
//
// FET BLUE's was refined on 2026-12-24 with a quiet second tone on the other channel, which tells the reference's reduction
// at every sample, and with hits out of 3 s of silence without it: that tone alone holds the node some 0.05 V up, which
// hides where the two-button pairs' threshold and rest lie. Over pulses to full scale, ramps and programme-like material
// the reduction agrees within 0.014 to 0.033 dB rms, and on 4:1 + 8:1 and 2:1 + 4:1 within 0.053 and 0.114.
// At the slow stop the detector's gain was read at all twelve nodes of the Release table: read at five and drawn straight
// between them, it was up to 3% off, which left 2:1 + 20:1 wrong by 0.24 dB rms at a Release of .125.
#pragma once

#include "MultiCompFetCircuitTables.hpp"
#include "MultiCompLaneMath.hpp"
#include "MultiCompLanes.hpp"

#include <algorithm>
#include <array>
#include <cmath>

namespace duskaudio::fetCircuit
{
// A knob table read at `x` with a monotone cubic through its nodes, so that no knob position overshoots its neighbours.
template <size_t N>
double readTable(const std::array<double, N>& nodes, const std::array<float, N>& values, double x, size_t first = 0) noexcept
{
    size_t i = first;
    while (i + 2 < N && x > nodes[i + 1]) ++i;
    const auto slope = [&](size_t k) noexcept {   // of the interval above node k
        return (values[k + 1] - values[k]) / (nodes[k + 1] - nodes[k]); };
    const auto tangent = [&](size_t k) noexcept {
        if (k == first) return slope(first);
        if (k + 1 == N) return slope(N - 2);
        const double below = slope(k - 1), above = slope(k);
        if (!(below * above > 0.0)) return 0.0;
        const double h0 = nodes[k] - nodes[k - 1], h1 = nodes[k + 1] - nodes[k];
        return 3.0 * (h0 + h1) / ((2.0 * h1 + h0) / below + (h1 + 2.0 * h0) / above);
    };
    const double h = nodes[i + 1] - nodes[i], t = std::clamp((x - nodes[i]) / h, 0.0, 1.0);
    const double u = 1.0 - t;
    return values[i] * (1.0 + 2.0 * t) * u * u + values[i + 1] * t * t * (3.0 - 2.0 * t)
        + h * t * u * (tangent(i) * u - tangent(i + 1) * t);
}

// One Ratio position at one setting of its knobs, at one host rate.
struct Loop
{
    static constexpr double kDbPerNeper = 8.685889638065036;
    // The detector stops at a voltage that full scale at the hottest Input stays far below, for a burst that no converter
    // can deliver.
    static constexpr double kMaximumDrive = 1.0e5;

    // How charged() gets to the voltage. (FET BLUE keeps the two steps its tables were proved with.)
    enum class Solver { TwoNewtonSteps, HalleySteps };

    // The knobs' own share: the detector's gain over its value at the nominal positions, which the colour reads too.
    double knobGain = 1.0;
    double detectorGain = 1.0, threshold = 1.0, bias = 1.0, asymmetry = 1.0, maximumCharge = 1.0;
    double nodeKeeps = 1.0, nodeFromMemory = 0.0, memoryFromNode = 0.0, memoryKeeps = 1.0;
    double sampleSeconds = 0.0, attackSeconds = 1.0, straight = 1.0;
    const ChargeLoss* chargeLoss = nullptr;
    double slope = 0.0, kneeNepers = 1.0, kneeCurve = 0.0, lineOffset = 0.0, restNepers = 0.0;
    // `atStop`: Attack is in the detent at its slow end, which has a resistor of its own: the tables' first node.
    // `thresholdGain` scales the detector alone, `rate` is the host's.
    void set(const Ratio& r, bool atStop, double attack, double release, double thresholdGain, double rate) noexcept
    {
        attack = std::clamp(attack, 0.0, 1.0);
        release = std::clamp(release, 0.0, 1.0);
        // (Between the first two nodes the curve is theirs alone: a detent ends at the second.)
        const auto read = [&](const auto& nodes, const auto& v) noexcept {
            return atStop ? static_cast<double>(v[0]) : readTable(nodes, v, attack, attack < nodes[1] ? 0 : 1); };
        knobGain = read(kAttackNodes, r.attackGain) * readTable(kReleaseNodes, atStop ? r.stopReleaseGain : r.releaseGain, release)
            * (atStop ? 1.0 : corner(r, attack, release));
        detectorGain = r.detectorGain * knobGain * thresholdGain;
        threshold = r.threshold;
        bias = r.bias;
        asymmetry = r.asymmetry;
        chargeLoss = r.chargeLoss;
        attackSeconds = 1.0e-3 * read(kAttackResistorNodes, r.attackMs);
        straight = atStop ? 1.0 : 1.0 - (1.0 - attack) * (1.0 - attack) * (1.0 - attack);
        sampleSeconds = 1.0 / rate;
        // The Release pot: a resistor that falls evenly over its middle and stands still at both ends.
        const double pot = 1.0 - std::clamp((release - 0.12) / 0.73, 0.0, 1.0) + 0.0646;
        leak(1.0 / (1.0415 * r.releaseScale * pot), r.toMemory, r.fromMemory);

        slope = r.slopeDb;
        kneeNepers = r.kneeDb / kDbPerNeper;
        kneeCurve = 0.5 * r.slopeDb / kneeNepers;
        lineOffset = 0.5 * r.slopeDb * kneeNepers;
        restNepers = nepers<lanes::Lane1>(std::log(bias));
        maximumCharge = 2.0 * (std::exp((r.maximumDb / kDbPerNeper + restNepers + lineOffset) / slope) - bias);
    }

    // The law: nepers of reduction at a control voltage's logarithm.
    template <class L>
    typename L::D nepers(typename L::D logVolts) const noexcept
    {
        const auto x = lanes::vmax(logVolts, L::d(0.0));
        return L::sel(x < L::d(kneeNepers), L::d(kneeCurve) * x * x, L::d(slope) * x - L::d(lineOffset));
    }

    template <class L>
    struct State
    {
        typename L::D node, memory;       // V over the bias
        typename L::D gain, reduction;    // over the gain at rest: linear, and what is off it in nepers
    };

    // What a sample's charge does to the control voltage, as a factor on `volts`: from `x`, its logarithm, and `node`, where
    // the level is `over` times the one that would hold them. That holding level, e^law(V) (threshold + node), goes the way
    // of a single resistor and capacitor to the audio's, at the rate it has when the sample starts, and the voltage follows
    // from it. At that rate the law counts with its own slope there at the slow end of Attack, and more and more as if it
    // had no knee towards the fast one (`straight`). So the references: their gain, read a sample at a time from hits of up
    // to 30 dB, is this within 0.02 dB from Attack .75 up and within 0.1 below, with one resistor for FET BLACK's four
    // single Ratios (2026-12-23).
    template <class L, Solver Method>
    typename L::D charged(typename L::D over, typename L::D volts, typename L::D x, typename L::D node) const noexcept
    {
        using D = typename L::D;
        using lanes::vmax; using lanes::vmin;
        const auto K = [](double v) noexcept { return L::d(v); };
        const auto bend = [&](D at) noexcept { return K(slope) * vmin(vmax(at, K(0.0)) * K(1.0 / kneeNepers), K(1.0)); };
        // The holding level is e^law(V) (2 V - held).
        const D need = K(threshold) + node, twice = K(2.0) * volts, held = twice - need;
        const D steep = bend(x) * K(1.0 - straight) + K(slope * straight), rate = K(1.0) + K(0.5) * steep * need / volts;
        const D left = lanes::lanemath::exp(rate * K(-sampleSeconds / attackSeconds));
        const D level = (over + (K(1.0) - over) * left) * need;   // the new holding level, but for the law's share at the start
        // Up to 1 V there is no law, and the voltage follows outright.
        const D flat = K(0.5) * (held + level);
        const auto below = flat < K(1.0);
        // Past that, the voltage's logarithm, down from where it would go if only the law took the rise.
        const D start = nepers<L>(x), goal = lanes::lanemath::log(level) + start;
        const D from = vmax(twice, K(2.0)), aboveStart = from - held;
        const D law = vmax(goal - lanes::lanemath::log(aboveStart), K(0.0));
        D at = L::sel(law < K(lineOffset), lanes::vsqrt(law * K(1.0 / kneeCurve)), (law + K(lineOffset)) * K(1.0 / slope));
        if constexpr (Method == Solver::TwoNewtonSteps)
            for (int i = 0; i < 2; ++i)
            {
                const D v = K(2.0) * lanes::lanemath::exp(at), above = v - held;
                at = at + (goal - nepers<L>(at) - lanes::lanemath::log(above)) / (bend(at) + v / above);
            }
        else
        {
            // Or from where the tangent leads, if that is lower. From there one step that counts with the curvature is
            // enough, but for the few samples of a hit where it still moves the reduction by a quarter of a dB: they take
            // another. That is within 8e-4 dB of the exact voltage's reduction on synthetic music at every Ratio of FET
            // BLACK, two steps of Newton's within 8e-3.
            constexpr double kFarNepers = 0.03;
            const D rise = vmax(law - start, K(0.0));
            at = vmin(at, vmax(x, K(0.0)) + rise * aboveStart / (bend(x) * aboveStart + from));
            const auto stepFrom = [&](D here) noexcept {
                const D v = K(2.0) * lanes::lanemath::exp(here), above = v - held;
                const D miss = goal - nepers<L>(here) - lanes::lanemath::log(above), steepness = bend(here) * above + v;
                const D curvature = L::sel(here < K(kneeNepers), K(2.0 * kneeCurve), K(0.0)) * above * above - v * held;
                const D square = steepness * steepness;
                return K(2.0) * miss * steepness * above / vmax(K(2.0) * square + miss * curvature, square);
            };
            const D step = stepFrom(at);
            at = at + step;
            const auto wide = lanes::vabs(step) * K(slope) > K(kFarNepers);
            if (L::any(wide)) at = at + L::sel(wide, stepFrom(at), K(0.0));
        }
        return vmax(L::sel(below, flat / volts, lanes::lanemath::exp(at - x)), K(1.0));
    }

    // One sample: `own` and `partner` are what the detectors read ahead of the gain (partner null: unlinked).
    template <class L, Solver Method>
    void advance(State<L>& s, typename L::D own, const typename L::D* partner) const noexcept
    {
        using D = typename L::D;
        using lanes::vmax; using lanes::vmin;
        const auto K = [](double x) noexcept { return L::d(x); };
        const auto rectified = [&](D x) noexcept { return L::sel(x < K(0.0), -x, x * K(asymmetry)); };
        D level = rectified(own);
        if (partner != nullptr) level = vmax(level, rectified(*partner));
        // (Ordered so that a level that is not a number reads as the ceiling, and leaves again.)
        level = vmin(K(kMaximumDrive), K(detectorGain) * level);
        D node = K(nodeKeeps) * s.node + K(nodeFromMemory) * s.memory;
        const D memory = K(memoryFromNode) * s.node + K(memoryKeeps) * s.memory;
        D volts = K(bias) + K(0.5) * (node + memory);
        const D x = lanes::lanemath::log(volts);
        D reduction = nepers<L>(x) - K(restNepers), gain = lanes::lanemath::exp(-reduction);
        const D need = K(threshold) + node;
        const auto charging = level * gain > need;
        if (L::any(charging))
        {
            const D over = L::sel(charging, level * gain / need, K(1.0));
            const D charge = K(2.0) * volts * (charged<L, Method>(over, volts, x, node) - K(1.0));
            const D room = vmax(K(maximumCharge) - memory - node, K(0.0));
            node = node + L::sel(charging, vmin(charge, room), K(0.0));
            volts = K(bias) + K(0.5) * (node + memory);
            const D landed = lanes::lanemath::log(volts);
            D after = nepers<L>(landed) - K(restNepers);
            if (chargeLoss != nullptr)
            {
                const D lost = L::sel(charging, L::map([this](double at) noexcept { return lostAt(at); }, after), K(0.0));
                if (L::any(lost > K(0.0)))   // (Where nothing is lost the next sample need not wait for the table.)
                {
                    node = node - lost;
                    after = nepers<L>(landed - K(0.5) * lost / volts) - K(restNepers);
                }
            }
            reduction = L::sel(charging, after, reduction);
            gain = L::sel(charging, lanes::lanemath::exp(-after), gain);
        }
        // Both capacitors empty: the gain is at rest until something charges them. (They only approach it.)
        const auto empty = !charging && node + memory < K(1.0e-9);
        s.node = L::sel(empty, K(0.0), node);
        s.memory = L::sel(empty, K(0.0), memory);
        s.reduction = L::sel(empty, K(0.0), reduction);
        s.gain = L::sel(empty, K(1.0), gain);
    }

    // V that a charging sample leaves the node short by, from the nepers of reduction it would land on. It can be more than
    // the sample brings, as on the reference: held to that, the reduction on 2:1 + 4:1 is off twice as far (0.22 dB rms).
    double lostAt(double nepersThen) const noexcept
    {
        constexpr double kStepsPerNeper = 80.0 * kDbPerNeper;
        const ChargeLoss& loss = *chargeLoss;
        const double at = std::clamp(nepersThen * kStepsPerNeper - 0.5, 0.0, static_cast<double>(loss.size() - 1) - 1.0e-6);
        const auto below = static_cast<size_t>(at);
        const double from = static_cast<double>(loss[below]), to = static_cast<double>(loss[below + 1]);
        return 1.0e-6 * (from + (at - static_cast<double>(below)) * (to - from));
    }

    // The share of a state charged under `from` that holds the same reduction here, so that another Ratio takes the
    // gain over where it stands.
    double takeOver(const Loop& from, double node, double memory) const noexcept
    {
        const double charge = 0.5 * (node + memory);
        if (!(charge > 0.0)) return 0.0;
        const double held = from.nepers<lanes::Lane1>(std::log(from.bias + charge)) - from.restNepers;
        if (!(held > 0.0)) return 0.0;
        const double sum = held + restNepers;
        const double x = sum < lineOffset ? std::sqrt(sum / kneeCurve) : (sum + lineOffset) / slope;
        return (std::exp(x) - bias) / charge;
    }

private:
    // What the Attack and Release positions do to the detector's gain together, beyond the product of their tables: read
    // on seven lines across Attack, linear between them, and 1 on both nominal lines.
    static double corner(const Ratio& r, double attack, double release) noexcept
    {
        constexpr std::array<double, 7> attacks{{0.075, 0.095, 0.25, 0.5, 0.75, 0.875, 1.0}};
        constexpr std::array<double, 5> releases{{0.0, 0.4, kNominalRelease, 0.85, 1.0}};
        constexpr size_t nominalAttack = 3, nominalRelease = 2;
        const auto place = [](const auto& nodes, double x, double& way) noexcept {
            size_t i = 0;
            while (i + 2 < nodes.size() && x > nodes[i + 1]) ++i;
            way = std::max(0.0, (x - nodes[i]) / (nodes[i + 1] - nodes[i]));
            return i;
        };
        double across = 0.0, along = 0.0;
        const size_t i = place(attacks, attack, across), j = place(releases, release, along);
        const auto on = [&](const std::array<float, 4>& line) noexcept {
            const auto at = [&](size_t k) noexcept {
                return k == nominalRelease ? 1.0 : static_cast<double>(line[k - (k > nominalRelease)]); };
            return at(j) + along * (at(j + 1) - at(j));
        };
        const auto line = [&](size_t k) noexcept { return k == nominalAttack ? 1.0 : on(r.corner[k - (k > nominalAttack)]); };
        return line(i) + across * (line(i + 1) - line(i));
    }

    // Both capacitors over one sample, as the exact solution of
    //     node' = -(release + toMemory) node + toMemory memory,   memory' = fromMemory (node - memory).
    void leak(double release, double toMemory, double fromMemory) noexcept
    {
        const double a = -(release + toMemory), b = toMemory, c = fromMemory, d = -fromMemory;
        const double mean = 0.5 * (a + d), half = 0.5 * (a - d), root = std::sqrt(half * half + b * c);
        const double decay = std::exp(mean * sampleSeconds), angle = root * sampleSeconds;
        const double even = decay * std::cosh(angle), odd = decay * std::sinh(angle) / root;
        nodeKeeps = even + half * odd;
        nodeFromMemory = b * odd;
        memoryFromNode = c * odd;
        memoryKeeps = even - half * odd;
    }
};
}
