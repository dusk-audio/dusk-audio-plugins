#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>

namespace duskaudio::fetAllLaw
{
// FET BLACK's All buttons on the Modern curve: the constants the feedback loop (MultiCompModes::advanceFetFeedback)
// reads for that Ratio position in place of the other ratios' slow populations and turn-on law.
//
// Measured on the reference unit on 2026-12-21 and 22 at 1 kHz: six-second holds at 32 levels and 11 knob settings,
// five-second holds from rest, 20-250 ms bursts and level steps at 54 settings, and the settled level at 72 Attack and
// Release positions. On the holds the loop follows the reference's level within 0.09 dB rms from 50 ms on (0.2 dB with
// the slowest Attack in, which starts late just over the threshold); the feed-forward arm it replaces was 1.0 to 3.4 dB
// off. Five things set All apart from the loop at 4:1 to 20:1:
//
// - its settled transfer, and 1.2 dB more gain below it;
// - a memory of how long the level has been over the threshold: over seconds it lowers the threshold and slows both the
//   release and the attack;
// - a dead time before a slow Attack starts to charge (19.5 ms at the slow stop just over the threshold);
// - its own attack times, and a threshold that shifts with the Attack and Release knobs;
// - more distortion from the gain element while it is not reducing.

// The gain below the threshold over the other ratios'.
inline constexpr float kLinearGain = 1.14816f, kLinearGainDb = 1.200f;

// The memory's drive goes from 0 to 1, in amplitude, while the detector's peak (let go in kDrivePeakSeconds) rises
// between these two levels, in dB re the threshold control + 10. It is full from the knee up: held tones there show the
// same memory at every level. It follows within kDriveRiseSeconds and lets go in kDriveFallSeconds times the Release
// knob's resistance, kDriveFallStop + travel; `travel` is the pot's, 1 at the slow end and 0 from 0.85 up, as at the
// other ratios.
inline constexpr float kDriveLowDb = -13.9f, kDriveHighDb = -8.2f;
inline constexpr float kDrivePeakSeconds = 0.0063f;
inline constexpr double kDriveRiseSeconds = 0.0105, kDriveFallSeconds = 1.0499, kDriveFallStop = 0.0557;
// At full drive the memory fills toward 1 in kMemoryFillSeconds; without drive it empties in kMemoryEmptySeconds. The
// threshold stands 1 + kMemoryDepth (1 - memory) times, in amplitude, above where it settles with the memory full.
inline constexpr double kMemoryDepth = 0.7238, kMemoryFillSeconds = 1.747, kMemoryEmptySeconds = 3.342;
// Full, it makes the release 1 + kMemoryReleaseSlowing and the attack 1 + kMemoryAttackSlowing times slower.
inline constexpr double kMemoryReleaseSlowing = 1.312;
inline constexpr double kMemoryAttackSlowing = 0.470;

// The release: (kReleaseStop + travel) kReleaseSeconds, times 1 + reduction / kReleaseDepthDb.
inline constexpr float kReleaseSeconds = 0.02091f, kReleaseStop = 0.0653f, kReleaseDepthDb = 5.818f;

// The dead time: charge starts once the overshoot, integrated over time, has reached 1 / onsetFillPerSecond(). Once the
// reduction has let go to kOnsetHoldDb, the integral empties linearly in kOnsetEmptySeconds (kReleaseStop + travel).
inline constexpr float kOnsetEmptySeconds = 1.5f, kOnsetHoldDb = 0.1f;
inline float onsetFillPerSecond(float attackPosition) noexcept
{
    return 58.5f * (1.0f + 44.8f * attackPosition) * (1.0f + 1.3f * attackPosition);
}

// The attack time over the Attack knob, log-linear between the measured positions.
inline float attackSeconds(float attackPosition) noexcept
{
    constexpr std::array<float, 10> positions{{
        0.0f, 0.0625f, 0.125f, 0.25f, 0.375f, 0.5f, 0.625f, 0.75f, 0.875f, 1.0f}};
    constexpr std::array<float, 10> microseconds{{
        125.17f, 115.74f, 112.14f, 90.721f, 74.069f, 58.145f, 42.784f, 28.479f, 13.415f, 2.5519f}};
    const float a = std::clamp(attackPosition, 0.0f, 1.0f);
    size_t i = 1;
    while (i + 1 < positions.size() && a > positions[i]) ++i;
    const float fraction = (a - positions[i - 1]) / (positions[i] - positions[i - 1]);
    return 1.0e-6f * microseconds[i - 1] * std::pow(microseconds[i] / microseconds[i - 1], fraction);
}

// The threshold's shift over the Attack and Release knobs, in dB, with the memory full: solved so that a settled -12
// dBFS tone at Input .5 sits on the reference's level at each of the 72 positions, bilinear between them.
inline float loadDb(float attackPosition, float releasePosition) noexcept
{
    constexpr std::array<float, 8> attack{{0.0f, 0.0625f, 0.095f, 0.25f, 0.5f, 0.75f, 0.875f, 1.0f}};
    constexpr std::array<float, 9> release{{
        0.0f, 0.25f, 0.5f, 0.66595459f, 0.75f, 0.8f, 0.85f, 0.925f, 1.0f}};
    constexpr float load[8][9] = {
        {0.6851f, 0.8119f, 0.3491f, -0.1740f, -0.3852f, -0.3568f, 0.2468f, -0.3567f, -0.9908f},
        {0.7000f, 0.8268f, 0.3600f, -0.1694f, -0.3908f, -0.3687f, 0.2248f, -0.3790f, -1.0130f},
        {0.3466f, 0.4889f, -0.0622f, -0.7011f, -0.9964f, -1.0233f, -0.5283f, -1.1827f, -1.8944f},
        {0.3942f, 0.5186f, -0.0360f, -0.6839f, -1.0207f, -1.1102f, -0.8138f, -1.4117f, -2.0634f},
        {0.6816f, 0.7322f, 0.1811f, -0.5009f, -0.9292f, -1.2136f, -1.4860f, -1.9712f, -2.4951f},
        {1.2463f, 1.2547f, 0.6354f, -0.0002f, -0.3608f, -0.5750f, -0.7619f, -1.1126f, -1.4619f},
        {1.8685f, 1.8488f, 1.1265f, 0.4665f, 0.1002f, -0.0997f, -0.2415f, -0.5294f, -0.7834f},
        {1.7484f, 1.7302f, 1.0997f, 0.5476f, 0.2830f, 0.1456f, 0.0095f, -0.2183f, -0.4103f}
    };
    const auto place = [](const auto& nodes, float x, size_t& low) noexcept {
        x = std::clamp(x, nodes.front(), nodes.back());
        low = 0;
        while (low + 2 < nodes.size() && x > nodes[low + 1]) ++low;
        return (x - nodes[low]) / (nodes[low + 1] - nodes[low]);
    };
    size_t a = 0, r = 0;
    const float u = place(attack, attackPosition, a);
    const float v = place(release, releasePosition, r);
    return (1.0f - u) * ((1.0f - v) * load[a][r] + v * load[a][r + 1])
        + u * ((1.0f - v) * load[a + 1][r] + v * load[a + 1][r + 1]);
}

// A table read linearly between its nodes, held at its ends.
template <size_t N>
inline float readTable(const std::array<float, N>& nodes, const std::array<float, N>& values, float x) noexcept
{
    x = std::clamp(x, nodes.front(), nodes.back());
    size_t low = 0;
    while (low + 2 < N && x > nodes[low + 1]) ++low;
    return values[low] + (x - nodes[low]) / (nodes[low + 1] - nodes[low]) * (values[low + 1] - values[low]);
}

// How much higher the knee stands away from the nominal Attack and Release, in dB: this much where the reduction
// starts, fading with it over kKneeLiftDepthDb. The dead time is measured from the threshold without it.
inline constexpr float kKneeLiftDepthDb = 5.0f;
inline float kneeLiftDb(float attackPosition, float releasePosition) noexcept
{
    constexpr std::array<float, 5> attack{{0.0f, 0.25f, 0.5f, 0.75f, 1.0f}};
    constexpr std::array<float, 5> attackLift{{0.50f, 0.0f, 0.0f, 0.17f, 0.74f}};
    constexpr std::array<float, 6> release{{0.0f, 0.25f, 0.5f, 0.66595459f, 0.85f, 1.0f}};
    constexpr std::array<float, 6> releaseLift{{-0.14f, -0.13f, -0.05f, 0.03f, 0.26f, 0.27f}};
    return readTable(attack, attackLift, attackPosition) + readTable(release, releaseLift, releasePosition);
}

// With no reduction the gain element of All distorts more than at the other ratios, by an amount that follows the
// threshold's shift: this much, in dB, on its second and third harmonics. It fades out over the first
// kRestColourFadeDb of reduction.
inline constexpr float kRestColourFadeDb = 1.6f;
inline float restEvenDb(float attackPosition, float releasePosition) noexcept
{
    constexpr std::array<float, 5> attack{{0.0f, 0.25f, 0.5f, 0.75f, 1.0f}};
    constexpr std::array<float, 5> byAttack{{0.15f, 0.50f, 0.0f, -0.95f, -2.50f}};
    constexpr std::array<float, 6> release{{0.0f, 0.25f, 0.5f, 0.66595459f, 0.85f, 1.0f}};
    constexpr std::array<float, 6> byRelease{{6.15f, 6.10f, 6.65f, 7.35f, 8.45f, 9.30f}};
    return readTable(attack, byAttack, attackPosition) + readTable(release, byRelease, releasePosition);
}
inline float restOddDb(float attackPosition, float releasePosition) noexcept
{
    constexpr std::array<float, 5> attack{{0.0f, 0.25f, 0.5f, 0.75f, 1.0f}};
    constexpr std::array<float, 5> byAttack{{0.50f, 0.90f, 0.0f, -1.90f, -5.00f}};
    constexpr std::array<float, 6> release{{0.0f, 0.25f, 0.5f, 0.66595459f, 0.85f, 1.0f}};
    constexpr std::array<float, 6> byRelease{{-2.80f, -2.90f, -1.90f, -0.80f, 0.60f, 1.60f}};
    return readTable(attack, byAttack, attackPosition) + readTable(release, byRelease, releasePosition);
}

// The memory's drive at a steady driven peak level (dB re the threshold control + 10).
inline double steadyDrive(double levelDb) noexcept
{
    const auto gain = [](double db) noexcept { return std::pow(10.0, db / 20.0); };
    return std::clamp((gain(levelDb) - gain(kDriveLowDb)) / (gain(kDriveHighDb) - gain(kDriveLowDb)), 0.0, 1.0);
}

// What the memory settles at under a steady drive.
inline double steadyMemory(double drive) noexcept
{
    const double fill = drive / kMemoryFillSeconds, empty = (1.0 - drive) / kMemoryEmptySeconds;
    return fill / (fill + empty);
}

// The settled transfer at Attack .5 and Release .666: the reduction, below the linear gain, of a sine held at a driven
// peak level (dB re the threshold control + 10, before that position's loadDb()) until the memory has settled. Solved
// from six-second holds at Input 1.0, and near the knee from tones at rest, past which the memory lowers the threshold
// slowly; linear between the points. The first is the knee, the last where the detector reaches its plateau.
struct SettledPoint
{
    double drivenDb, reductionDb;
};
inline constexpr std::array<SettledPoint, 33> kSettled{{
    {-7.7, 0.0000}, {-7.5, 0.0654}, {-7.3, 0.1498}, {-7.1, 0.2960}, {-6.85, 0.4633},
    {-6.5, 0.7142}, {-6, 1.0890}, {-5.5, 1.4821}, {-5, 1.8920}, {-4, 2.7131},
    {-3, 3.5975}, {-2, 4.4773}, {-1, 5.3822}, {0, 6.2870}, {2, 8.1270},
    {4, 9.9797}, {6, 11.8572}, {8, 13.7066}, {10, 15.6581}, {12, 17.5431},
    {14.5, 19.9876}, {17, 22.4018}, {20, 25.2890}, {23, 28.1387}, {26, 31.0748},
    {29, 33.9766}, {32, 36.8751}, {34, 38.7753}, {35, 39.7091}, {36, 40.7960},
    {37, 41.5877}, {38, 42.8228}, {38.23, 42.9620}
}};
// Past the plateau the level goes on at this many dB of reduction per dB; the loop's own floor there is much steeper.
inline constexpr double kSlopePastPlateau = 0.95953144;

// That transfer as the loop reads it: the output level at which a settled sine holds a reduction, at the reference
// threshold control and with the memory full, and its slope in dB per dB of reduction. On a uniform grid in the
// square root of the reduction, the loop's own coordinate, which keeps the knee's start finite.
struct SettledLaw
{
    static constexpr int kSegments = 2048;
    static constexpr float kMaximumRoot = 7.74596669f;   // sqrt(60 dB), the loop's own bound
    std::array<float, kSegments + 1> level{};
    std::array<float, kSegments> slope{};
    std::array<float, kSegments + 1> knee{};      // exp(-reduction / kKneeLiftDepthDb)
    std::array<float, kSegments> kneeSlope{};
    float maximumReductionDb = static_cast<float>(kSettled.back().reductionDb);   // at the detector's plateau

