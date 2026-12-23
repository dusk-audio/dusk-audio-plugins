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
// random settings and as much again at the slow stop, every audible band of which counted alike.
#pragma once

#include "MultiCompLanes.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>

namespace duskaudio
{
struct FetBlueKnot
{
    struct Side { float slope, more, square, moreSquare; };   // `more` and `moreSquare`: what goes with the excess
    float reductionDb;
    Side positive, negative;
    float level;
};

class FetBlueElement
{
public:
    void setExcess(float excess) noexcept
    {
        for (std::size_t k = 0; k < stretches.size(); ++k)
        {
            const auto ends = [&](const FetBlueKnot::Side FetBlueKnot::* side) noexcept {
                const FetBlueKnot &from = kKnots[k], &to = kKnots[k + 1];
                const auto at = [&](const FetBlueKnot& knot) noexcept {
                    const FetBlueKnot::Side& s = knot.*side;
                    return Values{s.slope + excess * s.more, s.square + excess * s.moreSquare, 1.0f + knot.level, knot.reductionDb};
                };
                Stretch stretch{at(from), at(to)};
                for (std::size_t v = 0; v < kStart; ++v)
                    stretch.perDb[v] = (stretch.perDb[v] - stretch.at[v]) / (to.reductionDb - from.reductionDb);
                stretch.perDb[kStart] = 0.0f;
                return stretch;
            };
            stretches[k] = {ends(&FetBlueKnot::positive), ends(&FetBlueKnot::negative)};
        }
    }

