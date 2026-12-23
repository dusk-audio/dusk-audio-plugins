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
// 100 Hz, 1 kHz and 5 kHz tones at 25 more, all fitted together. The waveforms agree within 0.09 to 0.25% (rms, of each
// crest), the settled harmonics within -90 dBc for the single buttons and -83 dBc for All.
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
inline constexpr std::array<Row, 20> kRows{{
    {-1.2, {{-0.019512, -0.018139, 0.0027425, -0.00036548, -1.8822e-06, 2.3224e-06}}, 3.6643, 3.5616},
    {-0.8, {{-0.015068, -0.019975, 0.0018284, -0.00030161, 2.7463e-05, 8.4236e-06}}, 3.7389, 3.6858},
    {-0.4, {{-0.012269, -0.024074, 0.0013005, 4.4103e-05, 3.2633e-05, 1.0647e-05}}, 3.8318, 3.8044},
    {0.0, {{-0.010564, -0.027687, 0.0010748, 0.0004323, 3.2173e-05, 2.1755e-06}}, 3.9413, 3.9061},
    {0.4, {{-0.0094974, -0.030525, 0.0010024, 0.00059097, 2.0093e-05, 3.8431e-06}}, 4.0490, 4.0059},
    {0.8, {{-0.0088395, -0.030654, 0.0009992, 0.00054754, 1.5361e-05, 4.8033e-06}}, 4.1370, 4.0868},
    {1.6, {{-0.008126, -0.030604, 0.0010041, 0.00042184, 1.1081e-05, 9.145e-06}}, 4.2355, 4.1437},
    {2.4, {{-0.0073278, -0.030234, 0.00095326, 0.00027805, 1.3591e-05, 1.3735e-05}}, 4.2992, 4.1599},
    {3.6, {{-0.0063083, -0.029583, 0.00097376, 0.00012426, 1.296e-05, 1.748e-05}}, 4.3161, 4.1294},
    {4.8, {{-0.0050879, -0.029251, 0.0009803, 6.8878e-05, 1.3074e-05, 1.7901e-05}}, 4.2792, 4.0858},
    {6.0, {{-0.0038258, -0.028047, 0.00098495, -8.9573e-05, 1.1873e-05, 2.3814e-05}}, 4.1788, 4.0223},
    {7.6, {{-0.0018876, -0.02621, 0.00094838, -0.00036189, 1.5851e-05, 3.9296e-05}}, 3.9823, 3.9186},
    {9.2, {{-0.00040949, -0.024654, 0.0010841, -0.00046124, 1.9005e-06, 4.5412e-05}}, 3.7902, 3.8120},
    {10.8, {{0.0020034, -0.025556, 0.0010418, -8.8035e-05, 4.2621e-07, 3.2678e-05}}, 3.6309, 3.6938},
    {12.8, {{0.0045777, -0.02214, 0.0011918, -0.00040881, -1.5794e-05, 4.8951e-05}}, 3.4704, 3.5286},
    {15.2, {{0.0077186, -0.015926, 0.0013423, -0.00098235, -1.687e-05, 6.3953e-05}}, 3.3094, 3.3305},
    {18.0, {{0.01223, -0.010137, 0.0015492, -0.0011031, -2.5653e-05, 3.6193e-05}}, 3.1750, 3.1336},
    {21.2, {{0.017068, 6.0131e-05, 0.0016699, -0.001334, -3.8261e-05, -3.6857e-05}}, 3.0950, 2.9775},
    {26.8, {{0.038827, -0.0010522, -0.00067866, -0.00059023, -7.8397e-05, -3.629e-05}}, 3.0808, 2.9385},
    {34.8, {{0.051233, 0.0044778, -0.0022586, -0.00040932, -0.00010556, -3.5889e-05}}, 3.0773, 2.9298}
}};

// The powers, `lowest` and `highest` at even steps from the first row to the last: a cubic between the rows, whose slope
// at each is that of the parabola through it and its neighbours. Read straight between the steps.
inline constexpr std::size_t kSteps = 180;
inline constexpr double kStepsPerDb = 5.0;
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
