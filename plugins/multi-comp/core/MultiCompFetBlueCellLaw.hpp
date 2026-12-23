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
        {-1.90f, {0.0341f, 0.3870f, 0.1953f, 0.1790f}, {0.0453f, 0.1096f, -0.0066f, -0.4875f}, -0.0061f},
        {-1.75f, {0.2591f, 0.0130f, 0.0202f, -0.3442f}, {-0.0021f, 0.0415f, 0.1800f, -0.2199f}, 0.0004f},
        {-1.60f, {0.2590f, 0.0135f, 0.0295f, -0.3276f}, {0.0033f, 0.0364f, 0.1789f, -0.2156f}, 0.0019f},
        {-1.40f, {0.2643f, 0.0252f, 0.0297f, -0.3577f}, {0.0014f, 0.0467f, 0.1962f, -0.2561f}, 0.0008f},
        {-1.20f, {0.2699f, 0.0214f, 0.0252f, -0.3410f}, {0.0111f, 0.0418f, 0.1674f, -0.2422f}, 0.0008f},
        {-1.00f, {0.2589f, 0.0223f, 0.0445f, -0.3308f}, {-0.0129f, 0.0372f, 0.2228f, -0.1482f}, 0.0019f},
        {-0.80f, {0.2726f, 0.0191f, 0.0154f, -0.3514f}, {0.0134f, 0.0410f, 0.1668f, -0.1734f}, 0.0027f},
        {-0.63f, {0.2440f, -0.0265f, -0.0024f, -0.3028f}, {-0.0042f, 0.0371f, 0.1851f, -0.1834f}, 0.0032f},
        {-0.45f, {0.2115f, -0.0787f, -0.0252f, -0.2029f}, {0.0388f, 0.0431f, 0.1177f, -0.2950f}, 0.0037f},
        {-0.30f, {0.1795f, -0.1150f, -0.0323f, -0.1938f}, {0.0430f, 0.0212f, 0.0440f, -0.2314f}, 0.0024f},
        {-0.15f, {0.1219f, -0.1627f, -0.0258f, -0.0894f}, {0.0191f, 0.0016f, 0.1194f, -0.2827f}, 0.0031f},
        {0.00f, {0.0787f, -0.1897f, -0.0095f, -0.0822f}, {0.0290f, -0.0279f, -0.0027f, -0.2035f}, 0.0029f},
        {0.13f, {0.0500f, -0.2127f, -0.0151f, -0.0474f}, {0.0178f, -0.0464f, 0.0627f, -0.2184f}, 0.0029f},
        {0.27f, {0.0127f, -0.2345f, -0.0048f, -0.0019f}, {0.0087f, -0.0655f, 0.0054f, -0.1594f}, 0.0037f},
        {0.53f, {0.0059f, -0.2290f, -0.0055f, -0.0272f}, {0.1358f, -0.0097f, -0.0915f, -0.3998f}, 0.0056f},
        {0.87f, {-0.0380f, -0.2559f, 0.0145f, 0.0023f}, {0.1000f, -0.0599f, -0.0870f, -0.3099f}, 0.0057f},
        {1.31f, {-0.0792f, -0.2949f, 0.0201f, 0.0420f}, {-0.0378f, -0.1510f, -0.0203f, -0.1335f}, 0.0046f},
        {1.95f, {-0.1019f, -0.3130f, 0.0271f, 0.0632f}, {-0.0795f, -0.1708f, -0.0077f, -0.1037f}, 0.0053f},
        {3.01f, {-0.1095f, -0.3179f, 0.0308f, 0.0641f}, {-0.0639f, -0.1873f, -0.0235f, -0.1004f}, 0.0063f},
        {4.49f, {-0.1158f, -0.3245f, 0.0312f, 0.0709f}, {-0.0910f, -0.2040f, -0.0136f, -0.0587f}, 0.0055f},
        {5.79f, {-0.1078f, -0.3203f, 0.0357f, 0.0721f}, {-0.0721f, -0.1980f, -0.0259f, -0.0955f}, 0.0062f},
        {6.89f, {-0.0966f, -0.3151f, 0.0334f, 0.0697f}, {-0.0887f, -0.2041f, -0.0158f, -0.0781f}, 0.0058f},
        {7.89f, {-0.0788f, -0.2998f, 0.0329f, 0.0527f}, {-0.1091f, -0.2083f, -0.0041f, -0.0636f}, 0.0049f},
        {8.85f, {-0.0625f, -0.2870f, 0.0336f, 0.0403f}, {-0.1311f, -0.2045f, 0.0114f, -0.0585f}, 0.0034f},
        {9.81f, {-0.0290f, -0.2671f, 0.0242f, 0.0209f}, {-0.1339f, -0.1957f, 0.0173f, -0.0699f}, 0.0019f},
        {10.81f, {0.0040f, -0.2412f, 0.0220f, -0.0081f}, {-0.1167f, -0.1894f, 0.0045f, -0.0826f}, 0.0017f},
        {11.87f, {0.0434f, -0.2141f, 0.0096f, -0.0363f}, {-0.1095f, -0.1710f, 0.0101f, -0.1110f}, 0.0011f},
        {12.99f, {0.0907f, -0.1752f, -0.0004f, -0.0875f}, {-0.1009f, -0.1732f, -0.0035f, -0.1020f}, 0.0012f},
        {14.15f, {0.1045f, -0.1423f, 0.0160f, -0.1245f}, {-0.0804f, -0.1478f, -0.0125f, -0.1487f}, 0.0008f},
        {15.35f, {0.1682f, -0.1062f, -0.0283f, -0.1614f}, {-0.1016f, -0.1528f, 0.0125f, -0.1273f}, -0.0018f},
        {16.51f, {0.1960f, -0.0724f, -0.0126f, -0.2043f}, {-0.0380f, -0.1319f, -0.0552f, -0.1778f}, -0.0017f},
        {17.61f, {0.2292f, -0.0427f, -0.0237f, -0.2356f}, {-0.0495f, -0.1330f, -0.0396f, -0.1717f}, -0.0027f},
        {18.63f, {0.2668f, 0.0058f, -0.0421f, -0.3096f}, {-0.0966f, -0.1385f, 0.0143f, -0.1431f}, -0.0033f},
        {19.59f, {0.3105f, 0.0330f, -0.0612f, -0.3378f}, {-0.1071f, -0.1489f, 0.0258f, -0.1205f}, -0.0037f},
        {20.47f, {0.2842f, 0.0288f, -0.0218f, -0.3001f}, {-0.1364f, -0.1664f, 0.0493f, -0.0838f}, -0.0037f},
        {21.31f, {0.3100f, 0.0636f, -0.0263f, -0.3489f}, {-0.1526f, -0.1533f, 0.0842f, -0.1249f}, -0.0031f},
        {22.09f, {0.4218f, 0.1525f, -0.0888f, -0.5320f}, {0.0169f, -0.0658f, -0.1758f, -0.3551f}, -0.0036f},
        {22.83f, {0.2669f, 0.0411f, 0.0707f, -0.2062f}, {-0.2548f, -0.2235f, 0.2202f, 0.0871f}, -0.0042f},
        {23.55f, {0.4427f, 0.1767f, -0.0867f, -0.5101f}, {-0.1058f, -0.1433f, -0.0091f, -0.1811f}, -0.0038f},
        {24.23f, {0.4802f, 0.2336f, -0.0894f, -0.6074f}, {-0.1329f, -0.1218f, 0.0862f, -0.2036f}, -0.0050f},
        {24.89f, {0.4893f, 0.2516f, -0.0659f, -0.6054f}, {-0.1758f, -0.1456f, 0.1613f, -0.1306f}, -0.0056f},
        {25.53f, {0.4645f, 0.2297f, -0.0155f, -0.4847f}, {-0.2003f, -0.1780f, 0.1923f, -0.0486f}, -0.0061f},
        {26.15f, {0.4758f, 0.2374f, 0.0058f, -0.4297f}, {-0.2100f, -0.1933f, 0.2072f, -0.0277f}, -0.0062f},
        {26.77f, {0.5010f, 0.2675f, -0.0230f, -0.4847f}, {-0.2009f, -0.1883f, 0.1964f, -0.0753f}, -0.0064f},
        {27.37f, {0.4298f, 0.2359f, 0.1603f, -0.2875f}, {-0.1649f, -0.1757f, 0.0787f, -0.1846f}, -0.0061f},
        {27.95f, {0.4922f, 0.2656f, 0.0503f, -0.4096f}, {-0.2477f, -0.2093f, 0.2714f, -0.0552f}, -0.0064f},
        {28.52f, {0.5213f, 0.3004f, 0.0358f, -0.4809f}, {-0.2406f, -0.2052f, 0.2624f, -0.0958f}, -0.0062f},
        {29.07f, {0.5507f, 0.3096f, -0.0209f, -0.4004f}, {-0.2309f, -0.2184f, 0.1892f, -0.0222f}, -0.0064f},
        {29.63f, {0.4886f, 0.2576f, 0.1804f, 0.0760f}, {-0.1775f, -0.2029f, -0.0172f, -0.1312f}, -0.0066f},
        {30.17f, {0.4833f, 0.2713f, 0.2747f, 0.1463f}, {-0.1958f, -0.2081f, -0.0013f, -0.0298f}, -0.0065f},
        {30.71f, {0.5773f, 0.3243f, 0.0051f, -0.0561f}, {-0.2686f, -0.2965f, 0.2120f, 0.4828f}, -0.0071f},
        {31.23f, {0.4991f, 0.2852f, 0.3186f, 0.3348f}, {-0.2206f, -0.2292f, 0.0052f, -0.0625f}, -0.0074f},
        {31.75f, {0.5978f, 0.3433f, 0.0221f, 0.0816f}, {-0.3061f, -0.2349f, 0.2926f, -0.0931f}, -0.0079f},
        {32.27f, {0.5176f, 0.3249f, 0.3834f, 0.3064f}, {-0.2544f, -0.2233f, 0.0577f, -0.2471f}, -0.0080f},
        {32.77f, {0.6378f, 0.4246f, 0.0545f, -0.2104f}, {-0.3358f, -0.2419f, 0.3275f, -0.1506f}, -0.0088f},
        {33.27f, {0.5702f, 0.4217f, 0.3669f, 0.1149f}, {-0.2853f, -0.2122f, 0.0818f, -0.5638f}, -0.0088f},
        {33.77f, {0.5914f, 0.4499f, 0.4472f, 0.1659f}, {-0.2945f, -0.2451f, -0.0175f, -0.3199f}, -0.0091f},
        {34.27f, {0.7111f, 0.4798f, 0.0291f, 0.0831f}, {-0.4053f, -0.2896f, 0.3856f, -0.0222f}, -0.0099f},
        {34.76f, {0.7325f, 0.4678f, 0.0508f, 0.3466f}, {-0.4377f, -0.3038f, 0.4765f, -0.0267f}, -0.0104f},
        {35.25f, {0.7720f, 0.4718f, 0.0523f, 0.7320f}, {-0.4654f, -0.3322f, 0.5303f, 0.0519f}, -0.0109f},
        {35.73f, {0.7098f, 0.4653f, 0.4773f, 1.2550f}, {-0.3879f, -0.3568f, 0.0328f, -0.0046f}, -0.0117f},
        {36.21f, {0.8472f, 0.5179f, 0.0492f, 1.0799f}, {-0.4995f, -0.3785f, 0.3561f, 0.1643f}, -0.0118f},
        {36.69f, {0.8759f, 0.5748f, 0.0451f, 0.8378f}, {-0.5559f, -0.4090f, 0.5291f, 0.1502f}, -0.0111f},
        {37.17f, {0.7974f, 0.6239f, 0.6701f, 0.9359f}, {-0.5016f, -0.4829f, 0.1135f, 0.0597f}, -0.0109f},
        {37.65f, {0.9355f, 0.6667f, 0.1837f, 0.4778f}, {-0.6292f, -0.5741f, 0.5868f, 0.7590f}, -0.0103f},
        {38.11f, {0.8828f, 0.7328f, 0.6773f, 0.5285f}, {-0.5330f, -0.6309f, -0.1306f, 0.7901f}, -0.0113f},
        {38.57f, {0.9174f, 0.7981f, 0.6993f, 0.4171f}, {-0.5634f, -0.6805f, -0.1797f, 0.8869f}, -0.0106f},
        {39.05f, {0.9354f, 0.8630f, 0.7130f, 0.3576f}, {-0.6130f, -0.7056f, -0.1455f, 0.8813f}, -0.0088f},
        {39.50f, {0.9631f, 0.8919f, 0.7789f, 0.3822f}, {-0.6563f, -0.7440f, -0.1812f, 0.7531f}, -0.0069f},
        {40.40f, {1.2022f, 0.6345f, 0.5813f, 0.2803f}, {-0.7159f, -0.7851f, -0.3145f, 0.3706f}, -0.0086f},
        {42.00f, {1.3441f, -0.0012f, 0.1932f, 0.0878f}, {-0.7956f, -1.1763f, -0.4229f, -0.2560f}, -0.0139f}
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