    // One sample behind the element: `x` its output, `reductionDb` from the 4:1 button's gain at rest. A larger sample
    // never comes out smaller: past a top of its polynomial the element stands at that top, as the reference's flat crests do.
    template <class L>
    typename L::F bend(typename L::F x, typename L::F reductionDb) const noexcept
    {
        using F = typename L::F;
        const auto K = [](float v) noexcept { return L::f(v); };
        const F at = lanes::vmin(lanes::vmax(reductionDb, K(kFirst)), K(kLast)), size = lanes::vabs(x);
        const Stretch &one = under(L::laneF(x, 0), L::laneF(at, 0)),
                      &other = L::kLanes == 1 ? one : under(L::laneF(x, L::kLanes - 1), L::laneF(at, L::kLanes - 1));
        F start[4], perDb[4];
        lanes::vtranspose4(one.at.data(), other.at.data(), start);
        lanes::vtranspose4(one.perDb.data(), other.perDb.data(), perDb);
        const F past = at - start[kStart];
        const auto value = [&](std::size_t v) noexcept { return start[v] + past * perDb[v]; };
        const F slope = value(kSlope), square = value(kSquare), unit = value(kUnit);
        const auto bent = [&](F s) noexcept { return s * (unit + s * (slope + s * square)); };
        F y = lanes::vmax(bent(size), size * K(kLeast));
        const auto large = size > K(kNoTopBelow);
        if (L::any(large))
        {
            // The first size at which the slope, unit + 2 slope size + 3 square size^2, is nothing.
            const F root = slope * slope - K(3.0f) * square * unit;
            const F turn = lanes::vsqrt(lanes::vmax(root, K(0.0f))) - slope;
            const auto pastTop = large && root > K(0.0f) && turn * size > unit;
            if (L::any(pastTop)) y = L::sel(pastTop, lanes::vmax(y, bent(unit / turn)), y);
        }
        return L::sel(x < K(0.0f), -y, y);
    }

private:
    static constexpr std::array<FetBlueKnot, 71> kKnots{{
        {-1.90f, {0.0932f, 0.4159f, 0.1093f, 0.1329f}, {0.1241f, 0.0758f, -0.0678f, -0.5046f}, 0.0005f},
        {-1.75f, {0.2585f, 0.0140f, 0.0215f, -0.3448f}, {-0.0027f, 0.0433f, 0.1810f, -0.2216f}, 0.0f},
        {-1.60f, {0.2666f, 0.0178f, 0.0236f, -0.3315f}, {0.0131f, 0.0415f, 0.1726f, -0.2307f}, 0.0f},
        {-1.40f, {0.2615f, 0.0282f, 0.0341f, -0.3612f}, {-0.0004f, 0.0465f, 0.1999f, -0.2529f}, 0.0f},
        {-1.20f, {0.2645f, 0.0245f, 0.0315f, -0.3416f}, {0.0061f, 0.0428f, 0.1736f, -0.2366f}, 0.0f},
        {-1.00f, {0.2567f, 0.0276f, 0.0486f, -0.3363f}, {-0.0150f, 0.0424f, 0.2287f, -0.1553f}, 0.0003f},
        {-0.80f, {0.2713f, 0.0249f, 0.0191f, -0.3568f}, {0.0129f, 0.0471f, 0.1708f, -0.1805f}, 0.0007f},
        {-0.63f, {0.2446f, -0.0209f, -0.0003f, -0.3073f}, {-0.0033f, 0.0448f, 0.1887f, -0.1947f}, 0.0008f},
        {-0.45f, {0.2133f, -0.0726f, -0.0242f, -0.2099f}, {0.0411f, 0.0518f, 0.1197f, -0.3088f}, 0.0010f},
        {-0.30f, {0.1804f, -0.1088f, -0.0292f, -0.1996f}, {0.0441f, 0.0310f, 0.0486f, -0.2452f}, -0.0004f},
        {-0.15f, {0.1256f, -0.1572f, -0.0274f, -0.0933f}, {0.0227f, 0.0121f, 0.1208f, -0.3008f}, 0.0f},
        {0.00f, {0.0793f, -0.1832f, -0.0052f, -0.0913f}, {0.0296f, -0.0169f, 0.0016f, -0.2196f}, 0.0f},
        {0.13f, {0.0504f, -0.2078f, -0.0115f, -0.0491f}, {0.0174f, -0.0358f, 0.0712f, -0.2332f}, 0.0f},
        {0.27f, {0.0227f, -0.2303f, -0.0121f, -0.0051f}, {0.0188f, -0.0542f, 0.0002f, -0.1838f}, -0.0003f},
        {0.53f, {0.0093f, -0.2253f, -0.0046f, -0.0303f}, {0.1391f, -0.0019f, -0.0897f, -0.4071f}, 0.0024f},
        {0.87f, {-0.0334f, -0.2540f, 0.0131f, 0.0005f}, {0.1047f, -0.0549f, -0.0886f, -0.3162f}, 0.0028f},
        {1.31f, {-0.0760f, -0.2941f, 0.0197f, 0.0410f}, {-0.0346f, -0.1492f, -0.0206f, -0.1350f}, 0.0022f},
        {1.95f, {-0.1000f, -0.3129f, 0.0273f, 0.0629f}, {-0.0774f, -0.1710f, -0.0080f, -0.1025f}, 0.0035f},
        {3.01f, {-0.1087f, -0.3184f, 0.0311f, 0.0642f}, {-0.0629f, -0.1878f, -0.0234f, -0.1004f}, 0.0054f},
        {4.49f, {-0.1156f, -0.3252f, 0.0313f, 0.0715f}, {-0.0908f, -0.2037f, -0.0133f, -0.0602f}, 0.0052f},
        {5.79f, {-0.1077f, -0.3208f, 0.0358f, 0.0724f}, {-0.0722f, -0.1966f, -0.0255f, -0.0985f}, 0.0060f},
        {6.89f, {-0.0966f, -0.3152f, 0.0335f, 0.0697f}, {-0.0888f, -0.2020f, -0.0155f, -0.0819f}, 0.0058f},
        {7.89f, {-0.0789f, -0.2997f, 0.0331f, 0.0523f}, {-0.1096f, -0.2058f, -0.0033f, -0.0679f}, 0.0049f},
        {8.85f, {-0.0626f, -0.2865f, 0.0338f, 0.0396f}, {-0.1316f, -0.2021f, 0.0121f, -0.0626f}, 0.0034f},
        {9.81f, {-0.0291f, -0.2665f, 0.0243f, 0.0198f}, {-0.1341f, -0.1936f, 0.0177f, -0.0734f}, 0.0019f},
        {10.81f, {0.0039f, -0.2404f, 0.0220f, -0.0095f}, {-0.1169f, -0.1877f, 0.0048f, -0.0858f}, 0.0017f},
        {11.87f, {0.0434f, -0.2134f, 0.0096f, -0.0374f}, {-0.1096f, -0.1695f, 0.0103f, -0.1140f}, 0.0011f},
        {12.99f, {0.0907f, -0.1748f, -0.0004f, -0.0880f}, {-0.1010f, -0.1719f, -0.0032f, -0.1049f}, 0.0012f},
        {14.15f, {0.1045f, -0.1422f, 0.0160f, -0.1243f}, {-0.0806f, -0.1467f, -0.0121f, -0.1513f}, 0.0008f},
        {15.35f, {0.1682f, -0.1062f, -0.0283f, -0.1609f}, {-0.1017f, -0.1520f, 0.0129f, -0.1296f}, -0.0018f},
        {16.51f, {0.1960f, -0.0724f, -0.0126f, -0.2035f}, {-0.0381f, -0.1313f, -0.0549f, -0.1800f}, -0.0017f},
        {17.61f, {0.2292f, -0.0428f, -0.0238f, -0.2345f}, {-0.0495f, -0.1325f, -0.0393f, -0.1735f}, -0.0026f},
        {18.63f, {0.2668f, 0.0056f, -0.0423f, -0.3083f}, {-0.0966f, -0.1382f, 0.0145f, -0.1444f}, -0.0033f},
        {19.59f, {0.3105f, 0.0329f, -0.0613f, -0.3366f}, {-0.1071f, -0.1488f, 0.0259f, -0.1214f}, -0.0037f},
        {20.47f, {0.2842f, 0.0288f, -0.0219f, -0.2993f}, {-0.1364f, -0.1663f, 0.0494f, -0.0847f}, -0.0037f},
        {21.31f, {0.3100f, 0.0637f, -0.0264f, -0.3488f}, {-0.1526f, -0.1531f, 0.0843f, -0.1263f}, -0.0031f},
        {22.09f, {0.4218f, 0.1529f, -0.0888f, -0.5326f}, {0.0168f, -0.0653f, -0.1757f, -0.3574f}, -0.0036f},
        {22.83f, {0.2668f, 0.0415f, 0.0710f, -0.2067f}, {-0.2549f, -0.2233f, 0.2206f, 0.0859f}, -0.0042f},
        {23.55f, {0.4426f, 0.1772f, -0.0864f, -0.5113f}, {-0.1058f, -0.1429f, -0.0089f, -0.1826f}, -0.0038f},
        {24.23f, {0.4802f, 0.2341f, -0.0891f, -0.6085f}, {-0.1330f, -0.1215f, 0.0864f, -0.2046f}, -0.0050f},
        {24.89f, {0.4893f, 0.2519f, -0.0655f, -0.6061f}, {-0.1759f, -0.1454f, 0.1615f, -0.1310f}, -0.0056f},
        {25.53f, {0.4644f, 0.2299f, -0.0152f, -0.4845f}, {-0.2003f, -0.1780f, 0.1924f, -0.0482f}, -0.0061f},
        {26.15f, {0.4758f, 0.2373f, 0.0059f, -0.4286f}, {-0.2100f, -0.1934f, 0.2072f, -0.0267f}, -0.0062f},
        {26.77f, {0.5010f, 0.2672f, -0.0231f, -0.4824f}, {-0.2008f, -0.1885f, 0.1963f, -0.0737f}, -0.0064f},
        {27.37f, {0.4299f, 0.2354f, 0.1599f, -0.2843f}, {-0.1648f, -0.1760f, 0.0784f, -0.1826f}, -0.0061f},
        {27.95f, {0.4922f, 0.2651f, 0.0498f, -0.4061f}, {-0.2476f, -0.2097f, 0.2710f, -0.0528f}, -0.0064f},
        {28.52f, {0.5214f, 0.2999f, 0.0353f, -0.4775f}, {-0.2405f, -0.2056f, 0.2619f, -0.0934f}, -0.0062f},
        {29.07f, {0.5507f, 0.3092f, -0.0213f, -0.3971f}, {-0.2308f, -0.2188f, 0.1886f, -0.0197f}, -0.0064f},
        {29.63f, {0.4886f, 0.2572f, 0.1800f, 0.0802f}, {-0.1774f, -0.2033f, -0.0178f, -0.1286f}, -0.0066f},
        {30.17f, {0.4833f, 0.2710f, 0.2744f, 0.1499f}, {-0.1957f, -0.2085f, -0.0018f, -0.0273f}, -0.0065f},
        {30.71f, {0.5772f, 0.3243f, 0.0051f, -0.0546f}, {-0.2685f, -0.2969f, 0.2115f, 0.4848f}, -0.0071f},
        {31.23f, {0.4990f, 0.2856f, 0.3188f, 0.3342f}, {-0.2205f, -0.2295f, 0.0048f, -0.0607f}, -0.0074f},
        {31.75f, {0.5977f, 0.3437f, 0.0225f, 0.0802f}, {-0.3061f, -0.2352f, 0.2925f, -0.0916f}, -0.0079f},
        {32.27f, {0.5175f, 0.3253f, 0.3838f, 0.3050f}, {-0.2544f, -0.2235f, 0.0578f, -0.2467f}, -0.0080f},
        {32.77f, {0.6377f, 0.4249f, 0.0550f, -0.2115f}, {-0.3359f, -0.2418f, 0.3280f, -0.1517f}, -0.0088f},
        {33.27f, {0.5701f, 0.4215f, 0.3671f, 0.1168f}, {-0.2855f, -0.2116f, 0.0827f, -0.2397f}, -0.0088f},
        {33.77f, {0.5915f, 0.4485f, 0.4465f, 0.1761f}, {-0.2947f, -0.2438f, -0.0161f, -0.3277f}, -0.0091f},
        {34.27f, {0.7114f, 0.4763f, 0.0266f, 0.1094f}, {-0.4055f, -0.2876f, 0.3873f, -0.0348f}, -0.0099f},
        {34.76f, {0.7331f, 0.4619f, 0.0463f, 0.3919f}, {-0.4380f, -0.3014f, 0.4781f, -0.0401f}, -0.0105f},
        {35.25f, {0.7728f, 0.4640f, 0.0456f, 0.7935f}, {-0.4656f, -0.3303f, 0.5313f, 0.0440f}, -0.0109f},
        {35.73f, {0.7108f, 0.4571f, 0.4691f, 1.3237f}, {-0.3880f, -0.3562f, 0.0326f, -0.0006f}, -0.0117f},
        {36.21f, {0.8483f, 0.5106f, 0.0398f, 1.1469f}, {-0.4994f, -0.3796f, 0.3539f, 0.1841f}, -0.0118f},
        {36.69f, {0.8771f, 0.5686f, 0.0347f, 0.9034f}, {-0.5553f, -0.4120f, 0.5239f, 0.1867f}, -0.0111f},
        {37.17f, {0.7984f, 0.6193f, 0.6601f, 0.9992f}, {-0.5005f, -0.4886f, 0.1041f, 0.1177f}, -0.0110f},
        {37.65f, {0.9360f, 0.6643f, 0.1756f, 0.5345f}, {-0.6272f, -0.5834f, 0.5704f, 0.8478f}, -0.0103f},
        {38.11f, {0.8819f, 0.7328f, 0.6782f, 0.5792f}, {-0.5301f, -0.6454f, -0.1560f, 0.9240f}, -0.0113f},
        {38.57f, {0.9136f, 0.8006f, 0.7177f, 0.4638f}, {-0.5606f, -0.7009f, -0.2106f, 1.0735f}, -0.0106f},
        {39.05f, {0.9277f, 0.8678f, 0.7552f, 0.4036f}, {-0.6104f, -0.7306f, -0.1817f, 1.1091f}, -0.0087f},
        {39.50f, {0.9631f, 0.8919f, 0.7789f, 0.3822f}, {-0.6104f, -0.7306f, -0.1817f, 1.1091f}, -0.0068f},
        {40.40f, {1.2022f, 0.6345f, 0.5813f, 0.2803f}, {-0.6104f, -0.7306f, -0.1817f, 1.1091f}, -0.0086f},
        {42.00f, {1.3441f, -0.0012f, 0.1932f, 0.0878f}, {-0.6104f, -0.7306f, -0.1817f, 1.1091f}, -0.0139f}
    }};

