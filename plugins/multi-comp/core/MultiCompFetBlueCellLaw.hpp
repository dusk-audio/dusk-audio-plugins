// Copyright (C) 2026 Dusk Audio, GNU GPL v3.0 or later (see repository LICENSE).
// FET BLUE's gain element: how it bends the signal it turns down.
//
// With x its output, in the unit of the amplifier behind it (FetBlueVoice::amplifier), it hands on
//
//     x (1 + level + a (slope + square a)),     a = |x|,
//
// with a `slope` and a `square` for each side. All follow the reduction, and each has a part that goes with the knobs'
// gain over the one at which the ratio network does not load the circuit (`excess`), the gain that also lowers the
// amplifier's ceiling. None has the element switched out.
//
// The reference's curves are straight lines between fixed reductions, and turn there: a slow low note whose gain passes
// one of them leaves a click 40 to 60 dB below it, each time, at the same reduction for every Ratio, Attack and Release.
// The knots from 0.27 dB up are those (read off two low tones rising over 10 s at 50 settings, within 0.02 dB); below, the
// curve turns faster than they can be told apart. Reductions count from the 4:1 button's gain at rest: a pair of buttons
// that rests 1.8 dB higher stands 1.8 dB further up the curves.
//
// The values were read off recordings of the reference on 2026-12-23, all together: half cycles and bursts out of
// silence, onsets out of reduction, settled harmonics, the two rising tones, and 24 s of programme-like material at 60
// random settings, every audible band of which counted alike.
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>

