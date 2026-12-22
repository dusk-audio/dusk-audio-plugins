// Copyright (C) 2026 Dusk Audio, GNU GPL v3.0 or later (see repository LICENSE).
// The feedback loop both FET modes run: one circuit, two sets of values (MultiCompFetCircuitTables.hpp).
//
//     u --x gain--> y --> the voice's colour, clamp and output stage (MultiCompModes)
//          ^        |
//          |        +--> full-wave rectifier --Attack resistor--> node capacitor <--> memory capacitor
//          +---------------------- gain law <---------------------- (half node, half memory)
//
// The rectifier reads y ahead of every curve in the audio path, so the reduction does not depend on the colour. Its
// voltage, `detectorGain` times the level less the threshold, charges the node through the Attack resistor while it
// stands above it. The node discharges through the Release resistor and shares its charge with a slower memory
// capacitor. The law turns half of each, over the ratio's bias, into decibels: a parabola across the knee and a line
// above it. A small resistance in series with the node adds the charging current's own voltage to it while it flows.
//
// Fitted on 2026-12-22 to recordings of the references alone: 1 kHz ladders, bursts and releases at 43 Attack and
// Release positions a Ratio. The envelope agrees within 0.003 to 0.03 dB rms everywhere but the two-button pairs' slow
// Attack stop. Every term is a part of the circuit except `conduction`: how much faster the Attack resistor charges
// while the law is still in its knee.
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

// One Ratio position at one setting of its knobs, for one length of step.
struct Loop
{
    static constexpr double kDbPerNeper = 8.685889638065036;
    // The loop steps at about this rate whatever rate the audio runs at, up to kMaximumSteps a sample.
    static constexpr double kStepRate = 192000.0;
    static constexpr int kMaximumSteps = 4;
    // How far the references' gain runs ahead of a step that applies its result to the sample it read. Half a step of
    // it is the step's own; the series resistance is the rest.
    static constexpr double kLeadSeconds = 4.6e-6;
    static constexpr double kConductionFloorDb = 2.0;
    // The node stops charging where it would hold this much reduction, and the detector at a voltage that full scale at
    // the hottest Input stays far below: a burst no converter can deliver then releases like the loudest that one can.
    static constexpr double kMaximumReductionDb = 60.0, kMaximumDrive = 1.0e5;

    static int stepsFor(double rate) noexcept
    {
        return std::clamp(static_cast<int>(std::lround(kStepRate / rate)), 1, kMaximumSteps);
    }

    // The knobs' own share: the detector's gain over its value at the nominal positions, which the colour reads too.
    double knobGain = 1.0;
    double detectorGain = 1.0, threshold = 1.0, bias = 1.0, asymmetry = 1.0, maximumNode = 1.0;
    double nodeKeeps = 1.0, nodeFromMemory = 0.0, memoryFromNode = 0.0, memoryKeeps = 1.0;
    double stepSeconds = 0.0, attackSeconds = 1.0, seriesSeconds = 0.0, conduction = 0.0, conductionTop = 1.0;
    double slope = 0.0, kneeNepers = 1.0, kneeCurve = 0.0, lineOffset = 0.0, restNepers = 0.0;
    int steps = 1;
    std::array<std::array<double, 3>, kMaximumSteps - 1> between{};

