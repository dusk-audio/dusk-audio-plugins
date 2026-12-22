#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <limits>

namespace duskaudio::fetBlueCell
{
// FET BLUE's gain element bends the signal as well as turning it down. With x the element's output, in the amplifier's
// coordinates (FetVoice::amplifierPieces), it hands on
//
//     x + even x^2 + odd x (|x| - settled)
//
// and all three follow the gain the element stands at.
//
// Measured on the reference unit on 2026-12-22: 5 kHz ladders from -60 to 0 dBFS in 0.5 dB steps at every Ratio
// position and Inputs .25 to 1, the amplifier's own curve taken out. The second and third harmonics left over sit at a
// curve's own phases and rise with the element's output, not with its square, and over 0 to 40 dB of reduction they
// fall on one pair of curves for every Ratio, Input, Attack and Release once the gain is counted from the 4:1 button's
// at rest: a pair of buttons that rests 1.8 dB higher sits 1.8 dB further up the same curves. The curves bend about
// every dB, so they are a table. `settled` keeps the odd term from adding to the fundamental at the level 4:1 settles
// at with that gain, which the static law already counts; it is 0 at rest, where the level is the signal's own.

// 16 gains per octave from 2^-7 to 1.25, linear between them: {even, odd, settled}.
inline constexpr int kGainsPerOctave = 16;
inline constexpr float kLowestGain = 0.0078125f, kHighestGain = 1.25f;
inline constexpr std::array<std::array<float, 3>, 117> kLaw{{
    {{0.98933f, 0.35205f, 0.11468f}}, {{0.96592f, 0.35071f, 0.11468f}}, {{0.94251f, 0.34937f, 0.11468f}},
    {{0.91566f, 0.33263f, 0.11468f}}, {{0.89134f, 0.30746f, 0.11468f}}, {{0.88957f, 0.29524f, 0.11402f}},
    {{0.85556f, 0.28840f, 0.11284f}}, {{0.82264f, 0.27544f, 0.11174f}}, {{0.79811f, 0.26367f, 0.11071f}},
    {{0.77080f, 0.25227f, 0.10975f}}, {{0.74654f, 0.24509f, 0.10886f}}, {{0.75191f, 0.23221f, 0.10801f}},
    {{0.70930f, 0.22217f, 0.10722f}}, {{0.67744f, 0.22267f, 0.10646f}}, {{0.68022f, 0.21412f, 0.10575f}},
    {{0.66780f, 0.21301f, 0.10508f}}, {{0.64991f, 0.20498f, 0.10444f}}, {{0.57251f, 0.19988f, 0.10324f}},
    {{0.58632f, 0.19463f, 0.10216f}}, {{0.55451f, 0.18453f, 0.10116f}}, {{0.53554f, 0.18240f, 0.10024f}},
    {{0.48082f, 0.18232f, 0.09938f}}, {{0.45113f, 0.17788f, 0.09859f}}, {{0.45446f, 0.17688f, 0.09785f}},
    {{0.46351f, 0.17368f, 0.09715f}}, {{0.40614f, 0.16579f, 0.09650f}}, {{0.42278f, 0.16754f, 0.09589f}},
    {{0.43515f, 0.16702f, 0.09530f}}, {{0.38571f, 0.16349f, 0.09475f}}, {{0.38963f, 0.16562f, 0.09423f}},
    {{0.40783f, 0.16914f, 0.09373f}}, {{0.38778f, 0.16510f, 0.09325f}}, {{0.35596f, 0.16407f, 0.09280f}},
    {{0.34178f, 0.16233f, 0.09194f}}, {{0.37540f, 0.16566f, 0.09116f}}, {{0.36977f, 0.15874f, 0.09043f}},
    {{0.36250f, 0.14564f, 0.08975f}}, {{0.34704f, 0.13652f, 0.08911f}}, {{0.30284f, 0.14257f, 0.08851f}},
    {{0.32311f, 0.14938f, 0.08795f}}, {{0.33944f, 0.15088f, 0.08741f}}, {{0.33324f, 0.14171f, 0.08691f}},
    {{0.32824f, 0.13811f, 0.08643f}}, {{0.32218f, 0.13660f, 0.08597f}}, {{0.31901f, 0.14234f, 0.08553f}},
    {{0.31874f, 0.15269f, 0.08511f}}, {{0.31214f, 0.15553f, 0.08470f}}, {{0.29957f, 0.16062f, 0.08431f}},
    {{0.29115f, 0.15813f, 0.08394f}}, {{0.26766f, 0.15646f, 0.08323f}}, {{0.26023f, 0.07622f, 0.08257f}},
    {{0.24289f, 0.05877f, 0.08194f}}, {{0.21077f, 0.16140f, 0.08135f}}, {{0.21134f, 0.14586f, 0.08079f}},
    {{0.22758f, 0.07412f, 0.08026f}}, {{0.22028f, 0.06910f, 0.07976f}}, {{0.21202f, 0.06386f, 0.07927f}},
    {{0.20964f, 0.07096f, 0.07881f}}, {{0.20923f, 0.08001f, 0.07836f}}, {{0.20712f, 0.08903f, 0.07793f}},
    {{0.19861f, 0.08202f, 0.07752f}}, {{0.19086f, 0.07675f, 0.07711f}}, {{0.18263f, 0.07209f, 0.07673f}},
    {{0.17226f, 0.07169f, 0.07635f}}, {{0.16083f, 0.07241f, 0.07599f}}, {{0.14173f, 0.07294f, 0.07529f}},
    {{0.13251f, 0.06865f, 0.07463f}}, {{0.12118f, 0.06696f, 0.07400f}}, {{0.12503f, 0.05080f, 0.07339f}},
    {{0.13136f, 0.03253f, 0.07282f}}, {{0.13367f, 0.01759f, 0.07227f}}, {{0.11987f, 0.01578f, 0.07173f}},
    {{0.10795f, 0.01257f, 0.07122f}}, {{0.09573f, 0.01089f, 0.07073f}}, {{0.09600f, 0.00492f, 0.07025f}},
    {{0.09640f, -0.00114f, 0.06979f}}, {{0.09755f, -0.00673f, 0.06934f}}, {{0.09575f, -0.01257f, 0.06890f}},
    {{0.09016f, -0.02180f, 0.06848f}}, {{0.08560f, -0.02952f, 0.06807f}}, {{0.08023f, -0.03714f, 0.06767f}},
    {{0.07291f, -0.05005f, 0.06690f}}, {{0.06588f, -0.06063f, 0.06616f}}, {{0.06104f, -0.07273f, 0.06545f}},
    {{0.05757f, -0.08553f, 0.06478f}}, {{0.05175f, -0.09425f, 0.06413f}}, {{0.04398f, -0.09897f, 0.06351f}},
    {{0.03676f, -0.10340f, 0.06291f}}, {{0.02911f, -0.10179f, 0.06232f}}, {{0.02184f, -0.09978f, 0.06176f}},
    {{0.01499f, -0.09901f, 0.06122f}}, {{0.00856f, -0.09994f, 0.06069f}}, {{0.00242f, -0.09902f, 0.06018f}},
    {{-0.00270f, -0.09806f, 0.05968f}}, {{-0.00582f, -0.09951f, 0.05920f}}, {{-0.00871f, -0.09694f, 0.05873f}},
    {{-0.01243f, -0.09691f, 0.05827f}}, {{-0.01212f, -0.10144f, 0.05739f}}, {{-0.00928f, -0.10924f, 0.05655f}},
    {{-0.00788f, -0.11457f, 0.05575f}}, {{-0.01192f, -0.10734f, 0.05499f}}, {{-0.01518f, -0.10182f, 0.05425f}},
    {{-0.01952f, -0.09426f, 0.05355f}}, {{-0.01998f, -0.09221f, 0.05287f}}, {{-0.01718f, -0.09337f, 0.05221f}},
    {{-0.01339f, -0.09695f, 0.05158f}}, {{-0.01484f, -0.08758f, 0.05097f}}, {{-0.01546f, -0.08084f, 0.05039f}},
    {{-0.03471f, -0.03304f, 0.04982f}}, {{-0.06615f, 0.02121f, 0.03498f}}, {{-0.07078f, 0.07047f, 0.00590f}},
    {{-0.00116f, 0.00426f, 0.0f}}, {{0.02112f, 0.03534f, 0.0f}}, {{0.09234f, 0.14322f, 0.0f}},
    {{0.12129f, 0.15390f, 0.0f}}, {{0.11671f, 0.15535f, 0.0f}}, {{0.11817f, 0.15282f, 0.0f}}}};

// What each Ratio position makes of them (the ratio network loads the circuit): scale and offset of the even term,
// scale and offset of the odd one. The first position has the element switched out.
struct Position { float evenScale, evenOffset, oddScale, oddOffset; };
inline constexpr std::array<Position, 11> kPositions{{
    {1.0f, 0.0f, 1.0f, 0.0f}, {0.977f, 0.00176f, 1.037f, -0.00048f}, {1.000f, 0.0f, 1.000f, 0.0f},
    {1.011f, -0.00159f, 1.003f, -0.00206f}, {1.033f, -0.00334f, 1.035f, -0.00679f},
    {0.992f, 0.00065f, 0.998f, 0.00060f}, {1.075f, -0.00524f, 1.000f, -0.01065f},
    {1.154f, -0.01337f, 1.131f, -0.04055f}, {1.030f, 0.00014f, 1.003f, -0.00809f},
    {1.156f, -0.01348f, 1.137f, -0.04557f}, {1.178f, -0.01663f, 1.300f, -0.06889f}}};

// How far over the settled levels the curve holds, from single 2.5 kHz cycles of 0.05 to 4 times full scale and both
// polarities in gaps of a tone that held the reduction: all the way for the even term and for an odd term that adds,
// but an odd term that takes away (the first 14 dB of reduction) stops growing at about this output.
inline constexpr float kCompressingReach = 1.1f;

// The most the bend may add to or take from the signal: under a half the curve cannot fold back.
inline constexpr float kBendLimit = 0.45f;

// The law of one position made ready to read: the output is x (level + even x + odd |x|), each term given at the lower
// gain of its interval with its slope over the interval.
struct Interval { float even, evenSlope, odd, oddSlope, level, levelSlope; };
using Table = std::array<Interval, kLaw.size()>;
inline constexpr std::array<Table, kPositions.size()> kTables = [] {
    std::array<Table, kPositions.size()> tables{};
    for (size_t p = 0; p < kPositions.size(); ++p)
        for (size_t i = kLaw.size(); i-- > 0;)
        {
            const Position& position = kPositions[p];
            const float even = kLaw[i][0] * position.evenScale + position.evenOffset;
            const float odd = kLaw[i][1] * position.oddScale + position.oddOffset;
            const float level = 1.0f - odd * kLaw[i][2];
            Interval& at = tables[p][i];
            at = {even, 0.0f, odd, 0.0f, level, 0.0f};
            if (i + 1 == kLaw.size()) continue;   // the highest gain has nothing above it
            const Interval& above = tables[p][i + 1];
            at.evenSlope = above.even - even;
            at.oddSlope = above.odd - odd;
            at.levelSlope = above.level - level;
        }
    return tables;
}();

// One sample behind the gain element: `x` its output, `gain` its gain re the 4:1 button's at rest.
inline float bend(float x, float gain, const Table& table) noexcept
{
    static_assert(sizeof(float) == sizeof(std::uint32_t) && std::numeric_limits<float>::is_iec559);
    static_assert(kGainsPerOctave == 16 && kLowestGain == 1.0f / 128.0f && kLaw.size() == 7 * 16 + 5);
    // A float's exponent and top four mantissa bits count sixteenths of an octave; the bits below them are the way
    // to the next one.
    constexpr std::uint32_t lowestBin = (127u - 7u) << 4;
    const float held = std::min(std::max(gain, kLowestGain), kHighestGain);
    std::uint32_t bits;
    std::memcpy(&bits, &held, sizeof bits);
    const Interval& at = table[(bits >> 19) - lowestBin];
    const float way = static_cast<float>(static_cast<std::int32_t>(bits & 0x7ffffu)) * (1.0f / 524288.0f);
    const float even = at.even + way * at.evenSlope, odd = at.odd + way * at.oddSlope;
    const float level = at.level + way * at.levelSlope;
    const float magnitude = x < 0.0f ? -x : x;
    const float reach = odd < 0.0f ? std::min(magnitude, kCompressingReach) : magnitude;
    return x * std::min(std::max(level + even * x + odd * reach, 1.0f - kBendLimit), 1.0f + kBendLimit);
}
} // namespace duskaudio::fetBlueCell