    SettledLaw() noexcept
    {
        size_t point = 0;
        for (int i = 0; i <= kSegments; ++i)
        {
            const double reduction = reductionAt(i);
            while (point + 2 < kSettled.size() && reduction > kSettled[point + 1].reductionDb) ++point;
            const auto &from = kSettled[point], &to = kSettled[point + 1];
            const double driven = reduction > to.reductionDb
                ? to.drivenDb + (reduction - to.reductionDb) / kSlopePastPlateau
                : from.drivenDb + (reduction - from.reductionDb) * (to.drivenDb - from.drivenDb)
                    / (to.reductionDb - from.reductionDb);
            const double memory = steadyMemory(steadyDrive(std::min(driven, kSettled.back().drivenDb)));
            const double missing = 20.0 * std::log10(1.0 + kMemoryDepth * (1.0 - memory));
            level[static_cast<size_t>(i)] = static_cast<float>(driven - reduction - missing);
            knee[static_cast<size_t>(i)] = static_cast<float>(std::exp(-reduction / kKneeLiftDepthDb));
        }
        for (int i = 0; i < kSegments; ++i)
        {
            const size_t n = static_cast<size_t>(i);
            const double step = reductionAt(i + 1) - reductionAt(i);
            slope[n] = static_cast<float>((static_cast<double>(level[n + 1]) - level[n]) / step);
            kneeSlope[n] = static_cast<float>((static_cast<double>(knee[n + 1]) - knee[n]) / step);
        }
    }
    static double reductionAt(int node) noexcept
    {
        const double root = std::sqrt(60.0) * node / kSegments;
        return root * root;
    }
    // The level at sqrt(reduction) `root`, with the knee `liftDb` higher, and its slope.
    float at(float root, float liftDb, float& slopeThere) const noexcept
    {
        const float x = std::min(std::max(root, 0.0f), kMaximumRoot) * (static_cast<float>(kSegments) / kMaximumRoot);
        const size_t i = static_cast<size_t>(std::min(static_cast<int>(x), kSegments - 1));
        const float fraction = x - static_cast<float>(i);
        slopeThere = slope[i] + liftDb * kneeSlope[i];
        return level[i] + fraction * (level[i + 1] - level[i])
            + liftDb * (knee[i] + fraction * (knee[i + 1] - knee[i]));
    }
};
}
