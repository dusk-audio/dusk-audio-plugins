// Copyright (C) 2026 Dusk Audio, GNU GPL v3.0 or later (see repository LICENSE).
// FET BLUE's gain element: how it bends the signal it turns down.
//
// With x its output, in the unit of the amplifier behind it (FetBlueVoice::amplifier), it hands on
//
//     x (1 + level + even x + odd |x| + cubic x^2)
//
// where all four follow the gain it stands at: `even` and `odd` are its second and third harmonics, which rise with its
// output and not with that output's square, and `cubic`, one a side, is what large signals add. `even` and `odd` have
// two layers: one is always there, the other goes with the knobs' gain over the one at which the ratio network does not
// load the circuit (`excess`), the gain that also lowers the amplifier's ceiling. None has the element switched out.
//
// Read off recordings of the reference on 2026-12-22: tones at 100 Hz, 1 kHz and 5 kHz from -60 to 0 dBFS at 600
// settings of its knobs, and the waveforms of 1,800 pulses up to four times full scale, with the amplifier's own curve
// taken out. These curves serve every Ratio, Attack and Release once the gain is counted from the 4:1 button's at rest:
// a pair of buttons that rests 1.8 dB higher stands 1.8 dB further up them. The harmonics agree within 1 dB down to
// -65 dBc. The curves bend about every dB, so they are tables.
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>