    // `thresholdGain` scales the detector alone.
    void set(const Ratio& r, bool attackDetent, double attack, double release, double thresholdGain, double rate) noexcept
    {
        attack = std::clamp(attack, 0.0, 1.0);
        release = std::clamp(release, 0.0, 1.0);
        // The slow stop is the first node by itself: on one of the voices it is a detent with a resistor of its own.
        const bool atStop = attack <= 0.0;
        const auto read = [&](const std::array<float, kAttackNodes.size()>& v) noexcept {
            return atStop ? static_cast<double>(v[0]) : readTable(kAttackNodes, v, attack, 1); };
        knobGain = read(r.attackGain) * readTable(kReleaseNodes, r.releaseGain, release) * corner(r, attackDetent, attack, release);
        detectorGain = r.detectorGain * knobGain * thresholdGain;
        threshold = bias = r.bias;
        asymmetry = r.asymmetry;
        attackSeconds = 1.0e-3 * read(r.attackMs);
        conduction = read(r.conduction);
        conductionTop = kConductionFloorDb + r.slopeDb;

        steps = stepsFor(rate);
        stepSeconds = 1.0 / (rate * steps);
        for (int i = 0; i + 1 < steps; ++i)
        {
            // The parabola through the last three samples, at x of a sample behind the newest.
            const double x = 1.0 - static_cast<double>(i + 1) / steps;
            between[static_cast<size_t>(i)] = {{0.5 * (1.0 - x) * (2.0 - x), x * (2.0 - x), 0.5 * x * (x - 1.0)}};
        }
        seriesSeconds = std::max(0.0, kLeadSeconds - 0.5 * stepSeconds);
        // The Release pot: a resistor that falls evenly over its middle and stands still at both ends.
        const double pot = 1.0 - std::clamp((release - 0.12) / 0.73, 0.0, 1.0) + 0.0646;
        leak(1.0 / (1.0415 * r.releaseScale * pot), r.toMemory, r.fromMemory);

        slope = r.slopeDb;
        kneeNepers = r.kneeDb / kDbPerNeper;
        kneeCurve = 0.5 * r.slopeDb / kneeNepers;
        lineOffset = 0.5 * r.slopeDb * kneeNepers;
        restNepers = nepers<lanes::Lane1>(bias);
        maximumNode = 2.0 * (std::pow(10.0, (kMaximumReductionDb / r.slopeDb + 0.5 * r.kneeDb) / 20.0) - bias);
    }

    // The law: nepers of reduction at a control voltage.
    template <class L>
    typename L::D nepers(typename L::D volts) const noexcept
    {
        const auto x = lanes::vmax(lanes::lanemath::log(volts), L::d(0.0));
        return L::sel(x < L::d(kneeNepers), L::d(kneeCurve) * x * x, L::d(slope) * x - L::d(lineOffset));
    }

    template <class L>
    struct State
    {
        typename L::D node, memory;       // V over the bias
        typename L::D gain, reduction;    // over the gain at rest: linear, and what is off it in nepers
    };

    // What the detectors read between the last two samples: at step `i` of `steps`, all but the last.
    template <class L>
    typename L::D readBetween(int i, typename L::D x, typename L::D x1, typename L::D x2) const noexcept
    {
        const auto& w = between[static_cast<size_t>(i)];
        return L::d(w[0]) * x + L::d(w[1]) * x1 + L::d(w[2]) * x2;
    }

    // One step: `own` and `partner` are what the detectors read ahead of the gain (partner null: unlinked).
    template <class L>
    void advance(State<L>& s, typename L::D own, const typename L::D* partner) const noexcept
    {
        using D = typename L::D;
        using lanes::vmax; using lanes::vmin;
        const auto K = [](double x) noexcept { return L::d(x); };
        const auto rectified = [&](D x) noexcept { return L::sel(x < K(0.0), -x, x * K(asymmetry)); };
        D level = rectified(own);
        if (partner != nullptr) level = vmax(level, rectified(*partner));
        // (Ordered so that a level that is not a number reads as the ceiling, and leaves again.)
        const D drive = vmin(K(kMaximumDrive), K(detectorGain) * level * s.gain - K(threshold));
        const auto charging = drive > s.node;
        D charge = K(0.0), lift = K(0.0);
        if (L::any(charging))
        {
            const D x = lanes::lanemath::log(K(bias) + K(0.5) * (s.node + s.memory));
            const D bend = vmin(vmax(x, K(0.0)) * K(1.0 / kneeNepers), K(1.0));
            const D eased = K(1.0) + K(conduction) * (K(conductionTop) / (K(kConductionFloorDb) + K(slope) * bend) - K(1.0));
            const D seconds = K(attackSeconds) / eased + K(seriesSeconds);
            const D over = L::sel(charging, drive - s.node, K(0.0));
            charge = (K(1.0) - lanes::lanemath::exp(K(-stepSeconds) / seconds)) * over;
            lift = K(seriesSeconds) / seconds * over;
        }
        const D node = vmin(K(nodeKeeps) * s.node + K(nodeFromMemory) * s.memory + charge, K(maximumNode));
        const D memory = K(memoryFromNode) * s.node + K(memoryKeeps) * s.memory;
        // Both capacitors empty: the gain is at rest until something charges them. (They only approach it.)
        const auto empty = !charging && node + memory < K(1.0e-9);
        s.node = L::sel(empty, K(0.0), node);
        s.memory = L::sel(empty, K(0.0), memory);
        if (L::all(empty))
        {
            s.gain = K(1.0);
            s.reduction = K(0.0);
            return;
        }
        s.reduction = nepers<L>(K(bias) + K(0.5) * (s.node + s.memory) + lift) - K(restNepers);
        s.gain = lanes::lanemath::exp(-s.reduction);
    }

