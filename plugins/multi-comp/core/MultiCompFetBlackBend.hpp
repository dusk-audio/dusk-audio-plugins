// Copyright (C) 2026 Dusk Audio, GNU GPL v3.0 or later (see repository LICENSE).
// FET BLACK's output stage ahead of OUTPUT: what the gain element and the amplifier behind it make of the signal.
//
// With x the gain's product over the level the loop holds it to, held within [-lowest, highest], it hands on
//
//     x + c2 x^2 + c3 x^3 + .. + c7 x^7
//
// and all of it, the ends too, follows the reduction, as fast as that moves. One curve serves every Ratio: the single
// buttons rest `kAllAbove` dB down it, All at its start, and so plays that much louder below the threshold.
//
// The ends hold x, not the output, because the negative side is past its crest there: at All's rest it comes to 2.41 at
// x = -3.23, falls back to 2.32 at -3.65 and stands dead still beyond. The positive side rises to 2.74 at 3.56 and stops.
// Both held levels swing with All's reduction, by 6% and 3% to either side: up near 1.6 dB (the reference's 2.51 and
// 2.90), down near 6 dB (2.23 and 2.75), up again, and they are the same at every overdrive. The rows keep them within
// 1.1% rms, 2.5% at worst. All this is heard where a hit clips before the gain has come down: cut off at the crest, bass
// and kick at All with Attack slow were up to 4.2 dB off in one treble band.
//
// Fitted (2026-12-24) to 87 renders of the reference at 48 kHz, 52 of them at All: pulses, music and bright sounds of our
// own, with a quiet second tone on the other channel telling the reduction at every sample. Read straight off 697,000
// samples first, then fitted to the waveform with every band's error weighed against what is masked there. The samples lie
// 0.00013 off (median) up to |x| = 0.5, 0.001 between 1 and 2, 0.005 to 0.009 beyond. From 19.6 dB of reduction up the
// curve within |x| = 0.4 is the one read on 2026-12-23 off the settled harmonics of 100 Hz, 1 kHz and 5 kHz tones: third
// harmonics 70 dB down are finer than the samples show. Above 30 dB nothing measured passes |x| = 1.5, and the shape beyond
// is kept near that at 29 dB.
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
inline constexpr std::array<Row, 54> kRows{{
    {-1.2, {{-0.019396, -0.018386, 0.0026704, -0.00024468, 5.1577e-06, -5.3114e-06}}, 3.6527, 3.5585},
    {-1.0, {{-0.016666, -0.022348, 0.0021858, -3.1909e-05, 6.9472e-06, 2.5472e-06}}, 3.8190, 3.6655},
    {-0.8, {{-0.01472, -0.02521, 0.0018854, 0.00024995, 3.4282e-06, -1.3037e-06}}, 3.9179, 3.8250},
    {-0.6, {{-0.013184, -0.027279, 0.0016245, 0.00034322, 7.6067e-06, 5.37e-06}}, 3.9517, 3.8658},
    {-0.4, {{-0.012059, -0.028665, 0.0014913, 0.00049474, 1.5374e-06, -8.3741e-07}}, 3.9108, 4.0092},
    {-0.2, {{-0.011224, -0.029691, 0.001356, 0.00049372, 5.5622e-06, 5.6275e-06}}, 3.9123, 4.0072},
    {0.0, {{-0.010566, -0.030377, 0.0012876, 0.00054672, 3.9288e-06, 6.3207e-06}}, 3.9107, 4.0462},
    {0.2, {{-0.010033, -0.03102, 0.0011727, 0.00064753, 6.9493e-06, -5.9969e-07}}, 4.1217, 4.0955},
    {0.4, {{-0.0096546, -0.031283, 0.0012739, 0.00053072, -5.1566e-06, 8.3015e-06}}, 4.2267, 4.1288},
    {0.6, {{-0.0092525, -0.031673, 0.0010652, 0.00062708, 1.1356e-05, 1.6324e-06}}, 4.3081, 4.1679},
    {0.8, {{-0.0089639, -0.031928, 0.0011432, 0.00064724, 2.3601e-06, 1.859e-06}}, 4.2894, 4.1853},
    {1.2, {{-0.0084584, -0.032236, 0.0010709, 0.0005914, 6.3947e-06, 4.3194e-06}}, 4.2518, 4.2039},
    {1.6, {{-0.0080887, -0.032456, 0.0011027, 0.00062161, -3.5355e-06, 1.4908e-06}}, 4.2596, 4.2428},
    {2.0, {{-0.0076649, -0.032652, 0.0010338, 0.00061881, 7.9734e-06, 2.4726e-06}}, 4.3309, 4.2406},
    {2.4, {{-0.0073376, -0.032687, 0.001056, 0.00056177, 2.5286e-06, 3.5263e-06}}, 4.4813, 4.2332},
    {3.0, {{-0.0068037, -0.032796, 0.0010525, 0.00058921, 3.6346e-08, 1.2315e-06}}, 4.6127, 4.2569},
    {3.6, {{-0.0062362, -0.032768, 0.001024, 0.00053504, 6.6808e-06, 2.8528e-06}}, 4.5708, 4.2433},
    {4.8, {{-0.0051208, -0.032673, 0.0010939, 0.00054884, -4.5997e-06, 4.9415e-07}}, 4.3666, 4.1983},
    {6.0, {{-0.0037284, -0.032402, 0.0010073, 0.00055884, 5.9656e-06, 3.8863e-07}}, 4.2605, 4.1254},
    {7.6, {{-0.0018566, -0.031902, 0.00096955, 0.00065416, 2.9558e-06, -4.0422e-06}}, 4.0848, 4.0095},
    {9.2, {{5.0434e-05, -0.030949, 0.00093973, 0.00069355, 3.1922e-06, -4.3999e-06}}, 3.8671, 3.8684},
    {10.8, {{0.002083, -0.029373, 0.00089112, 0.00063514, 5.6185e-06, -7.2352e-07}}, 3.6961, 3.7385},
    {12.8, {{0.0047919, -0.026433, 0.00092181, 0.00048097, 3.6959e-06, 1.8468e-06}}, 3.5479, 3.5610},
    {15.2, {{0.0081675, -0.020899, 0.00099573, 4.6453e-05, 1.427e-05, 1.0672e-05}}, 3.3428, 3.3465},
    {17.6, {{0.011589, -0.013996, 0.0011022, -0.00041287, 2.1501e-05, -1.8568e-06}}, 3.2530, 3.1825},
    {19.6, {{0.014993, -0.0078066, 0.0010831, -0.00084596, 4.4587e-05, -7.5479e-06}}, 3.1414, 3.0446},
    {20.4, {{0.016375, -0.0049076, 0.001024, -0.0011866, 5.3374e-05, 3.9102e-06}}, 3.0926, 3.0011},
    {21.2, {{0.017958, -0.0022419, 0.00091064, -0.0014741, 6.6411e-05, 1.2912e-05}}, 3.0439, 2.9575},
    {22.0, {{0.020052, -0.00096126, 0.0009383, -0.0013702, 4.8735e-05, -2.754e-06}}, 2.9841, 2.9152},
    {22.8, {{0.022542, -0.00047037, 0.0010759, -0.0010494, 4.1749e-06, -3.1146e-05}}, 2.9133, 2.8740},
    {23.6, {{0.025256, 0.001748, 0.00077573, -0.0015244, 1.3669e-05, 1.8451e-05}}, 2.8367, 2.8292},
    {24.4, {{0.028232, 0.0040305, 0.00015864, -0.0021378, 6.4004e-05, 8.8219e-05}}, 2.7580, 2.7832},
    {25.2, {{0.031555, 0.0022406, -0.00016525, -0.001413, 1.8295e-05, 5.9329e-05}}, 2.6780, 2.7407},
    {26.0, {{0.034947, -0.00072246, -0.00040107, -0.00022513, -5.5271e-05, -1.1887e-05}}, 2.5976, 2.6994},
    {26.8, {{0.03817, -0.0018011, -0.00093612, 8.1202e-05, -6.7847e-05, 3.092e-06}}, 2.5193, 2.6598},
    {27.6, {{0.040902, -0.0022277, -0.00123, 0.00011407, -0.00010762, 4.5072e-05}}, 2.4411, 2.6201},
    {28.4, {{0.042934, -0.0023775, -0.0013987, -0.00010362, -0.00015294, 0.00014906}}, 2.3680, 2.5798},
    {29.2, {{0.044119, -0.0017326, -0.0014809, -0.00049181, -0.00011683, 0.00027202}}, 2.2964, 2.5388},
    {30.0, {{0.044286, -3.4563e-05, -0.0019813, -0.00078811, 0.00024335, 0.00038652}}, 2.2293, 2.4961},
    {30.8, {{0.044223, 0.0019402, -0.0022965, -0.0011323, 0.00041867, 0.00044072}}, 2.1637, 2.4525},
    {31.6, {{0.044005, 0.004072, -0.0022236, -0.0012217, 6.6535e-05, 0.00025517}}, 2.1025, 2.4063},
    {32.4, {{0.044714, 0.0054766, -0.0025262, -0.0012872, -0.00014095, 0.000203}}, 2.0436, 2.3581},
    {33.2, {{0.046311, 0.0062004, -0.0029401, -0.0015292, -0.00030342, 0.0003465}}, 1.9871, 2.3079},
    {34.0, {{0.047404, 0.0078261, -0.003085, -0.0025412, -0.00060525, 0.00057511}}, 1.9323, 2.2557},
    {34.8, {{0.048219, 0.01013, -0.0032477, -0.0040949, -0.0010198, 0.00085393}}, 1.8792, 2.2016},
    {35.6, {{0.049651, 0.012431, -0.0055465, -0.0046743, -0.00066677, 0.00091452}}, 1.8277, 2.1450},
    {36.4, {{0.051454, 0.014704, -0.0095068, -0.0050169, 0.00032743, 0.00088768}}, 1.7767, 2.0876},
    {37.2, {{0.053185, 0.016425, -0.012663, -0.0046685, 0.00065486, 0.0011738}}, 1.7265, 2.0289},
    {38.0, {{0.054785, 0.017709, -0.015041, -0.0039289, 0.00058482, 0.0015826}}, 1.6766, 1.9697},
    {38.8, {{0.055712, 0.018499, -0.015742, -0.003711, 0.00027889, 0.0020811}}, 1.6267, 1.9105},
    {39.6, {{0.055722, 0.018625, -0.014218, -0.0044318, 0.00019902, 0.0024059}}, 1.5769, 1.8507},
    {40.4, {{0.055111, 0.018215, -0.010832, -0.0051839, -0.00066649, 0.0029797}}, 1.5272, 1.7910},
    {41.2, {{0.054261, 0.017623, -0.0066033, -0.0060159, -0.0020418, 0.0037946}}, 1.4775, 1.7313},
    {42.0, {{0.053574, 0.017209, -0.0026896, -0.0070384, -0.0035162, 0.0048404}}, 1.4278, 1.6716}
}};