    // Which knot a reduction stands above: the last one at or below each step of a tenth of a dB, closer than any two knots.
    static constexpr float kStepsPerDb = 10.0f, kFirst = kKnots.front().reductionDb, kLast = kKnots.back().reductionDb;
    static constexpr std::size_t kSteps = static_cast<std::size_t>((kLast - kFirst) * kStepsPerDb) + 1;
    static constexpr std::array<std::uint8_t, kSteps> kBelow = [] {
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

    static constexpr float kLeast = 0.4f;         // of a sample is always left (a signal on its own keeps far more)
    static constexpr float kNoTopBelow = 0.5f;    // at any gain, whatever the knobs ask

    // Between two knots, for one side of the signal at the excess set: the values at the first, and their rise per dB.
    enum : std::size_t { kSlope, kSquare, kUnit, kStart };
    using Values = std::array<float, 4>;
    struct Stretch { Values at, perDb; };
    std::array<std::array<Stretch, 2>, kKnots.size() - 1> stretches{};

    const Stretch& under(float x, float reductionDb) const noexcept
    {
        std::size_t k = kBelow[std::min(static_cast<std::size_t>((reductionDb - kFirst) * kStepsPerDb), kSteps - 1)];
        k += k + 1 < stretches.size() && reductionDb >= kKnots[k + 1].reductionDb ? 1 : 0;
        return stretches[k][x < 0.0f ? 1 : 0];
    }
};
}