namespace duskaudio::fetBlueCell
{
// The gains of the tables: 32 an octave from 2^-7 to 1.25, evenly spaced inside it, and linear between them.
inline constexpr int kRowsPerOctave = 32, kRows = 7 * kRowsPerOctave + 9;
inline constexpr float kLowestGain = 0.0078125f, kHighestGain = 1.25f;

// Linear over the rows between the knots, and level beyond them.
struct ElementKnot { int row; float level, even, odd; };
inline constexpr std::array<ElementKnot, 77> kElement{{
    {1, -0.0255f, 1.2083f, 0.6338f}, {12, -0.0177f, 0.7949f, 0.2377f}, {17, -0.0155f, 0.7545f, 0.2278f},
    {22, -0.0143f, 0.7033f, 0.2490f}, {27, -0.0138f, 0.6913f, 0.2268f}, {32, -0.0134f, 0.6151f, 0.1803f},
    {36, -0.0128f, 0.6095f, 0.2276f}, {39, -0.0120f, 0.5755f, 0.2151f}, {43, -0.0103f, 0.4400f, 0.1604f},
    {47, -0.0083f, 0.4662f, 0.1782f}, {51, -0.0065f, 0.4320f, 0.1365f}, {56, -0.0058f, 0.3959f, 0.1692f},
    {62, -0.0049f, 0.3921f, 0.1658f}, {66, -0.0045f, 0.3507f, 0.1643f}, {69, -0.0045f, 0.3777f, 0.1660f},
    {72, -0.0051f, 0.3788f, 0.1407f}, {76, -0.0057f, 0.3074f, 0.1471f}, {80, -0.0067f, 0.3493f, 0.1570f},
    {85, -0.0075f, 0.3292f, 0.1404f}, {90, -0.0064f, 0.3241f, 0.1541f}, {95, -0.0055f, 0.3052f, 0.1805f},
    {99, -0.0054f, 0.2654f, 0.1169f}, {101, -0.0040f, 0.2551f, 0.0087f}, {102, -0.0035f, 0.2457f, 0.0821f},
    {104, -0.0022f, 0.2110f, 0.1864f}, {106, -0.0032f, 0.2190f, 0.1473f}, {108, -0.0032f, 0.2291f, 0.0798f},
    {111, -0.0030f, 0.2180f, 0.0694f}, {114, -0.0030f, 0.2115f, 0.0772f}, {118, -0.0022f, 0.2098f, 0.0996f},
    {121, -0.0016f, 0.1962f, 0.0848f}, {126, -0.0011f, 0.1732f, 0.0836f}, {129, -0.0007f, 0.1509f, 0.0855f},
    {131, -0.0003f, 0.1353f, 0.0840f}, {134, 0.0004f, 0.1226f, 0.0796f}, {137, 0.0008f, 0.1294f, 0.0430f},
    {139, 0.0009f, 0.1467f, 0.0504f}, {142, 0.0013f, 0.1223f, -0.0064f}, {144, 0.0014f, 0.1091f, 0.0210f},
    {147, 0.0011f, 0.0934f, 0.0061f}, {151, 0.0021f, 0.0991f, 0.0017f}, {155, 0.0021f, 0.0921f, -0.0057f},
    {159, 0.0023f, 0.0835f, -0.0237f}, {162, 0.0022f, 0.0702f, -0.0390f}, {166, 0.0026f, 0.0611f, -0.0658f},
    {168, 0.0023f, 0.0570f, -0.0797f}, {170, 0.0027f, 0.0510f, -0.0848f}, {173, 0.0029f, 0.0404f, -0.0944f},
    {177, 0.0034f, 0.0255f, -0.0952f}, {181, 0.0036f, 0.0106f, -0.0925f}, {186, 0.0041f, -0.0032f, -0.0913f},
    {191, 0.0044f, -0.0112f, -0.0919f}, {194, 0.0044f, -0.0145f, -0.0956f}, {197, 0.0049f, -0.0081f, -0.1108f},
    {199, 0.0049f, -0.0105f, -0.1079f}, {200, 0.0051f, -0.0117f, -0.1043f}, {203, 0.0052f, -0.0187f, -0.0944f},
    {206, 0.0052f, -0.0221f, -0.0863f}, {210, 0.0054f, -0.0133f, -0.0946f}, {212, 0.0054f, -0.0147f, -0.0872f},
    {214, 0.0057f, -0.0150f, -0.0784f}, {215, 0.0058f, -0.0210f, -0.0622f}, {216, 0.0056f, -0.0402f, -0.0242f},
    {218, 0.0047f, -0.0707f, 0.0372f}, {219, 0.0036f, -0.0729f, 0.0586f}, {220, 0.0021f, -0.0635f, 0.0729f},
    {221, 0.0006f, -0.0264f, 0.0324f}, {222, 0.0f, -0.0040f, 0.0066f}, {223, 0.0f, 0.0148f, 0.0218f},
    {224, 0.0f, 0.0256f, 0.0363f}, {225, 0.0f, 0.0596f, 0.0962f}, {226, 0.0f, 0.1068f, 0.1299f},
    {227, 0.0f, 0.1285f, 0.1407f}, {229, 0.0f, 0.1308f, 0.1352f}, {230, 0.0001f, 0.1302f, 0.1399f},
    {231, -0.0001f, 0.1298f, 0.1354f}, {232, 0.0f, 0.1320f, 0.1251f}}};

// The layer that goes with `excess`.
struct ExcessKnot { int row; float even, odd; };
inline constexpr std::array<ExcessKnot, 18> kExcess{{
    {73, 0.2426f, -0.0024f}, {96, 0.1544f, -0.0474f}, {110, 0.1002f, -0.0679f}, {125, 0.0428f, -0.1470f},
    {137, 0.0267f, -0.1283f}, {150, 0.0020f, -0.2155f}, {164, 0.0070f, -0.2595f}, {173, -0.0435f, -0.2851f},
    {185, -0.0642f, -0.2805f}, {196, -0.0869f, -0.2789f}, {202, -0.0936f, -0.2702f}, {207, -0.0819f, -0.2771f},
    {212, -0.1008f, -0.2405f}, {216, -0.1456f, -0.1462f}, {220, -0.1110f, -0.1221f}, {224, -0.0347f, -0.0406f},
    {226, -0.0064f, -0.0196f}, {232, 0.0087f, 0.0138f}}};

// `cubic`, by side.
struct CubicKnot { int row; float positive, negative; };
inline constexpr std::array<CubicKnot, 23> kCubic{{
    {83, -0.0200f, 0.0674f}, {96, -0.0230f, 0.0503f}, {115, -0.0292f, 0.0142f}, {128, -0.0221f, -0.0042f},
    {137, -0.0141f, -0.0229f}, {148, -0.0044f, -0.0112f}, {160, 0.0041f, -0.0009f}, {173, 0.0177f, 0.0026f},
    {189, 0.0317f, -0.0197f}, {198, 0.0368f, -0.0116f}, {205, 0.0367f, -0.0362f}, {211, 0.0345f, -0.0170f},
    {216, 0.0156f, -0.0543f}, {219, 0.0006f, -0.0989f}, {220, -0.0020f, -0.0949f}, {222, 0.0051f, 0.0094f},
    {224, 0.0267f, 0.0871f}, {225, 0.0490f, 0.1600f}, {226, 0.0441f, 0.1758f}, {228, 0.0274f, 0.1908f},
    {229, 0.0226f, 0.1960f}, {231, 0.0312f, 0.1954f}, {232, 0.0319f, 0.1953f}}};

// What goes with `excess` in `cubic`, over the rows above the 4:1 button's rest: five pairs of buttons rest up there, and
// bend so until something charges the detector. At Attack's slow stop, where the knobs ask for up to 1.8 times the gain,
// that lasts for several cycles of a hit. One pair of values serves the five (first half cycles of bursts from rest at
// three slow Attacks, within 0.07 dB up to 20:1's threshold, 0.15 for 2:1 with 20:1).
inline constexpr int kFirstRowAtRest = 226;
inline constexpr float kRestExcessPositive = -0.3775f, kRestExcessNegative = -0.2051f;

template <class Knot, size_t N>
constexpr float readKnots(const std::array<Knot, N>& knots, float Knot::* value, int row) noexcept
{
    size_t k = 0;
    while (k + 2 < N && row > knots[k + 1].row) ++k;
    const Knot &low = knots[k], &high = knots[k + 1];
    if (row <= low.row) return low.*value;
    if (row >= high.row) return high.*value;
    return low.*value + (high.*value - low.*value) * static_cast<float>(row - low.row) / static_cast<float>(high.row - low.row);
}

// Everything at one gain, by side: the share a sample of size a is raised by is
// level + a (slope + excess * more + a (square + excess * moreSquare)).
struct Row
{
    struct Side { float slope, more, square, moreSquare; } positive, negative;
    float level;
};
inline constexpr std::array<Row, kRows + 1> kTable = [] {
    std::array<Row, kRows + 1> table{};
    for (int i = 0; i <= kRows; ++i)
    {
        const int row = std::min(i, kRows - 1);   // the last one twice, for the interval above it
        const float even = readKnots(kElement, &ElementKnot::even, row), odd = readKnots(kElement, &ElementKnot::odd, row);
        const float moreEven = readKnots(kExcess, &ExcessKnot::even, row), moreOdd = readKnots(kExcess, &ExcessKnot::odd, row);
        const float cubicUp = readKnots(kCubic, &CubicKnot::positive, row), cubicDown = readKnots(kCubic, &CubicKnot::negative, row);
        const bool rests = row >= kFirstRowAtRest;
        table[static_cast<size_t>(i)] = {{odd + even, moreOdd + moreEven, cubicUp, rests ? kRestExcessPositive : 0.0f},
                                         {odd - even, moreOdd - moreEven, cubicDown, rests ? kRestExcessNegative : 0.0f},
                                         readKnots(kElement, &ElementKnot::level, row)};
    }
    return table;
}();

// Where a sample stands in the table: its side at the two rows its gain lies between.
struct Place
{
    const Row* row;
    const Row::Side *low, *high;
    float way;