// The powers, `lowest` and `highest` at even steps from the first row to the last, straight between the rows. Read straight
// between the steps, each of which has the way to the next with it.
inline constexpr double kStepsPerDb = 5.0;
inline constexpr std::size_t kSteps = static_cast<std::size_t>((kRows.back().reductionDb - kRows.front().reductionDb) * kStepsPerDb + 0.5);
using Values = std::array<double, kValues>;
struct Step { Values here, rise; };
constexpr std::array<Step, kSteps + 1> gridOf(const std::array<Row, kRows.size()>& rows)
{
    const auto value = [&rows](std::size_t k, std::size_t v) {
        return v < kPowers ? rows[k].powers[v] : v == kPowers ? rows[k].lowest : rows[k].highest; };
    std::array<Step, kSteps + 1> grid{};
    std::size_t k = 0;
    for (std::size_t i = 0; i <= kSteps; ++i)
    {
        const double at = rows[0].reductionDb + static_cast<double>(i) / kStepsPerDb;
        while (k + 2 < rows.size() && at > rows[k + 1].reductionDb) ++k;
        const double t = (at - rows[k].reductionDb) / (rows[k + 1].reductionDb - rows[k].reductionDb);
        for (std::size_t v = 0; v < kValues; ++v)
            grid[i].here[v] = value(k, v) * (1.0 - t) + value(k + 1, v) * t;
    }
    for (std::size_t i = 0; i < kSteps; ++i)
        for (std::size_t v = 0; v < kValues; ++v) grid[i].rise[v] = grid[i + 1].here[v] - grid[i].here[v];
    return grid;
}
inline constexpr auto kGrid = gridOf(kRows);
static_assert(kRows.front().reductionDb == -kAllAbove);
}
