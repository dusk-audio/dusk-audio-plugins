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
// 0.14 to 0.21% (rms, of each crest), the settled harmonics within -90 dBc for the single buttons and -86 dBc for All up to 18 dB of reduction, -85 dBc up to 35.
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
inline constexpr std::array<Row, 26> kRows{{
    {-1.2, {{-0.019547, -0.018235, 0.0027623, -0.0003607, -2.0157e-06, 1.7909e-06}}, 3.6561, 3.5526},
    {-0.8, {{-0.014918, -0.021907, 0.0015871, 0.00025848, 5.5874e-05, -2.739e-05}}, 3.5604, 3.7274},
    {-0.4, {{-0.012186, -0.027658, 0.0011254, 0.00092615, 5.4875e-05, -3.9782e-05}}, 3.4459, 3.9944},
    {0.0, {{-0.010559, -0.029285, 0.0011641, 0.00095916, 2.6505e-05, -2.8547e-05}}, 3.7716, 3.9826},
    {0.4, {{-0.0094468, -0.029429, 0.0010575, 0.0002754, 1.5185e-05, 2.0349e-05}}, 3.9294, 3.9837},
    {0.8, {{-0.008895, -0.031097, 0.0010498, 0.0006292, 1.1124e-05, 8.2358e-07}}, 4.0607, 4.1072},
    {1.6, {{-0.0082049, -0.030857, 0.0011494, 0.00043738, 2.9479e-07, 8.9024e-06}}, 3.9033, 4.1655},
    {2.4, {{-0.0073401, -0.030343, 0.00103, 0.00028645, 6.4137e-06, 1.3409e-05}}, 4.0371, 4.1783},
    {3.6, {{-0.0063079, -0.029592, 0.00095843, 0.00010132, 1.5136e-05, 1.8356e-05}}, 4.2467, 4.1199},
    {4.8, {{-0.005089, -0.031373, 0.0010752, 0.0004917, 3.3743e-06, -8.9557e-07}}, 4.2549, 4.1831},
    {6.0, {{-0.0038219, -0.029851, 0.0011101, 0.00023084, 8.2017e-07, 9.9216e-06}}, 4.1172, 4.1127},
    {7.6, {{-0.0018808, -0.029452, 0.00098792, 0.00038346, 1.0195e-05, 2.6102e-06}}, 3.9360, 3.9624},
    {9.2, {{-0.00026673, -0.024729, 0.0011622, -0.0005854, -7.6467e-06, 5.6472e-05}}, 3.6696, 3.7844},
    {10.8, {{0.0020139, -0.028252, 0.0009943, 0.00069768, 3.3073e-06, -1.4648e-05}}, 3.4396, 3.7964},
    {12.8, {{0.0046064, -0.027072, 0.0014906, 0.00099738, -4.4527e-05, -3.8974e-05}}, 3.4159, 3.6554},
    {15.2, {{0.0079055, -0.018213, 0.001189, -0.00027104, -3.3951e-06, 1.4838e-05}}, 3.3550, 3.3284},
    {18.0, {{0.012123, -0.012707, 0.0021634, 0.00016792, -0.00010848, -7.6588e-05}}, 3.0649, 3.4657},
    {20.5, {{0.016399, -0.0029449, 0.0017685, -0.00088346, -6.7597e-05, -6.4451e-05}}, 3.0587, 3.4835},
    {22.5, {{0.021284, -0.0010492, 0.0026048, -0.00010705, -0.00021812, -0.00015162}}, 3.1900, 3.2977},
    {24.5, {{0.028561, 0.0048917, 0.00099557, -0.00098198, -0.00014121, -0.00011938}}, 3.2488, 3.3418},
    {26.5, {{0.037077, -0.0018236, 0.0012048, 0.0017504, -0.00033713, -0.00031793}}, 3.3169, 3.4252},
    {29.0, {{0.043762, -0.0024158, 0.00011914, 0.0030183, -0.00082974, -0.00065461}}, 3.3890, 3.5335},
    {32.0, {{0.04341, 0.0050399, 0.0067174, 5.5426e-05, -0.0033702, -0.00054731}}, 3.4527, 3.6307},
    {35.0, {{0.048251, 0.011409, -0.0015262, -0.0099447, -0.0046876, -0.00045974}}, 3.4899, 3.6857},
    {38.0, {{0.053975, 0.017408, -0.0074345, -0.010125, -0.0047123, -0.00045962}}, 3.4901, 3.6860},
    {42.0, {{0.054467, 0.018043, -0.0065735, -0.01015, -0.0047089, -0.00045962}}, 3.4901, 3.6860}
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
