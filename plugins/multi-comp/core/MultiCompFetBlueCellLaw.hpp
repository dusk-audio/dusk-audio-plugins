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
// The values of one side, then of the other, then `level`. `kDetector` is what of `kMore` the detector reads at Attack's
// slow stop.
enum : std::size_t { kSlope, kMore, kSquare, kMoreSquare, kDetector, kSide, kLevel = 2 * kSide, kValues };
using Values = std::array<float, kValues>;

struct Knot { float reductionDb; Values values; };
inline constexpr std::array<Knot, 71> kKnots{{
    {-1.90f, {{0.4417f, 0.4965f, 0.3162f, 0.0561f, 0.0211f, 0.1684f, 0.5565f, 0.3796f, 0.1715f, 0.0046f, -0.0161f}}},
    {-1.75f, {{0.2346f, 0.0098f, 0.0363f, -0.3417f, 0.0156f, -0.0165f, 0.0247f, 0.1904f, -0.2056f, 0.0025f, 0.0046f}}},
    {-1.60f, {{0.2553f, 0.0263f, 0.0532f, -0.3641f, 0.0102f, 0.0015f, 0.0331f, 0.2195f, -0.2013f, 0.0004f, 0.0034f}}},
    {-1.40f, {{0.2581f, 0.0367f, 0.0201f, -0.3606f, 0.0031f, -0.0037f, 0.0648f, 0.1776f, -0.2858f, -0.0022f, 0.0032f}}},
    {-1.20f, {{0.2669f, 0.0531f, 0.0224f, -0.3454f, -0.0038f, 0.0114f, 0.0303f, 0.1656f, -0.0988f, -0.0048f, 0.0022f}}},
    {-1.00f, {{0.2563f, 0.1183f, 0.0428f, -0.3881f, -0.0106f, 0.0034f, 0.0500f, 0.2015f, -0.0058f, -0.0074f, 0.0015f}}},
    {-0.80f, {{0.2676f, 0.1442f, 0.0242f, -0.4393f, -0.0172f, 0.0263f, 0.0858f, 0.1587f, -0.1662f, -0.0099f, 0.0016f}}},
    {-0.63f, {{0.2591f, 0.0926f, -0.0294f, -0.3016f, -0.0227f, 0.0181f, 0.0905f, 0.1664f, -0.0248f, -0.0120f, 0.0006f}}},
    {-0.45f, {{0.2228f, 0.0626f, -0.0398f, -0.2260f, -0.0334f, 0.0657f, 0.1201f, 0.0553f, -0.2579f, -0.0121f, 0.0005f}}},
    {-0.30f, {{0.1838f, 0.0045f, -0.0347f, -0.1330f, -0.0476f, 0.0512f, 0.0833f, 0.0624f, -0.1480f, -0.0100f, 0.0004f}}},
    {-0.15f, {{0.1317f, -0.0420f, -0.0366f, -0.0343f, -0.0616f, 0.0369f, 0.0708f, 0.0588f, -0.1503f, -0.0079f, 0.0005f}}},
    {0.00f, {{0.0862f, -0.0700f, -0.0223f, -0.0446f, -0.0753f, 0.0323f, 0.0563f, -0.0080f, -0.0766f, -0.0059f, 0.0006f}}},
    {0.13f, {{0.0505f, -0.1062f, -0.0172f, 0.0072f, -0.1128f, 0.0185f, 0.0279f, 0.0252f, -0.1399f, -0.0071f, 0.0013f}}},
    {0.27f, {{0.0188f, -0.1063f, -0.0127f, -0.0213f, -0.1526f, -0.0050f, 0.0847f, 0.0209f, -0.1117f, -0.0084f, 0.0011f}}},
    {0.53f, {{0.0104f, -0.1128f, -0.0079f, -0.0943f, -0.2248f, 0.1283f, 0.1590f, -0.1075f, -0.4919f, -0.0108f, 0.0031f}}},
    {0.87f, {{-0.0324f, -0.1880f, 0.0137f, -0.0130f, -0.2639f, 0.0963f, 0.0458f, -0.0976f, -0.3495f, -0.0056f, 0.0042f}}},
    {1.31f, {{-0.0732f, -0.2515f, 0.0153f, 0.0210f, -0.3037f, -0.0483f, -0.0748f, -0.0142f, -0.1393f, -0.0340f, 0.0037f}}},
    {1.95f, {{-0.0936f, -0.2980f, 0.0180f, 0.0477f, -0.3444f, -0.0825f, -0.1111f, -0.0049f, -0.1496f, -0.1494f, 0.0044f}}},
    {3.01f, {{-0.1053f, -0.3431f, 0.0285f, 0.0602f, -0.3607f, -0.0765f, -0.1530f, -0.0173f, -0.1225f, -0.1887f, 0.0061f}}},
    {4.49f, {{-0.1128f, -0.3937f, 0.0310f, 0.0830f, -0.3651f, -0.1081f, -0.2312f, 0.0001f, -0.0438f, -0.1864f, 0.0063f}}},
    {5.79f, {{-0.1048f, -0.4071f, 0.0337f, 0.0833f, -0.3598f, -0.0840f, -0.2537f, -0.0200f, -0.0277f, -0.1989f, 0.0066f}}},
    {6.89f, {{-0.0932f, -0.4162f, 0.0336f, 0.0852f, -0.3464f, -0.0932f, -0.2864f, -0.0138f, -0.0012f, -0.2143f, 0.0059f}}},
    {7.89f, {{-0.0720f, -0.4118f, 0.0294f, 0.0798f, -0.3375f, -0.1087f, -0.3148f, -0.0045f, 0.0251f, -0.2277f, 0.0050f}}},
    {8.85f, {{-0.0533f, -0.4066f, 0.0271f, 0.0726f, -0.3302f, -0.1271f, -0.3405f, 0.0087f, 0.0521f, -0.2391f, 0.0037f}}},
    {9.81f, {{-0.0238f, -0.3844f, 0.0218f, 0.0562f, -0.2979f, -0.1319f, -0.3464f, 0.0146f, 0.0573f, -0.2516f, 0.0029f}}},
    {10.81f, {{0.0085f, -0.3539f, 0.0195f, 0.0284f, -0.2599f, -0.1144f, -0.3390f, 0.0029f, 0.0401f, -0.2641f, 0.0025f}}},
    {11.87f, {{0.0463f, -0.3208f, 0.0128f, -0.0084f, -0.2431f, -0.1040f, -0.3343f, 0.0044f, 0.0268f, -0.2547f, 0.0014f}}},
    {12.99f, {{0.1022f, -0.2793f, -0.0041f, -0.0636f, -0.2229f, -0.0856f, -0.3369f, -0.0092f, 0.0262f, -0.2293f, 0.0004f}}},
    {14.15f, {{0.1140f, -0.2379f, 0.0085f, -0.1215f, -0.1808f, -0.0669f, -0.3024f, -0.0213f, -0.0306f, -0.1993f, 0.0002f}}},
    {15.35f, {{0.1665f, -0.1759f, -0.0128f, -0.2024f, -0.1251f, -0.0983f, -0.3108f, 0.0114f, -0.0047f, -0.1681f, -0.0013f}}},
    {16.51f, {{0.1997f, -0.1202f, -0.0090f, -0.2730f, -0.1022f, -0.0320f, -0.2534f, -0.0503f, -0.1024f, -0.1629f, -0.0019f}}},
    {17.61f, {{0.2328f, -0.0895f, -0.0084f, -0.3042f, -0.1032f, -0.0427f, -0.2630f, -0.0307f, -0.0875f, -0.1761f, -0.0026f}}},
    {18.63f, {{0.2651f, -0.0268f, -0.0390f, -0.4175f, -0.0946f, -0.0959f, -0.2535f, 0.0036f, -0.1105f, -0.1883f, -0.0020f}}},
    {19.59f, {{0.3109f, 0.0225f, -0.0327f, -0.4839f, -0.0375f, -0.1040f, -0.2298f, 0.0378f, -0.1488f, -0.1792f, -0.0034f}}},
    {20.47f, {{0.2871f, 0.0040f, -0.0030f, -0.3857f, 0.0095f, -0.1290f, -0.2383f, 0.0390f, -0.1200f, -0.1717f, -0.0041f}}},
    {21.31f, {{0.3104f, 0.0381f, -0.0071f, -0.4082f, 0.0428f, -0.1468f, -0.2250f, 0.0807f, -0.1478f, -0.1728f, -0.0037f}}},
    {22.09f, {{0.4182f, 0.1563f, -0.0365f, -0.6632f, 0.0630f, 0.0138f, -0.0644f, -0.1245f, -0.6375f, -0.1819f, -0.0038f}}},
    {22.83f, {{0.2642f, -0.0049f, 0.0873f, -0.1811f, 0.0805f, -0.2517f, -0.2973f, 0.2139f, 0.0374f, -0.1899f, -0.0037f}}},
    {23.55f, {{0.4396f, 0.1517f, -0.0475f, -0.4073f, 0.0962f, -0.1001f, -0.1564f, -0.0123f, -0.3318f, -0.1969f, -0.0034f}}},
    {24.23f, {{0.4749f, 0.2034f, -0.0366f, -0.5006f, 0.1132f, -0.1258f, -0.1441f, 0.0628f, -0.3263f, -0.2038f, -0.0036f}}},
    {24.89f, {{0.4896f, 0.2348f, -0.0355f, -0.5258f, 0.1399f, -0.1698f, -0.1363f, 0.1600f, -0.4231f, -0.2125f, -0.0041f}}},
    {25.53f, {{0.4663f, 0.2027f, -0.0119f, -0.3006f, 0.1639f, -0.2016f, -0.1582f, 0.2158f, -0.3390f, -0.2203f, -0.0043f}}},
    {26.15f, {{0.4747f, 0.2129f, 0.0290f, -0.2143f, 0.1855f, -0.2102f, -0.1809f, 0.2108f, -0.2074f, -0.2273f, -0.0044f}}},
    {26.77f, {{0.4964f, 0.2220f, 0.0105f, -0.0521f, 0.2056f, -0.2065f, -0.1852f, 0.2178f, -0.1330f, -0.2338f, -0.0042f}}},
    {27.37f, {{0.4296f, 0.1886f, 0.1695f, 0.2044f, 0.2238f, -0.1665f, -0.1367f, 0.0794f, -0.3890f, -0.2397f, -0.0043f}}},
    {27.95f, {{0.4820f, 0.2602f, 0.1088f, -0.1184f, 0.2402f, -0.2537f, -0.1840f, 0.3053f, -0.2237f, -0.2450f, -0.0045f}}},
    {28.52f, {{0.5171f, 0.2656f, 0.0644f, -0.0100f, 0.2402f, -0.2418f, -0.1985f, 0.2667f, -0.1413f, -0.2450f, -0.0044f}}},
    {29.07f, {{0.5482f, 0.2707f, 0.0062f, 0.0808f, 0.2402f, -0.2391f, -0.2165f, 0.2510f, -0.0677f, -0.2450f, -0.0044f}}},
    {29.63f, {{0.4814f, 0.2199f, 0.2423f, 0.4958f, 0.2402f, -0.1939f, -0.1984f, 0.1023f, -0.2422f, -0.2450f, -0.0043f}}},
    {30.17f, {{0.4743f, 0.2531f, 0.3567f, 0.4410f, 0.2402f, -0.2021f, -0.2226f, 0.0601f, -0.0172f, -0.2450f, -0.0040f}}},
    {30.71f, {{0.5776f, 0.3372f, 0.0691f, -0.0124f, 0.2402f, -0.2683f, -0.2749f, 0.2412f, 0.2550f, -0.2450f, -0.0048f}}},
    {31.23f, {{0.4978f, 0.3037f, 0.3753f, 0.2994f, 0.2402f, -0.2244f, -0.2329f, 0.0527f, -0.1089f, -0.2450f, -0.0048f}}},
    {31.75f, {{0.5900f, 0.3635f, 0.1031f, 0.0261f, 0.2402f, -0.3156f, -0.2867f, 0.3371f, 0.2558f, -0.2450f, -0.0048f}}},
    {32.27f, {{0.5197f, 0.3077f, 0.3798f, 0.5737f, 0.2402f, -0.2561f, -0.2608f, 0.0626f, -0.0255f, -0.2450f, -0.0051f}}},
    {32.77f, {{0.6400f, 0.3889f, 0.0214f, 0.1670f, 0.2402f, -0.3372f, -0.3286f, 0.2901f, 0.4560f, -0.2450f, -0.0054f}}},
    {33.27f, {{0.5784f, 0.3945f, 0.3238f, 0.4913f, 0.2402f, -0.2777f, -0.2778f, 0.0102f, -0.0370f, -0.2450f, -0.0060f}}},
    {33.77f, {{0.5906f, 0.4585f, 0.4591f, 0.3217f, 0.2402f, -0.2897f, -0.3087f, -0.0650f, 0.2290f, -0.2450f, -0.0063f}}},
    {34.27f, {{0.7040f, 0.5138f, 0.0630f, -0.0200f, 0.2402f, -0.4082f, -0.3484f, 0.3571f, 0.4860f, -0.2450f, -0.0067f}}},
    {34.76f, {{0.7332f, 0.5419f, 0.0503f, -0.0975f, 0.2402f, -0.4324f, -0.3368f, 0.4074f, 0.2680f, -0.2450f, -0.0076f}}},
    {35.25f, {{0.7778f, 0.5856f, 0.0299f, -0.1103f, 0.2402f, -0.4552f, -0.3509f, 0.4386f, 0.1994f, -0.2450f, -0.0084f}}},
    {35.73f, {{0.6889f, 0.5942f, 0.5982f, 0.2326f, 0.2402f, -0.3912f, -0.3503f, -0.0171f, -0.0440f, -0.2450f, -0.0083f}}},
    {36.21f, {{0.8355f, 0.6576f, 0.1420f, -0.1796f, 0.2402f, -0.5056f, -0.3927f, 0.3490f, 0.2844f, -0.2450f, -0.0089f}}},
    {36.69f, {{0.8911f, 0.6545f, 0.0244f, -0.0688f, 0.2402f, -0.5485f, -0.3909f, 0.4994f, -0.0058f, -0.2450f, -0.0096f}}},
    {37.17f, {{0.8027f, 0.6349f, 0.6966f, 0.3417f, 0.2402f, -0.5024f, -0.4298f, 0.0687f, -0.2373f, -0.2450f, -0.0085f}}},
    {37.65f, {{0.9523f, 0.6473f, 0.2042f, 0.1531f, 0.2402f, -0.6077f, -0.4901f, 0.4206f, 0.0770f, -0.2450f, -0.0090f}}},
    {38.11f, {{0.9085f, 0.6724f, 0.5821f, 0.2574f, 0.2402f, -0.5381f, -0.5265f, -0.1791f, -0.0267f, -0.2450f, -0.0086f}}},
    {38.57f, {{0.9489f, 0.6994f, 0.5879f, 0.2496f, 0.2402f, -0.5650f, -0.5454f, -0.3000f, -0.0807f, -0.2450f, -0.0078f}}},
    {39.05f, {{0.9873f, 0.7444f, 0.4996f, 0.2183f, 0.2402f, -0.6145f, -0.5478f, -0.2735f, -0.0799f, -0.2450f, -0.0064f}}},
    {39.50f, {{1.0294f, 0.7563f, 0.3942f, 0.1846f, 0.2402f, -0.6775f, -0.5649f, -0.2130f, -0.0602f, -0.2450f, -0.0043f}}},
    {40.40f, {{1.1915f, 0.5685f, 0.2146f, 0.1080f, 0.2402f, -0.7771f, -0.5909f, -0.1286f, -0.0397f, -0.2450f, -0.0054f}}},
    {42.00f, {{1.3076f, 0.2001f, -0.0831f, -0.0212f, 0.2402f, -0.7797f, -0.5570f, 0.0307f, -0.0029f, -0.2450f, -0.0094f}}}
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

// What the detector's part of the bend leaves of each unit of the same sample.
inline float detectorBend(float x, float reductionDb, float excess) noexcept
{
    return 1.0f + std::max(excess * std::abs(x) * Place(reductionDb)(kDetector + (x < 0.0f ? kSide : 0)), kFloor);
}
} // namespace duskaudio::fetBlueCell