namespace duskaudio::fetBlueCell
{
// The values of one side, then of the other, then `level`.
enum : std::size_t { kSlope, kMore, kSquare, kMoreSquare, kSide, kLevel = 2 * kSide, kValues };
using Values = std::array<float, kValues>;

struct Knot { float reductionDb; Values values; };
inline constexpr std::array<Knot, 71> kKnots{{
    {-1.90f, {{0.0091f, 0.4307f, 0.2054f, 0.1072f, -0.1318f, 0.2680f, 0.1365f, -0.4285f, -0.0031f}}},
    {-1.75f, {{0.2489f, 0.0193f, 0.0305f, -0.3510f, 0.0053f, 0.0360f, 0.1699f, -0.2194f, 0.0010f}}},
    {-1.60f, {{0.2609f, 0.0134f, 0.0277f, -0.3276f, 0.0194f, 0.0285f, 0.1607f, -0.2136f, 0.0016f}}},
    {-1.40f, {{0.2700f, 0.0220f, 0.0260f, -0.3552f, 0.0188f, 0.0370f, 0.1766f, -0.2498f, 0.0002f}}},
    {-1.20f, {{0.2835f, 0.0144f, 0.0121f, -0.3325f, 0.0281f, 0.0344f, 0.1479f, -0.2362f, -0.0002f}}},
    {-1.00f, {{0.2704f, 0.0183f, 0.0361f, -0.3287f, 0.0040f, 0.0270f, 0.2045f, -0.1336f, 0.0009f}}},
    {-0.80f, {{0.2852f, 0.0135f, 0.0039f, -0.3434f, 0.0288f, 0.0282f, 0.1499f, -0.1497f, 0.0019f}}},
    {-0.63f, {{0.2551f, -0.0305f, -0.0105f, -0.3027f, 0.0033f, 0.0289f, 0.1780f, -0.1638f, 0.0027f}}},
    {-0.45f, {{0.2221f, -0.0832f, -0.0337f, -0.1993f, 0.0412f, 0.0367f, 0.1158f, -0.2758f, 0.0035f}}},
    {-0.30f, {{0.1900f, -0.1196f, -0.0407f, -0.1891f, 0.0410f, 0.0179f, 0.0578f, -0.2270f, 0.0023f}}},
    {-0.15f, {{0.1337f, -0.1665f, -0.0345f, -0.0911f, 0.0186f, -0.0023f, 0.1093f, -0.2628f, 0.0030f}}},
    {0.00f, {{0.0900f, -0.1952f, -0.0196f, -0.0713f, 0.0229f, -0.0289f, 0.0221f, -0.2094f, 0.0029f}}},
    {0.13f, {{0.0624f, -0.2154f, -0.0250f, -0.0505f, 0.0144f, -0.0480f, 0.0599f, -0.2095f, 0.0028f}}},
    {0.27f, {{0.0225f, -0.2379f, -0.0127f, 0.0035f, -0.0005f, -0.0655f, 0.0222f, -0.1596f, 0.0038f}}},
    {0.53f, {{0.0136f, -0.2292f, -0.0112f, -0.0276f, 0.1274f, -0.0115f, -0.0835f, -0.3935f, 0.0058f}}},
    {0.87f, {{-0.0297f, -0.2553f, 0.0077f, 0.0030f, 0.0917f, -0.0624f, -0.0804f, -0.3053f, 0.0059f}}},
    {1.31f, {{-0.0694f, -0.2932f, 0.0115f, 0.0433f, -0.0440f, -0.1575f, -0.0147f, -0.1270f, 0.0044f}}},
    {1.95f, {{-0.0923f, -0.3065f, 0.0194f, 0.0602f, -0.0793f, -0.1870f, -0.0077f, -0.0899f, 0.0048f}}},
    {3.01f, {{-0.1004f, -0.3058f, 0.0237f, 0.0565f, -0.0657f, -0.2078f, -0.0227f, -0.0833f, 0.0058f}}},
    {4.49f, {{-0.1080f, -0.3081f, 0.0245f, 0.0600f, -0.1020f, -0.2246f, -0.0052f, -0.0368f, 0.0054f}}},
    {5.79f, {{-0.1012f, -0.3001f, 0.0301f, 0.0564f, -0.0779f, -0.2249f, -0.0215f, -0.0648f, 0.0059f}}},
    {6.89f, {{-0.0916f, -0.2934f, 0.0302f, 0.0521f, -0.0886f, -0.2328f, -0.0162f, -0.0475f, 0.0054f}}},
    {7.89f, {{-0.0714f, -0.2809f, 0.0267f, 0.0386f, -0.1056f, -0.2370f, -0.0067f, -0.0350f, 0.0044f}}},
    {8.85f, {{-0.0541f, -0.2701f, 0.0253f, 0.0289f, -0.1263f, -0.2341f, 0.0071f, -0.0278f, 0.0031f}}},
    {9.81f, {{-0.0261f, -0.2499f, 0.0203f, 0.0096f, -0.1332f, -0.2240f, 0.0160f, -0.0384f, 0.0025f}}},
    {10.81f, {{0.0017f, -0.2223f, 0.0235f, -0.0223f, -0.1199f, -0.2132f, 0.0076f, -0.0560f, 0.0027f}}},
    {11.87f, {{0.0423f, -0.1965f, 0.0100f, -0.0501f, -0.1107f, -0.1892f, 0.0112f, -0.0917f, 0.0016f}}},
    {12.99f, {{0.0914f, -0.1613f, -0.0017f, -0.0983f, -0.1000f, -0.1871f, -0.0045f, -0.0881f, 0.0013f}}},
    {14.15f, {{0.1052f, -0.1311f, 0.0148f, -0.1340f, -0.0793f, -0.1601f, -0.0139f, -0.1357f, 0.0008f}}},
    {15.35f, {{0.1682f, -0.0956f, -0.0303f, -0.1725f, -0.1017f, -0.1650f, 0.0121f, -0.1122f, -0.0015f}}},
    {16.51f, {{0.1890f, -0.0582f, -0.0034f, -0.2259f, -0.0461f, -0.1427f, -0.0444f, -0.1640f, -0.0005f}}},
    {17.61f, {{0.2261f, -0.0322f, -0.0234f, -0.2511f, -0.0561f, -0.1422f, -0.0320f, -0.1593f, -0.0016f}}},
    {18.63f, {{0.2669f, 0.0103f, -0.0472f, -0.3159f, -0.1001f, -0.1453f, 0.0162f, -0.1340f, -0.0026f}}},
    {19.59f, {{0.3085f, 0.0325f, -0.0597f, -0.3381f, -0.1122f, -0.1531f, 0.0323f, -0.1172f, -0.0031f}}},
    {20.47f, {{0.2826f, 0.0257f, -0.0178f, -0.2989f, -0.1402f, -0.1681f, 0.0582f, -0.0879f, -0.0037f}}},
    {21.31f, {{0.3149f, 0.0570f, -0.0317f, -0.3422f, -0.1460f, -0.1573f, 0.0742f, -0.1230f, -0.0044f}}},
    {22.09f, {{0.4050f, 0.1349f, -0.0521f, -0.5001f, -0.0016f, -0.0888f, -0.1271f, -0.3125f, -0.0027f}}},
    {22.83f, {{0.2727f, 0.0299f, 0.0631f, -0.1933f, -0.2436f, -0.2386f, 0.2019f, 0.1083f, -0.0058f}}},
    {23.55f, {{0.4387f, 0.1584f, -0.0767f, -0.4756f, -0.1014f, -0.1680f, -0.0193f, -0.1292f, -0.0041f}}},
    {24.23f, {{0.4780f, 0.2172f, -0.0850f, -0.5801f, -0.1293f, -0.1407f, 0.0789f, -0.1703f, -0.0052f}}},
    {24.89f, {{0.4884f, 0.2380f, -0.0641f, -0.5892f, -0.1728f, -0.1557f, 0.1554f, -0.1196f, -0.0057f}}},
    {25.53f, {{0.4653f, 0.2183f, -0.0158f, -0.4766f, -0.1976f, -0.1792f, 0.1868f, -0.0577f, -0.0062f}}},
    {26.15f, {{0.4786f, 0.2265f, 0.0036f, -0.4251f, -0.2072f, -0.1871f, 0.1998f, -0.0517f, -0.0063f}}},
    {26.77f, {{0.5026f, 0.2542f, -0.0212f, -0.4714f, -0.2017f, -0.1750f, 0.1976f, -0.1148f, -0.0063f}}},
    {27.37f, {{0.4258f, 0.2322f, 0.1890f, -0.3156f, -0.1656f, -0.1646f, 0.0738f, -0.2031f, -0.0059f}}},
    {27.95f, {{0.4910f, 0.2614f, 0.0644f, -0.4306f, -0.2468f, -0.1987f, 0.2598f, -0.0629f, -0.0063f}}},
    {28.52f, {{0.5188f, 0.2934f, 0.0516f, -0.4834f, -0.2411f, -0.1941f, 0.2543f, -0.1005f, -0.0061f}}},
    {29.07f, {{0.5499f, 0.2977f, -0.0144f, -0.3731f, -0.2312f, -0.2046f, 0.1839f, -0.0422f, -0.0063f}}},
    {29.63f, {{0.4887f, 0.2467f, 0.1811f, 0.0944f, -0.1777f, -0.1902f, -0.0204f, -0.1471f, -0.0066f}}},
    {30.17f, {{0.4837f, 0.2611f, 0.2733f, 0.1586f, -0.1962f, -0.1975f, -0.0024f, -0.0377f, -0.0066f}}},
    {30.71f, {{0.5777f, 0.3156f, 0.0036f, -0.0535f, -0.2691f, -0.2881f, 0.2122f, 0.4833f, -0.0071f}}},
    {31.23f, {{0.4994f, 0.2777f, 0.3177f, 0.3357f, -0.2209f, -0.2225f, 0.0054f, -0.0584f, -0.0074f}}},
    {31.75f, {{0.5980f, 0.3367f, 0.0214f, 0.0830f, -0.3063f, -0.2302f, 0.2925f, -0.0833f, -0.0080f}}},
    {32.27f, {{0.5178f, 0.3195f, 0.3828f, 0.3083f, -0.2545f, -0.2208f, 0.0568f, -0.2307f, -0.0080f}}},
    {32.77f, {{0.6382f, 0.4197f, 0.0530f, -0.2041f, -0.3355f, -0.2413f, 0.3249f, -0.1282f, -0.0089f}}},
    {33.27f, {{0.5705f, 0.4177f, 0.3653f, 0.1222f, -0.2848f, -0.2137f, 0.0780f, -0.5330f, -0.0089f}}},
    {33.77f, {{0.5913f, 0.4489f, 0.4479f, 0.1577f, -0.2939f, -0.2496f, -0.0225f, -0.2750f, -0.0091f}}},
    {34.27f, {{0.7104f, 0.4852f, 0.0342f, 0.0310f, -0.4046f, -0.2965f, 0.3798f, 0.0331f, -0.0099f}}},
    {34.76f, {{0.7312f, 0.4815f, 0.0613f, 0.2346f, -0.4369f, -0.3115f, 0.4707f, 0.0264f, -0.0105f}}},
    {35.25f, {{0.7699f, 0.4927f, 0.0691f, 0.5619f, -0.4647f, -0.3385f, 0.5260f, 0.0870f, -0.0109f}}},
    {35.73f, {{0.7073f, 0.4888f, 0.4993f, 1.0550f, -0.3875f, -0.3602f, 0.0311f, 0.0007f, -0.0117f}}},
    {36.21f, {{0.8444f, 0.5388f, 0.0740f, 0.8865f, -0.4996f, -0.3788f, 0.3577f, 0.1381f, -0.0118f}}},
    {36.69f, {{0.8735f, 0.5911f, 0.0686f, 0.6643f, -0.5565f, -0.4060f, 0.5348f, 0.0923f, -0.0111f}}},
    {37.17f, {{0.7961f, 0.6341f, 0.6879f, 0.7873f, -0.5027f, -0.4755f, 0.1241f, -0.0364f, -0.0109f}}},
    {37.65f, {{0.9351f, 0.6701f, 0.1947f, 0.3606f, -0.6315f, -0.5603f, 0.6059f, 0.6099f, -0.0102f}}},
    {38.11f, {{0.8848f, 0.7301f, 0.6718f, 0.4370f, -0.5358f, -0.6091f, -0.1060f, 0.5697f, -0.0112f}}},
    {38.57f, {{0.9241f, 0.7901f, 0.6640f, 0.3426f, -0.5651f, -0.6500f, -0.1587f, 0.5906f, -0.0106f}}},
    {39.05f, {{0.9480f, 0.8505f, 0.6397f, 0.2913f, -0.6132f, -0.6691f, -0.1280f, 0.5371f, -0.0090f}}},
    {39.50f, {{0.9796f, 0.8763f, 0.6744f, 0.3171f, -0.6577f, -0.7068f, -0.1545f, 0.4158f, -0.0071f}}},
    {40.40f, {{1.2123f, 0.6400f, 0.4469f, 0.2157f, -0.7274f, -0.7530f, -0.2343f, 0.1554f, -0.0084f}}},
    {42.00f, {{1.3339f, 0.0552f, 0.0239f, 0.0274f, -0.8386f, -1.0770f, -0.2361f, -0.2134f, -0.0138f}}}
}};

// Which knot a reduction stands above: the last one at or below each step of a tenth of a dB, closer than any two knots.
inline constexpr float kStepsPerDb = 10.0f, kFirst = kKnots.front().reductionDb, kLast = kKnots.back().reductionDb;
inline constexpr std::size_t kSteps = static_cast<std::size_t>((kLast - kFirst) * kStepsPerDb) + 1;
inline constexpr std::array<std::uint8_t, kSteps> kBelow = [] {
    std::array<std::uint8_t, kSteps> below{};
    std::size_t k = 0;
    for (std::size_t i = 0; i < kSteps; ++i)
    {
        while (k + 2 < kKnots.size() && kKnots[k + 1].reductionDb <= kFirst + static_cast<float>(i) / kStepsPerDb) ++k;
        below[i] = static_cast<std::uint8_t>(k);
    }
    return below;
}();
static_assert([] {
    for (std::size_t k = 1; k < kKnots.size(); ++k)
        if (kKnots[k].reductionDb - kKnots[k - 1].reductionDb < 1.1f / kStepsPerDb) return false;
    return kKnots.size() < 256;
}());

// Where a reduction stands: between two knots, and how far on the way.
struct Place
{
    const Values *low, *high;
    float way;