    Place(float x, float gain) noexcept
    {
        static_assert(sizeof(float) == sizeof(std::uint32_t) && std::numeric_limits<float>::is_iec559);
        static_assert(kRowsPerOctave == 32 && kLowestGain == 1.0f / 128.0f && kHighestGain == 1.25f);
        // A float's exponent and top five mantissa bits count the rows; the bits below them are the way to the next.
        constexpr std::uint32_t lowest = (127u - 7u) << 5;
        const float held = std::min(std::max(gain, kLowestGain), kHighestGain);
        std::uint32_t bits;
        std::memcpy(&bits, &held, sizeof bits);
        row = &kTable[(bits >> 18) - lowest];
        way = static_cast<float>(static_cast<std::int32_t>(bits & 0x3ffffu)) * (1.0f / 262144.0f);
        low = x < 0.0f ? &row[0].negative : &row[0].positive;
        high = x < 0.0f ? &row[1].negative : &row[1].positive;
    }
    float read(float Row::Side::* value) const noexcept { return low->*value + way * (high->*value - low->*value); }
    float level() const noexcept { return row[0].level + way * (row[1].level - row[0].level); }
};

// No bend takes more than this share of a sample away. (A signal on its own stays far inside it.)
inline constexpr float kFloor = -0.6f;

// One sample behind the element: `x` its output, `gain` its gain re the 4:1 button's at rest. A larger sample never comes
// out smaller: past a top of its polynomial the element stands at that top, as the reference's flat crests do.
inline float bend(float x, float gain, float excess) noexcept
{
    const Place at(x, gain);
    const float unit = 1.0f + at.level(), square = at.read(&Row::Side::square) + excess * at.read(&Row::Side::moreSquare);
    const float slope = at.read(&Row::Side::slope) + excess * at.read(&Row::Side::more);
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

// The second layer alone: what it leaves of each unit of the same sample.
inline float excessBend(float x, float gain, float excess) noexcept
{
    return 1.0f + std::max(excess * std::abs(x) * Place(x, gain).read(&Row::Side::more), kFloor);
}
} // namespace duskaudio::fetBlueCell
