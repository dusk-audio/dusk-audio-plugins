// Copyright (C) 2026 Dusk Audio, GNU GPL v3.0 or later (see repository LICENSE).
// FET BLUE's side-chain filter: the +3 dB/octave tilt its switch puts in the detector's path, ahead of the gain.
//
// Read off the reference on 2026-12-22: 31 tones from 20 Hz to 20 kHz, each against the flat detector gain that brings the
// loop to the same level. Three Ratios, two Attacks and two levels give one curve within 0.02 dB, and a ladder of four
// resistor-capacitor steps and one last zero runs through it within 0.01 dB. Where it sits was read off half cycles out of
// silence (2026-12-23): ahead of the gain they agree within 0.1 to 0.5% of the crest, behind it they were 5 to 23% off.
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>

namespace duskaudio
{
class FetSideChainFilter
{
public:
    static constexpr size_t kSteps = 4;

    // The memory of a channel: the ladder's steps, the input a sample ago, and what all of it adds to the next output.
    static constexpr size_t kMemory = kSteps + 2;

    // Exact poles. Each step's numerator meets the ladder at DC and at the top of the band, and the last zero, three taps,
    // meets the whole curve there and at 10 kHz too: within 0.02 dB of it everywhere from 88.2 kHz up. The sections run in
    // parallel, so that the loop around them waits for one multiplication.
    void setRate(double rate) noexcept
    {
        constexpr double pi = 3.14159265358979323846;
        const double topHz = std::min(0.5 * rate, 20000.0), middleHz = 0.5 * topHz;
        const auto away = [&](double hz) noexcept { return 1.0 - std::cos(2.0 * pi * hz / rate); };
        // |c0 + c1 z^-1|^2 at hz
        const auto power = [&](double c0, double c1, double hz) noexcept {
            return (c0 + c1) * (c0 + c1) - 2.0 * c0 * c1 * away(hz); };
        const auto wanted = [](const Step& s, double hz) noexcept {
            return (hz * hz + s.zeroHz * s.zeroHz) / (hz * hz + s.poleHz * s.poleHz); };

        std::array<double, kSteps> b0{}, b1{};
        const double topLeft = 1.0 + topHz * topHz / (kLastZeroHz * kLastZeroHz);
        double middleLeft = 1.0 + middleHz * middleHz / (kLastZeroHz * kLastZeroHz);
        for (size_t i = 0; i < kSteps; ++i)
        {
            const Step& s = kLadder[i];
            pole[i] = std::exp(-2.0 * pi * s.poleHz / rate);
            const double sum = s.zeroHz / s.poleHz * (1.0 - pole[i]);
            const double top = wanted(s, topHz) * power(1.0, -pole[i], topHz);
            const double product = (sum * sum - top) / (2.0 * away(topHz));
            b0[i] = 0.5 * (sum + std::sqrt(std::max(0.0, sum * sum - 4.0 * product)));
            b1[i] = sum - b0[i];
            middleLeft *= wanted(s, middleHz) * power(1.0, -pole[i], middleHz) / power(b0[i], b1[i], middleHz);
        }
        // t0 + t1 z^-1 + t2 z^-2: 1 at DC, and those powers at the two frequencies.
        const double middle1 = away(middleHz), middle2 = away(2.0 * middleHz), top1 = away(topHz), top2 = away(2.0 * topHz);
        const double scale = 1.0 / (middle1 * top2 - top1 * middle2);
        const double first = ((1.0 - middleLeft) * top2 - (1.0 - topLeft) * middle2) * scale;
        const double second = (middle1 * (1.0 - topLeft) - top1 * (1.0 - middleLeft)) * scale;
        const double nyquist = std::sqrt(std::max(0.0, 1.0 - 2.0 * first)), outer = 0.5 * (1.0 + nyquist);
        const double t0 = 0.5 * (outer + std::sqrt(std::max(0.0, outer * outer - 2.0 * second)));
        const double t1 = 0.5 * (1.0 - nyquist), t2 = outer - t0;

        // The cascade as a sum: one share a pole, and three taps for what is left.
        const double gain = std::pow(10.0, kGainDb / 20.0);
        const auto numerator = [&](double q) noexcept {   // at z^-1 = q
            double n = gain * (t0 + q * (t1 + q * t2));
            for (size_t i = 0; i < kSteps; ++i) n *= b0[i] + b1[i] * q;
            return n;
        };
        const auto whole = [&](double q) noexcept {
            double n = numerator(q);
            for (const double p : pole) n /= 1.0 - p * q;
            return n;
        };
        double atZero = whole(0.0), atDc = whole(1.0), atNyquist = whole(-1.0);
        now = atZero;
        for (size_t i = 0; i < kSteps; ++i)
        {
            share[i] = numerator(1.0 / pole[i]);
            for (size_t j = 0; j < kSteps; ++j)
                if (j != i) share[i] /= 1.0 - pole[j] / pole[i];
            atZero -= share[i];
            atDc -= share[i] / (1.0 - pole[i]);
            atNyquist -= share[i] / (1.0 + pole[i]);
        }
        last = 0.5 * (atDc - atNyquist);
        before = 0.5 * (atDc + atNyquist) - atZero;
    }

    template <class L>
    typename L::D process(std::array<typename L::D, kMemory>& memory, typename L::D x) const noexcept
    {
        auto& input1 = memory[kSteps];
        auto& carried = memory[kSteps + 1];
        const auto y = L::d(now) * x + carried;
        carried = L::d(last) * x + L::d(before) * input1;
        for (size_t i = 0; i < kSteps; ++i)
        {
            memory[i] = L::d(pole[i]) * (memory[i] + L::d(share[i]) * x);
            carried = carried + memory[i];
        }
        input1 = x;
        return y;
    }

private:
    struct Step { double zeroHz, poleHz; };
    static constexpr std::array<Step, kSteps> kLadder{{{7.00603, 17.8901}, {45.953, 120.33}, {313.987, 818.193},
                                                       {2125.07, 5662.74}}};
    static constexpr double kLastZeroHz = 16962.0, kGainDb = 15.32645;

    std::array<double, kSteps> pole{}, share{};
    double now = 1.0, last = 0.0, before = 0.0;
};
}