    explicit Place(float reductionDb) noexcept
    {
        const float at = std::min(std::max(reductionDb, kFirst), kLast);
        std::size_t k = kBelow[std::min(static_cast<std::size_t>((at - kFirst) * kStepsPerDb), kSteps - 1)];
        if (k + 2 < kKnots.size() && at >= kKnots[k + 1].reductionDb) ++k;
        const Knot &below = kKnots[k], &above = kKnots[k + 1];
        low = &below.values;
        high = &above.values;
        way = (at - below.reductionDb) / (above.reductionDb - below.reductionDb);
    }
    float operator()(std::size_t v) const noexcept { return (*low)[v] + way * ((*high)[v] - (*low)[v]); }
};

// No bend takes more than this share of a sample away. (A signal on its own stays far inside it.)
inline constexpr float kFloor = -0.6f;

// One sample behind the element: `x` its output, `reductionDb` from the 4:1 button's gain at rest. A larger sample never
// comes out smaller: past a top of its polynomial the element stands at that top, as the reference's flat crests do.
inline float bend(float x, float reductionDb, float excess) noexcept
{
    const Place at(reductionDb);
    const std::size_t side = x < 0.0f ? kSide : 0;
    const float unit = 1.0f + at(kLevel);
    const float slope = at(side + kSlope) + excess * at(side + kMore), square = at(side + kSquare) + excess * at(side + kMoreSquare);
    const auto bent = [&](float size) noexcept { return size * (unit + size * (slope + size * square)); };
    const float size = std::abs(x);
    float y = std::max(bent(size), size * (1.0f + kFloor));
    constexpr float noTopBelow = 0.5f;   // at any gain, whatever the knobs ask
    if (size > noTopBelow)
    {
        // The first size at which the slope, unit + 2 slope size + 3 square size^2, is nothing.
        const float root = slope * slope - 3.0f * square * unit;
        const float under = root > 0.0f ? std::sqrt(root) - slope : 0.0f;
        if (under * size > unit) y = std::max(y, bent(unit / under));
    }
    return std::copysign(y, x);
}
} // namespace duskaudio::fetBlueCell
