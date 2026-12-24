// Copyright (C) 2026 Dusk Audio, GNU GPL v3.0 or later (see repository LICENSE).
// FET BLUE's gain element and the amplifier behind it: how the two bend the signal they turn down.
//
// They are one curve of the size and the reduction, out k = F(in k, reduction). The ratio network loads the circuit by the
// gain k that the knobs ask of the detector (FetBlueVoice::kKnobGains), and that shrinks the whole curve by one factor:
// wherever a loud pulse reaches the ceilings, over 40 positions of Attack and Release for each Ratio, they stand within
// 1.1% of where k puts them, 0.4% rms. With a = |x|, F is
//
//     x (1 + level) / (1 + a (first + a (second + a third))),
//
// with a `first`, `second` and `third` for each side, up to a ceiling, where it stops dead.
//
// The reference's curves are straight lines between fixed reductions, and turn there: a slow low note whose gain passes
// one of them leaves a click 40 to 60 dB below it, each time, at the same reduction for every Ratio, Attack and Release.
// The knots are those. From 0.27 dB up they were read off two low tones rising over 10 s at 50 settings, within 0.02 dB.
// The seven below, which a pair of buttons passes and the first moment of a hit, were read off what a curve without them
// left of the recordings below, in steps of 0.02 dB; under the first the curve stands still. Reductions count from the
// 4:1 button's gain at rest: a pair of buttons that rests 1.8 dB higher starts 1.8 dB further up the table.
//
// The values were fitted on 2026-12-24 to recordings of the reference alone, with a quiet second tone on the other channel
// that tells its reduction at every sample, so that nothing of the loop is in them: pulses and slow ramps up to full scale
// and programme-like material at 160 settings, and loud pulses at 400. A larger sample never comes out smaller.
#pragma once

#include "MultiCompLanes.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>