    // The share of a state charged under `from` that holds the same reduction here, so that another Ratio takes the
    // gain over where it stands.
    double takeOver(const Loop& from, double node, double memory) const noexcept
    {
        const double charge = 0.5 * (node + memory);
        if (!(charge > 0.0)) return 0.0;
        const double held = from.nepers<lanes::Lane1>(from.bias + charge) - from.restNepers;
        if (!(held > 0.0)) return 0.0;
        const double sum = held + restNepers;
        const double x = sum < lineOffset ? std::sqrt(sum / kneeCurve) : (sum + lineOffset) / slope;
        return (std::exp(x) - bias) / charge;
    }

private:
    // What the Attack and Release positions do to the detector's gain together, beyond the product of their tables:
    // measured at the corners, 1 on both nominal lines.
    static double corner(const Ratio& r, bool attackDetent, double attack, double release) noexcept
    {
        constexpr std::array<double, 5> attacks{{0.0, 0.25, 0.5, 0.75, 1.0}}, releases{{0.0, 0.4, kNominalRelease, 0.85, 1.0}};
        const auto at = [&](size_t i, size_t j) noexcept {
            return i == 2 || j == 2 ? 1.0 : static_cast<double>(r.cornerGain[i - (i > 2)][j - (j > 2)]); };
        const auto place = [](const std::array<double, 5>& nodes, double x, double& way) noexcept {
            size_t i = 0;
            while (i < 3 && x > nodes[i + 1]) ++i;
            way = (x - nodes[i]) / (nodes[i + 1] - nodes[i]);
            return i;
        };
        // A detent's corners are its own.
        if (attackDetent && attack > 0.0) attack = std::max(attack, attacks[1]);
        double across = 0.0, along = 0.0;
        const size_t i = place(attacks, attack, across), j = place(releases, release, along);
        const auto row = [&](size_t k) noexcept { return at(k, j) + along * (at(k, j + 1) - at(k, j)); };
        return row(i) + across * (row(i + 1) - row(i));
    }

    // Both capacitors over one step, as the exact solution of
    //     node' = -(release + toMemory) node + toMemory memory,   memory' = fromMemory (node - memory).
    void leak(double release, double toMemory, double fromMemory) noexcept
    {
        const double a = -(release + toMemory), b = toMemory, c = fromMemory, d = -fromMemory;
        const double mean = 0.5 * (a + d), half = 0.5 * (a - d), root = std::sqrt(half * half + b * c);
        const double decay = std::exp(mean * stepSeconds), angle = root * stepSeconds;
        const double even = decay * std::cosh(angle), odd = decay * std::sinh(angle) / root;
        nodeKeeps = even + half * odd;
        nodeFromMemory = b * odd;
        memoryFromNode = c * odd;
        memoryKeeps = even - half * odd;
    }
};
}
