// Copyright (C) 2026 Dusk Audio, GNU GPL v3.0 or later (see repository LICENSE).
// FET BLACK's output stage ahead of OUTPUT: what the gain element and the amplifier behind it make of the signal.
//
// With x the gain's product over the level the loop holds it to, held within [-lowest, highest], it hands on
//
//     x + c2 x^2 + c3 x^3 + .. + c7 x^7
//
// and all of it, the ends too, follows the reduction, as fast as that moves. One curve serves every Ratio: the single
// buttons rest `kAllAbove` dB down it, All at its start, and so plays that much louder below the threshold. The ceilings
// rise until 2.4 dB of reduction (All's by 1.4 dB, the single buttons' by 0.6), sink again and stay: that is heard of an
// onset far over them.
//
// Read off recordings of the reference on 2026-12-23: single 100 and 400 Hz cycles and 1 kHz bursts out of silence, both
// ways up, from far under to four times over the ceilings at 80 settings of its knobs, and the settled harmonics of
// 100 Hz, 1 kHz and 5 kHz tones at 35 more, up to 42 dB of reduction, all fitted together. The waveforms agree within
// 0.11 to 0.28% (rms, of each crest), the settled harmonics within 0.08%.
#pragma once

#include <array>
#include <cstddef>

namespace duskaudio::fetBlackBend
{
inline constexpr double kAllAbove = 1.2;
// The level each Ratio brings to the curve, 4:1 to All.
inline constexpr std::array<double, 5> kLevels{{1.0101, 1.0528, 1.0680, 1.1114, 0.8452}};
inline constexpr std::size_t kPowers = 6, kValues = kPowers + 2;   // c2..c7 and the two ends

struct Row { double reductionDb; std::array<double, kPowers> powers; double lowest, highest; };
// By the single buttons' reduction in dB.
inline constexpr std::array<Row, 31> kRows{{
    {-1.2, {{-0.019477, -0.019727, 0.0027252, 9.5385e-05, 1.1605e-06, -2.7195e-05}}, 3.1330, 3.6029},
    {-0.8, {{-0.01472, -0.025021, 0.0014393, 0.00095266, 6.9137e-05, -6.3266e-05}}, 3.1330, 3.7939},
    {-0.4, {{-0.01215, -0.029354, 0.00078426, 0.0013812, 9.0601e-05, -6.5667e-05}}, 3.1560, 3.8390},
    {0.0, {{-0.010482, -0.029825, 0.0016507, 0.00099398, -1.364e-05, -2.776e-05}}, 3.2530, 4.0552},
    {0.4, {{-0.0095367, -0.031011, 0.0011259, 0.00064194, 1.2086e-05, 1.8311e-06}}, 3.5990, 4.0175},
    {0.8, {{-0.0089082, -0.031824, 0.00095346, 0.00080135, 1.4115e-05, -6.4267e-06}}, 3.5780, 4.1184},
    {1.6, {{-0.0080307, -0.032294, 0.00084739, 0.00087153, 2.4103e-05, -1.5083e-05}}, 3.5780, 4.2589},
    {2.4, {{-0.007289, -0.032185, 0.00084905, 0.00068278, 1.8454e-05, -4.0697e-06}}, 3.3900, 4.1838},
    {3.6, {{-0.0062382, -0.032264, 0.00097046, 0.00075811, 1.7519e-05, -1.5307e-05}}, 3.3550, 4.4361},
    {4.8, {{-0.00506, -0.032415, 0.00094741, 0.00079101, 1.7726e-05, -1.8298e-05}}, 3.2940, 4.5040},
    {6.0, {{-0.0037481, -0.031898, 0.00085193, 0.00077407, 2.9492e-05, -2.0321e-05}}, 3.2940, 4.4470},
    {7.6, {{-0.0018596, -0.031427, 0.00097048, 0.00083992, 1.0847e-05, -2.1174e-05}}, 3.2940, 4.2662},
    {9.2, {{1.0718e-05, -0.029825, 0.0011301, 0.00072706, -8.123e-06, -1.4655e-05}}, 3.4060, 3.8819},
    {10.8, {{0.0020655, -0.028879, 0.00062549, 0.00083484, 3.6114e-05, -2.0822e-05}}, 3.4870, 3.7774},
    {12.8, {{0.0046578, -0.027499, 0.0019675, 0.0010893, -9.6245e-05, -4.198e-05}}, 3.1980, 3.6968},
    {15.2, {{0.008238, -0.020522, 0.0002678, 0.00052919, 8.9342e-05, -4.145e-05}}, 3.1280, 3.3437},
    {17.5, {{0.011434, -0.014132, 0.0014155, 0.00022331, -2.2382e-05, -6.1066e-05}}, 2.8800, 3.1966},
    {19.5, {{0.014801, -0.0082718, 0.0012026, 0.00032229, 3.1183e-05, -0.0001497}}, 2.7490, 3.2200},
    {21.5, {{0.019005, -0.0017252, -0.0018895, 3.5133e-05, 0.00039969, -0.00019102}}, 2.7490, 3.0390},
    {23.0, {{0.022922, -0.00027255, 0.0034274, -0.00018843, -0.00037016, -0.00014362}}, 2.7490, 3.0390},
    {24.5, {{0.028855, 0.0037976, -0.0018764, 8.4119e-05, 0.00028274, -0.00024732}}, 2.7620, 3.0390},
    {26.0, {{0.035105, -0.00094379, -0.0017531, 0.0015283, 0.00019767, -0.00030769}}, 2.7620, 3.0930},
    {27.5, {{0.040682, -0.0023632, -0.0018645, 0.0015353, 0.00017384, -0.00029036}}, 2.6000, 2.6310},
    {29.0, {{0.0439, -0.0024646, -0.0012166, 0.0032568, -0.00013861, -0.00073082}}, 2.3140, 2.5480},
    {30.5, {{0.044336, 0.00062221, -0.00292, 0.0035791, 0.00055712, -0.0010916}}, 2.2810, 2.5480},
    {32.0, {{0.044515, 0.0040346, -0.0054915, 0.005905, 0.0022082, -0.0010481}}, 1.8990, 2.5480},
    {33.5, {{0.047072, 0.0068122, -0.0057619, -0.0026488, 0.0040699, -0.00063197}}, 1.8490, 3.2590},
    {35.0, {{0.048542, 0.010818, -0.004611, -0.0050498, 0.0046688, -0.00028425}}, 1.7270, 1.6970},
    {36.5, {{0.052026, 0.017567, -0.012988, -0.024803, 0.00053227, -0.00013447}}, 1.7270, 1.6630},
    {38.5, {{0.055855, 0.021128, -0.018946, -0.025155, 0.00050594, -0.00013522}}, 1.6510, 1.6630},
    {42.0, {{0.05371, 0.019642, -0.004363, -0.025108, 0.00054525, -0.00013509}}, 1.6510, 1.6630}
}};

// The powers, `lowest` and `highest` at even steps from the first row to the last: a cubic between the rows, whose slope
// at each is that of the parabola through it and its neighbours. Read straight between the steps.
inline constexpr double kStepsPerDb = 5.0;
inline constexpr std::size_t kSteps = static_cast<std::size_t>((kRows.back().reductionDb - kRows.front().reductionDb) * kStepsPerDb + 0.5);
using Values = std::array<double, kValues>;
constexpr std::array<Values, kSteps + 1> gridOf(const std::array<Row, kRows.size()>& rows)
{
    const auto value = [&rows](std::size_t k, std::size_t v) {
        return v < kPowers ? rows[k].powers[v] : v == kPowers ? rows[k].lowest : rows[k].highest; };
    const auto width = [&rows](std::size_t k) { return rows[k + 1].reductionDb - rows[k].reductionDb; };
    const auto chord = [&](std::size_t k, std::size_t v) { return (value(k + 1, v) - value(k, v)) / width(k); };
    const auto slope = [&](std::size_t k, std::size_t v) {
        if (k == 0) return chord(0, v);
        if (k + 1 == rows.size()) return chord(k - 1, v);
        return (chord(k - 1, v) * width(k) + chord(k, v) * width(k - 1)) / (width(k - 1) + width(k));
    };
    std::array<Values, kSteps + 1> grid{};
    std::size_t k = 0;
    for (std::size_t i = 0; i <= kSteps; ++i)
    {
        const double at = rows[0].reductionDb + static_cast<double>(i) / kStepsPerDb;
        while (k + 2 < rows.size() && at > rows[k + 1].reductionDb) ++k;
        const double h = width(k), t = (at - rows[k].reductionDb) / h, u = 1.0 - t;
        for (std::size_t v = 0; v < kValues; ++v)
            grid[i][v] = value(k, v) * (1.0 + 2.0 * t) * u * u + value(k + 1, v) * t * t * (3.0 - 2.0 * t)
                + h * t * u * (slope(k, v) * u - slope(k + 1, v) * t);
    }
    return grid;
}
inline constexpr auto kGrid = gridOf(kRows);
static_assert(kRows.front().reductionDb == -kAllAbove);
}