namespace duskaudio
{
class FetBlueCurve
{
public:
    // One sample: `x` the audio behind the gain times the knobs' gain, in the amplifier's unit, `reductionDb` from the
    // 4:1 button's gain at rest.
    template <class L>
    static typename L::F bend(typename L::F x, typename L::F reductionDb) noexcept
    {
        using F = typename L::F;
        const auto K = [](float v) noexcept { return L::f(v); };
        const auto negative = x < K(0.0f);
        const F at = lanes::vmin(lanes::vmax(reductionDb, K(kFirst)), K(kLast)),
                size = lanes::vmin(lanes::vabs(x), L::sel(negative, K(kNegativeEnd), K(kPositiveEnd)));
        const Stretch &one = under(L::laneF(x, 0), L::laneF(at, 0)),
                      &other = L::kLanes == 1 ? one : under(L::laneF(x, L::kLanes - 1), L::laneF(at, L::kLanes - 1));
        F start[4], perDb[4];
        lanes::vtranspose4(one.at.data(), other.at.data(), start);
        lanes::vtranspose4(one.perDb.data(), other.perDb.data(), perDb);
        const auto value = [&](std::size_t v) noexcept { return start[v] + at * perDb[v]; };
        const F share = value(0) + size * (value(1) + size * (value(2) + size * value(3)));
        const F below = lanes::vmin(at, K(0.0f));
        const F stop = L::sel(negative, K(kNegativeStop) + (at - below) * K(kNegativeStopPerDb) + below * K(kNegativeStopPerDbBelow),
                              K(kPositiveStop) + below * K(kPositiveStopPerDbBelow));
        const F y = size / lanes::vmax(share, size * stop);
        return L::sel(negative, -y, y);
    }

private:
    struct Knot
    {
        struct Side { float first, second, third; };
        float reductionDb;
        Side positive, negative;
        float level;
    };
    // Past these the curves are at their ceilings, or level.
    static constexpr float kPositiveEnd = 5.0f, kNegativeEnd = 2.9f;
    // One over the ceilings: at 0 dB, and their rise per dB of reduction above it and below.
    static constexpr float kPositiveStop = 0.596415f, kPositiveStopPerDbBelow = -0.004374f;
    static constexpr float kNegativeStop = 0.822124f, kNegativeStopPerDb = 0.001578f,
                           kNegativeStopPerDbBelow = 0.011815f;
    static constexpr std::array<Knot, 65> kKnots{{
        {-0.89f, {-0.0306f, 0.1259f, -0.0146f}, {-0.0119f, 0.0323f, 0.0185f}, -0.0002f},
        {-0.77f, {-0.0411f, 0.1662f, -0.0276f}, {-0.0414f, 0.1031f, -0.0157f}, -0.0002f},
        {-0.63f, {-0.0067f, 0.1551f, -0.0242f}, {-0.0134f, 0.0428f, 0.0293f}, -0.0001f},
        {-0.49f, {0.0147f, 0.1552f, -0.0239f}, {-0.0618f, 0.1683f, -0.0381f}, 0.0000f},
        {-0.34f, {0.0543f, 0.1443f, -0.0235f}, {-0.0479f, 0.1393f, -0.0059f}, -0.0002f},
        {-0.18f, {0.1105f, 0.1130f, -0.0156f}, {-0.0371f, 0.1753f, -0.0309f}, -0.0001f},
        {-0.03f, {0.1543f, 0.0947f, -0.0126f}, {-0.0291f, 0.1949f, -0.0356f}, 0.0000f},
        {0.27f, {0.2214f, 0.0724f, -0.0106f}, {-0.0133f, 0.2319f, -0.0508f}, 0.0003f},
        {0.53f, {0.2179f, 0.0770f, -0.0106f}, {-0.1478f, 0.4447f, -0.1287f}, 0.0009f},
        {0.87f, {0.2597f, 0.0658f, -0.0101f}, {-0.1124f, 0.4330f, -0.1230f}, 0.0012f},
        {1.31f, {0.3120f, 0.0494f, -0.0083f}, {0.0299f, 0.2875f, -0.0723f}, 0.0015f},
        {1.95f, {0.3346f, 0.0432f, -0.0079f}, {0.0668f, 0.2666f, -0.0665f}, 0.0020f},
        {3.01f, {0.3382f, 0.0428f, -0.0082f}, {0.0537f, 0.3014f, -0.0781f}, 0.0025f},
        {4.49f, {0.3484f, 0.0393f, -0.0082f}, {0.0893f, 0.2722f, -0.0688f}, 0.0028f},
        {5.79f, {0.3338f, 0.0427f, -0.0089f}, {0.0630f, 0.3101f, -0.0808f}, 0.0028f},
        {6.89f, {0.3240f, 0.0427f, -0.0091f}, {0.0751f, 0.3018f, -0.0798f}, 0.0026f},
        {7.89f, {0.3043f, 0.0469f, -0.0099f}, {0.0952f, 0.2861f, -0.0771f}, 0.0024f},
        {8.85f, {0.2889f, 0.0487f, -0.0105f}, {0.1202f, 0.2597f, -0.0706f}, 0.0022f},
        {9.81f, {0.2590f, 0.0568f, -0.0121f}, {0.1268f, 0.2507f, -0.0695f}, 0.0019f},
        {10.81f, {0.2216f, 0.0706f, -0.0150f}, {0.1060f, 0.2765f, -0.0811f}, 0.0016f},
        {11.87f, {0.1831f, 0.0862f, -0.0184f}, {0.0951f, 0.2755f, -0.0802f}, 0.0012f},
        {12.99f, {0.1308f, 0.1131f, -0.0245f}, {0.0802f, 0.3040f, -0.0956f}, 0.0008f},
        {14.15f, {0.1105f, 0.1165f, -0.0257f}, {0.0536f, 0.3308f, -0.1070f}, 0.0002f},
        {15.35f, {0.0611f, 0.1468f, -0.0340f}, {0.0890f, 0.2873f, -0.0961f}, -0.0006f},
        {16.51f, {0.0241f, 0.1659f, -0.0403f}, {0.0181f, 0.3819f, -0.1354f}, -0.0011f},
        {17.61f, {-0.0067f, 0.1837f, -0.0472f}, {0.0338f, 0.3593f, -0.1313f}, -0.0015f},
        {18.63f, {-0.0455f, 0.2197f, -0.0625f}, {0.0838f, 0.2831f, -0.1030f}, -0.0019f},
        {19.59f, {-0.0881f, 0.2531f, -0.0777f}, {0.0977f, 0.2419f, -0.0775f}, -0.0026f},
        {20.47f, {-0.0624f, 0.2132f, -0.0695f}, {0.1270f, 0.2275f, -0.0854f}, -0.0030f},
        {21.31f, {-0.0895f, 0.2345f, -0.0857f}, {0.1350f, 0.2204f, -0.0895f}, -0.0034f},
        {22.09f, {-0.1973f, 0.3515f, -0.1393f}, {-0.0279f, 0.4466f, -0.1846f}, -0.0038f},
        {22.83f, {-0.0452f, 0.1506f, -0.0744f}, {0.2419f, 0.1016f, -0.0525f}, -0.0042f},
        {23.55f, {-0.2166f, 0.3502f, -0.1538f}, {0.0846f, 0.3065f, -0.1373f}, -0.0044f},
        {24.23f, {-0.2567f, 0.3989f, -0.1828f}, {0.1161f, 0.1875f, -0.0636f}, -0.0048f},
        {24.89f, {-0.2690f, 0.3997f, -0.1880f}, {0.1606f, 0.1036f, -0.0206f}, -0.0051f},
        {25.53f, {-0.2441f, 0.3358f, -0.1543f}, {0.1901f, 0.0604f, 0.0000f}, -0.0055f},
        {26.15f, {-0.2546f, 0.3194f, -0.1442f}, {0.2006f, 0.0465f, 0.0082f}, -0.0058f},
        {26.77f, {-0.2747f, 0.3322f, -0.1561f}, {0.1936f, 0.0643f, -0.0068f}, -0.0061f},
        {27.37f, {-0.2111f, 0.1250f, -0.0085f}, {0.1547f, 0.1930f, -0.1091f}, -0.0064f},
        {27.95f, {-0.2669f, 0.2786f, -0.1471f}, {0.2376f, -0.0048f, 0.0213f}, -0.0066f},
        {28.52f, {-0.2986f, 0.3236f, -0.1847f}, {0.2280f, 0.0185f, 0.0173f}, -0.0066f},
        {29.07f, {-0.3187f, 0.3350f, -0.1949f}, {0.2265f, 0.0308f, 0.0131f}, -0.0066f},
        {29.63f, {-0.2611f, 0.0877f, -0.0048f}, {0.1697f, 0.2888f, -0.2574f}, -0.0066f},
        {30.17f, {-0.2723f, 0.0937f, -0.0054f}, {0.1803f, 0.2843f, -0.2662f}, -0.0065f},
        {30.71f, {-0.3530f, 0.3593f, -0.2544f}, {0.2621f, 0.0142f, 0.0180f}, -0.0065f},
        {31.23f, {-0.2916f, 0.0764f, -0.0037f}, {0.2060f, 0.3159f, -0.3269f}, -0.0064f},
        {31.75f, {-0.3742f, 0.3623f, -0.2666f}, {0.2986f, -0.0212f, 0.0241f}, -0.0063f},
        {32.27f, {-0.3061f, 0.0161f, 0.0024f}, {0.2321f, 0.3464f, -0.4278f}, -0.0066f},
        {32.77f, {-0.4207f, 0.4833f, -0.5260f}, {0.3255f, -0.0271f, 0.0251f}, -0.0076f},
        {33.27f, {-0.3534f, 0.0402f, 0.0000f}, {0.2480f, 0.4938f, -0.6920f}, -0.0078f},
        {33.77f, {-0.3897f, 0.0939f, -0.0054f}, {0.2767f, 0.4139f, -0.4951f}, -0.0081f},
        {34.27f, {-0.5010f, 0.6286f, -0.6816f}, {0.3971f, -0.0528f, 0.0296f}, -0.0089f},
        {34.76f, {-0.5303f, 0.7306f, -0.9514f}, {0.4224f, -0.0650f, 0.0317f}, -0.0095f},
        {35.25f, {-0.5465f, 0.5703f, -0.5762f}, {0.4392f, -0.0162f, 0.0233f}, -0.0099f},
        {35.73f, {-0.4894f, 0.0682f, -0.0028f}, {0.3753f, 0.4516f, -0.3847f}, -0.0107f},
        {36.21f, {-0.6344f, 0.7677f, -0.6278f}, {0.5169f, -0.1261f, 0.0422f}, -0.0108f},
        {36.69f, {-0.6530f, 0.7181f, -0.7643f}, {0.5532f, -0.1595f, 0.0480f}, -0.0101f},
        {37.17f, {-0.5666f, -0.0327f, -0.3571f}, {0.4877f, 0.3688f, -0.0431f}, -0.0100f},
        {37.65f, {-0.7344f, 0.7751f, -0.1321f}, {0.6259f, -0.2065f, 0.0561f}, -0.0093f},
        {38.11f, {-0.6284f, -0.1534f, -0.0218f}, {0.5352f, 0.4942f, -0.0669f}, -0.0103f},
        {38.57f, {-0.6868f, -0.0911f, 0.0131f}, {0.5695f, 0.4542f, -0.0590f}, -0.0096f},
        {39.05f, {-0.6750f, -0.4363f, 0.0476f}, {0.6377f, 0.1799f, -0.0106f}, -0.0077f},
        {39.50f, {-0.7468f, -0.3474f, 0.0387f}, {0.7045f, -0.1158f, 0.0404f}, -0.0057f},
        {40.40f, {-0.8439f, 0.9292f, -0.1726f}, {0.8821f, -1.4473f, 0.2700f}, -0.0076f},
        {42.00f, {-0.8448f, 1.3376f, -0.2980f}, {0.9760f, -2.1373f, 0.3890f}, -0.0129f},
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

    // Between two knots, for one side of the signal: 1, `first`, `second` and `third` over 1 + `level`, as they would be
    // at 0 dB, and their rise per dB.
    using Values = std::array<float, 4>;
    struct Stretch { Values at, perDb; };
    static constexpr auto kStretches = [] {
        std::array<std::array<Stretch, 2>, kKnots.size() - 1> all{};
        for (std::size_t k = 0; k < all.size(); ++k)
            for (std::size_t side = 0; side < 2; ++side)
            {
                const auto at = [side](const Knot& knot) {
                    const Knot::Side& s = side == 0 ? knot.positive : knot.negative;
                    const double unit = 1.0 / (1.0 + static_cast<double>(knot.level));
                    return std::array<double, 4>{unit, unit * static_cast<double>(s.first), unit * static_cast<double>(s.second),
                                                 unit * static_cast<double>(s.third)};
                };
                const auto from = at(kKnots[k]), to = at(kKnots[k + 1]);
                const double start = static_cast<double>(kKnots[k].reductionDb),
                             end = static_cast<double>(kKnots[k + 1].reductionDb);
                for (std::size_t v = 0; v < 4; ++v)
                {
                    const double perDb = (to[v] - from[v]) / (end - start);
                    all[k][side].perDb[v] = static_cast<float>(perDb);
                    all[k][side].at[v] = static_cast<float>(from[v] - start * perDb);
                }
            }
        return all;
    }();

    static const Stretch& under(float x, float reductionDb) noexcept
    {
        std::size_t k = kBelow[std::min(static_cast<std::size_t>((reductionDb - kFirst) * kStepsPerDb), kSteps - 1)];
        k += k + 1 < kStretches.size() && reductionDb >= kKnots[k + 1].reductionDb ? 1 : 0;
        return kStretches[k][x < 0.0f ? 1 : 0];
    }
};
}
