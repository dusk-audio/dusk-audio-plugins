// Copyright (C) 2026 Dusk Audio, GNU GPL v3.0 or later (see repository LICENSE).
// The two FET modes: the feedback loop of MultiCompFetCircuit.hpp between a voice's pots, colour and output stage.
//
//     INPUT --high-pass--> gain --colour--> clamp --high-pass--> OUTPUT --line amplifier-->
//
// A voice says what its stages are; FetStage runs them on one or two channels, at the oversampled rate, a block at a
// time. On arm64 a stereo pair shares two-lane registers (MultiCompLanes.hpp); elsewhere its channels step in turn. A
// channel's arithmetic is the same either way.
#pragma once

#include "MultiCompFetBlueCellLaw.hpp"
#include "MultiCompFetCircuit.hpp"
#include "MultiCompLaneMath.hpp"
#include "MultiCompLanes.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>

namespace duskaudio
{
// A pot's law: dB at the 17 positions k / 16, linear between them.
using FetPot = std::array<float, 17>;
inline float fetPotDb(const FetPot& pot, float position) noexcept
{
    const float at = std::clamp(position, 0.0f, 1.0f) * 16.0f;
    const size_t low = std::min(static_cast<size_t>(at), pot.size() - 2);
    return pot[low] + (at - static_cast<float>(low)) * (pot[low + 1] - pot[low]);
}

// What a FET mode's controls ask of its stage. INPUT and OUTPUT are the parameters' dB (-20..40 and -20..20), which stand
// for the pots' travel; Attack and Release are pot positions.
struct FetControls
{
    float inputDb = 0.0f;
    float attack = 0.5f, release = 0.5f;
    float thresholdDb = -10.0f;    // FET BLACK's Threshold extension; the reference's threshold is at -10
    int ratio = 0;
    int headroomStep = 3;          // FET BLUE's, 4 dB each
    bool sideChainFilter = false;  // FET BLUE's
};

// The line amplifier behind OUTPUT: linear, sample for sample, up to `knee`, then a parabola into a flat ceiling.
struct FetLineAmplifier
{
    double positiveKnee, positiveCeiling, negativeKnee, negativeCeiling;
    double operator()(double x, double scale) const noexcept
    {
        const double knee = (x < 0.0 ? negativeKnee : positiveKnee) * scale;
        const double ceiling = (x < 0.0 ? negativeCeiling : positiveCeiling) * scale;
        const double over = std::abs(x) - knee, corner = 2.0 * (ceiling - knee);
        if (!(over > 0.0)) return x;
        return std::copysign(over < corner ? knee + over - over * over / (2.0 * corner) : ceiling, x);
    }
};

struct FetHighPass { double hz, q; };

// FET BLACK: Ratio 4:1, 8:1, 12:1, 20:1, All. Input / Output: the reference's pots (2026-09-16), read at 17 positions
// to 0.000 dB and between them to 0.01. Input's slow stop is -41.95 dB, not mute.
struct FetBlackVoice
{
    static constexpr int kRatios = 5, kAllButtons = 4;
    static constexpr bool kAttackDetent = false, kSideChainFilter = false;
    static constexpr FetHighPass kAhead{3.0176, 0.6949}, kBehind{7.1905, 0.7186};
    static constexpr FetLineAmplifier kLine{6.05, 6.63, 6.05, 6.63};
    static constexpr FetPot kInput{{-41.949972f, -40.349972f, -37.919972f, -35.199972f, -27.579973f, -25.519973f,
        -23.209974f, -17.159975f, -13.389977f, -9.519981f, -8.019983f, -6.429985f, -4.549989f, -0.419998f, -0.090000f,
        -0.030000f, 0.000000f}};
    static constexpr FetPot kOutput{{-99.990001f, -91.940000f, -66.070001f, -56.780000f, -47.990000f, -39.920000f,
        -33.170000f, -27.200001f, -21.810001f, -16.860000f, -12.900000f, -9.240000f, -6.060000f, -3.500000f, -1.529999f,
        -0.150000f, 0.000000f}};
    static constexpr float kInputTrimDb = 31.3535f, kOutputTrimDb = 12.8464f;

    // The colour ahead of OUTPUT, on the gain's product s over the level the loop holds it to: the element's own even
    // and odd terms, which follow the reduction, and the amplifier's. s + even(G) s^2 + odd(G) s^3 + fourth s^4 +
    // fifth s^5, then a hard stop. All buttons move both.
    struct Colour
    {
        std::array<double, 12> even, odd;   // at kColourReductionsDb
        double fourth, fifth, inputLimit, positiveStop, negativeStop;
    };
    static constexpr std::array<double, 12> kColourReductionsDb{{0.0, 2.5, 5.0, 7.5, 10.0, 13.0, 16.0, 19.0, 22.0, 25.0, 28.0, 32.0}};
    static constexpr std::array<Colour, 2> kColours{{
        {{{-.0091, -.0068, -.0045, -.0018, .0009, .0051, .0088, .0134, .0186, .0275, .0395, .0500}},
         {{-.0249, -.0262, -.0275, -.0290, -.0262, -.0222, -.0180, -.0105, -.0030, .0010, 0.0, 0.0}},
         0.0, .0012, 3.5, 2.9, 2.47},
        {{{-.0222, -.0090, -.0060, -.0010, .0030, .0070, .0120, .0175, .0245, .0355, .0480, .0600}},
         {{-.0273, -.0420, -.0440, -.0450, -.0430, -.0380, -.0310, -.0180, -.0100, -.0050, 0.0, 0.0}},
         .0048, -.0004, 3.2, 2.33, 1.96}}};
    // The same on an even grid, half a dB apart, up to where the deepest fitted slope ends.
    static constexpr int kColourSteps = 68;
    struct Terms { double even, odd; };
    static constexpr std::array<std::array<Terms, kColourSteps + 1>, 2> kColourTerms = [] {
        std::array<std::array<Terms, kColourSteps + 1>, 2> terms{};
        for (size_t c = 0; c < terms.size(); ++c)
            for (int i = 0; i <= kColourSteps; ++i)
            {
                const double x = 0.5 * i;
                size_t k = 0;
                while (k + 2 < kColourReductionsDb.size() && x > kColourReductionsDb[k + 1]) ++k;
                const double way = (x - kColourReductionsDb[k]) / (kColourReductionsDb[k + 1] - kColourReductionsDb[k]);
                const auto at = [&](const std::array<double, 12>& v) { return v[k] + way * (v[k + 1] - v[k]); };
                terms[c][static_cast<size_t>(i)] = {at(kColours[c].even), at(kColours[c].odd)};
            }
        return terms;
    }();

    struct Settings
    {
        const Colour* colour = &kColours[0];
        const Terms* terms = kColourTerms[0].data();
        double scale = 1.0, inverse = 1.0, lineScale = 1.0;
    };

    static const fetCircuit::Ratio& ratio(int position) noexcept { return fetCircuit::kBlackRatios[static_cast<size_t>(position)]; }
    static bool compresses(int) noexcept { return true; }

    // All buttons play 1.2 dB louder below the threshold. Returns the settings; inputDb and outputDb may be moved.
    static Settings settings(const FetControls& c, double knobGain, float& inputDb, float&) noexcept
    {
        const bool all = c.ratio == kAllButtons;
        if (all) inputDb += 1.2f;
        return {&kColours[all ? 1 : 0], kColourTerms[all ? 1 : 0].data(), knobGain, 1.0 / knobGain, 1.0};
    }

    // One sample behind the gain.
    template <class L>
    static typename L::D colour(const Settings& s, typename L::D y, typename L::D, typename L::D reduction) noexcept
    {
        using D = typename L::D;
        const auto K = [](double x) noexcept { return L::d(x); };
        const auto clamp = [](D x, D low, D high) noexcept { return lanes::vmin(lanes::vmax(x, low), high); };
        const Colour& c = *s.colour;
        double even[L::kLanes], odd[L::kLanes];
        for (int k = 0; k < L::kLanes; ++k)
        {
            const double at = std::min(2.0 * fetCircuit::Loop::kDbPerNeper * L::lane(reduction, k), kColourSteps - 1.0e-6);
            const int i = static_cast<int>(at);
            const double way = at - i;
            even[k] = s.terms[i].even + way * (s.terms[i + 1].even - s.terms[i].even);
            odd[k] = s.terms[i].odd + way * (s.terms[i + 1].odd - s.terms[i].odd);
        }
        const D x = clamp(y * K(s.scale), K(-c.inputLimit), K(c.inputLimit)), x2 = x * x;
        const D bent = x + x2 * (fromLanes<L>(even) + x * fromLanes<L>(odd) + x2 * (K(c.fourth) + x * K(c.fifth)));
        return clamp(bent, K(-c.negativeStop), K(c.positiveStop)) * K(s.inverse);
    }

    template <class L>
    static typename L::D fromLanes(const double* v) noexcept
    {
        if constexpr (L::kLanes == 1) return L::d(v[0]); else return L::d(v[0], v[1]);
    }
};

// FET BLUE's amplifier, behind the gain element and ahead of the Output pot, read off the reference's waveform with
// the gain element out (Ratio None; tools fet_ae/preamp_curve.py): 1 kHz staircases at Input .375 / .5 / .625 / .75 /
// 1, drive -40..+21.3 dB, every step's output against its input, one cubic B-spline (knots log-spaced to 0.005)
// fitted with a free DC per step (the low section behind it removes the even term's DC, which moves with the
// level) and every level weighted alike. The sines it predicts: gain change, H2, H3 within 0.01 / 0.1 / 0.1 dB of
// the reference from -40 to 0 dBFS at Input .375 (-0.00 / -64.6 / -74.6 dBc at -40, -1.43 / -33.3 / -27.6 at 0),
// H5 within 2.7 dB; its DC step at 0 dBFS (-0.023) is the one the post-burst transient needs (-0.025, below).
// Memoryless: the reference's H2 / H3 are the same at 50 Hz..5 kHz and sit at a curve's own phase (-179 deg).
inline constexpr std::array<float, 59> kFetBlueAmplifierBreaks{{
    -11.6144857f, -8.89057827f, -6.80549955f, -5.20942736f, -3.98767734f, -3.05246019f,
    -2.33657646f, -1.78858674f, -1.36911523f, -1.04802108f, -0.802232027f, -0.614087164f,
    -0.470067263f, -0.359823883f, -0.275435567f, -0.210838541f, -0.161391258f, -0.123540685f,
    -0.0945670828f, -0.0723885745f, -0.0554115139f, -0.0424160287f, -0.0324683338f, -0.0248536393f,
    -0.0190247949f, -0.0145629719f, -0.0111475652f, -0.00853316206f, -0.00653190725f, 0.0f,
    0.00653190725f, 0.00853316206f, 0.0111475652f, 0.0145629719f, 0.0190247949f, 0.0248536393f,
    0.0324683338f, 0.0424160287f, 0.0554115139f, 0.0723885745f, 0.0945670828f, 0.123540685f,
    0.161391258f, 0.210838541f, 0.275435567f, 0.359823883f, 0.470067263f, 0.614087164f,
    0.802232027f, 1.04802108f, 1.36911523f, 1.78858674f, 2.33657646f, 3.05246019f,
    3.98767734f, 5.20942736f, 6.80549955f, 8.89057827f, 11.6144857f}};

// Only Blue uses the piecewise amplifier. Its symmetric knots are more than
// 25% apart on either side of zero. Four equal bins per octave therefore
// contain at most one knot each. The two extremes are held by the caller.
inline int fetBlueAmplifierSegment(float x) noexcept
{
    static constexpr int centre = static_cast<int>(kFetBlueAmplifierBreaks.size() / 2);
    // Index by sign, exponent and the top two mantissa bits. Tiny
    // magnitudes use the central knot, including both signed zeros.
    struct Bin { float threshold; int knot; };
    static constexpr auto segments = [] {
        std::array<Bin, 2048> table{};
        float base = 1.0f / 256.0f;
        int index = 0;
        for (int bin = 0; bin < 1024; ++bin)
        {
            if (bin < 4 * (127 - 8) || bin >= 4 * (127 + 4))
            {
                table[bin] = table[1024 + bin] = {0.0f, centre};
                continue;
            }
            const float lower = base * (1.0f + 0.25f * (bin % 4));
            while (index + 1 < centre && kFetBlueAmplifierBreaks[centre + index + 1] < lower) ++index;
            const int right = centre + index + 1;
            const int left = centre - index - 1;
            table[bin] = {kFetBlueAmplifierBreaks[right], right};
            table[1024 + bin] = {kFetBlueAmplifierBreaks[left], left};
            if (bin % 4 == 3) base *= 2.0f;
        }
        return table;
    }();

    static_assert(sizeof(float) == sizeof(std::uint32_t) && std::numeric_limits<float>::is_iec559);
    std::uint32_t bits;
    std::memcpy(&bits, &x, sizeof bits);
    const Bin bin = segments[bits >> 21];
    return bin.knot - 1 + (x >= bin.threshold);
}

inline constexpr std::array<std::array<float, 4>, 58> kFetBlueAmplifierCubics{{
    {{-1.20368552f, 0.0141279018f, -0.0104253301f, 0.00192192779f}},
    {{-1.20371187f, 0.000112858092f, 0.00528013334f, -0.00192120764f}},
    {{-1.19793665f, -0.00292581227f, -0.00673747435f, 0.00396597525f}},
    {{-1.20364451f, 0.00587651785f, 0.0122524705f, -0.010114219f}},
    {{-1.19662094f, -0.00947625097f, -0.0248186793f, 0.028182039f}},
    {{-1.2041384f, 0.0180487018f, 0.0542502962f, -0.0886189789f}},
    {{-1.19592774f, -0.0405263565f, -0.136072338f, 0.365822673f}},
    {{-1.19879854f, 0.13990289f, 0.465328932f, -0.0956353694f}},
    {{-1.06529438f, 0.479804367f, 0.344980001f, -0.253374279f}},
    {{-0.884052098f, 0.62297672f, 0.100908972f, 0.300038844f}},
    {{-0.720379949f, 0.726959407f, 0.322147727f, -0.252162099f}},
    {{-0.573882103f, 0.821401834f, 0.179818675f, 0.169156387f}},
    {{-0.451348841f, 0.883722544f, 0.252904326f, -0.286554545f}},
    {{-0.351234555f, 0.929036558f, 0.158132121f, 0.0513582304f}},
    {{-0.271677703f, 0.956822813f, 0.171134233f, -0.313281536f}},
    {{-0.209240153f, 0.975010574f, 0.110423073f, -0.0236176327f}},
    {{-0.160761386f, 0.985757589f, 0.106919587f, -0.350900561f}},
    {{-0.123315752f, 0.992343366f, 0.0670742244f, -0.0560780987f}},
    {{-0.0945090503f, 0.996088862f, 0.062199872f, -0.378398508f}},
    {{-0.0723908097f, 0.998289526f, 0.0370229222f, -0.0753105581f}},
    {{-0.055432491f, 0.99948144f, 0.0331872664f, -0.418778539f}},
    {{-0.0424390621f, 1.00013185f, 0.0168605782f, 0.0151019692f}},
    {{-0.0324883722f, 1.00047183f, 0.0173112676f, -0.78293556f}},
    {{-0.0248694271f, 1.00059927f, -0.000574176491f, 1.15539646f}},
    {{-0.0190368798f, 1.00071025f, 0.019629702f, -4.73978949f}},
    {{-0.0145719172f, 1.00060236f, -0.0438146181f, 16.5043087f}},
    {{-0.0111543061f, 1.00088072f, 0.125292167f, -42.812088f}},
    {{-0.00853751041f, 1.00065792f, -0.210491925f, 49.4944534f}},
    {{-0.0065353848f, 1.00041008f, 0.0866611376f, -10.401165f}},
    {{0.0f, 1.00021088f, -0.117157191f, -10.6995697f}},
    {{0.00652530417f, 0.997310877f, -0.326822966f, 51.7204208f}},
    {{0.00852028374f, 0.996624172f, -0.0163057111f, -43.6103821f}},
    {{0.0111249695f, 0.995644689f, -0.358350992f, 17.0355816f}},
    {{0.0145219993f, 0.993793011f, -0.183800668f, -4.50339556f}},
    {{0.0189520698f, 0.991883874f, -0.244080752f, 1.2887603f}},
    {{0.0247255694f, 0.989169836f, -0.221544802f, -0.368999153f}},
    {{0.0322447866f, 0.985731661f, -0.229974255f, 0.0654852986f}},
    {{0.0420278497f, 0.981175661f, -0.228019968f, 0.0142680453f}},
    {{0.054740224f, 0.975256443f, -0.227463707f, -0.0501541309f}},
    {{0.0712314025f, 0.967489719f, -0.230018109f, 0.0423853248f}},
    {{0.0925762132f, 0.95734936f, -0.22719799f, -0.0406022556f}},
    {{0.120122351f, 0.944081604f, -0.230727166f, 0.0267055184f}},
    {{0.155527279f, 0.926730096f, -0.227694705f, -0.0142254457f}},
    {{0.200793117f, 0.904107988f, -0.229804933f, 0.0147462357f}},
    {{0.258240849f, 0.874603152f, -0.226947248f, -0.00261329487f}},
    {{0.330429405f, 0.836243927f, -0.227608845f, 0.026358353f}},
    {{0.419888794f, 0.787020206f, -0.218891338f, 0.00124553929f}},
    {{0.528698921f, 0.724048316f, -0.218353197f, 0.041876208f}},
    {{0.657474399f, 0.64633131f, -0.194716811f, 0.00976541732f}},
    {{0.804717243f, 0.552382648f, -0.187516108f, 0.0555291027f}},
    {{0.964589238f, 0.44913739f, -0.134025902f, 0.0185337719f}},
    {{1.13077486f, 0.346480727f, -0.110702731f, 0.0510140173f}},
    {{1.29579425f, 0.271110207f, -0.0268372502f, 0.00122115074f}},
    {{1.4765718f, 0.234562993f, -0.024214644f, -0.037167009f}},
    {{1.64435875f, 0.0917488337f, -0.128492311f, 0.0449903496f}},
    {{1.6467036f, -0.0207544584f, 0.0364086069f, -0.0113838399f}},
    {{1.66004133f, 0.00846791547f, -0.0180996731f, 0.00519200508f}},
    {{1.6460737f, 0.000706986175f, 0.0143775446f, -0.00535501074f}}}};

// FET BLUE: Ratio None, 2:1, 4:1, 8:1, 20:1 and the two-button pairs 2:1+4:1, 4:1+8:1, 8:1+20:1, 2:1+8:1, 4:1+20:1,
// 2:1+20:1, in the reference's own order. Input / Output: its pots, linear on the same 17 positions to the 0.01 dB the
// capture reads.
struct FetBlueVoice
{
    static constexpr int kRatios = 11, kNone = 0;
    static constexpr bool kAttackDetent = true, kSideChainFilter = true;
    static constexpr FetHighPass kAhead{4.19861269, 0.70767647}, kBehind{3.7668848, 1.67501724};
    // Clips one side 5.7 dB earlier than the other.
    static constexpr FetLineAmplifier kLine{4.5, 5.14, 2.38, 2.656};
    static constexpr FetPot kInput{{-36.30f, -34.50f, -30.50f, -28.80f, -26.10f, -22.10f, -21.30f, -16.70f, -13.50f,
        -9.20f, -7.70f, -6.20f, -4.10f, -0.50f, -0.30f, -0.10f, 0.0f}};
    static constexpr FetPot kOutput{{-100.0f, -61.90f, -45.80f, -40.30f, -35.70f, -31.40f, -28.70f, -26.90f, -26.00f,
        -25.20f, -20.80f, -18.10f, -14.80f, -9.00f, -3.40f, -0.01f, 0.0f}};
    static constexpr float kInputTrimDb = 37.940697f, kOutputTrimDb = 4.360566f;
    // The amplifier's unit: the driven level of a 0 dBFS sine at the reference Input.
    static constexpr float kAmplifierReferenceDb = 16.640697f;
    // Each position's linear gain re the 4:1's: the ratio network loads the circuit, and the gain element stands that
    // much further up its own curve. None has the element switched out, so its gain is the output's.
    static constexpr std::array<float, kRatios> kRatioGainsDb{{-0.1006f, -0.1002f, 0.0f, 0.1003f, -0.3004f, -0.0386f,
        1.2816f, 1.7017f, 1.7516f, 1.7517f, 1.3517f}};

    // Between the element and the amplifier the signal stops dead at a level that the ratio network and the Release
    // pot set. The positive side, over the Release positions; the negative one is a fixed share of it. The amplifier's
    // own curve ends at 1.646, so what stands above that is not reached.
    static constexpr std::array<float, 8> kStopReleases{{0.0f, 0.25f, 0.5f, 0.66595459f, 0.75f, 0.85f, 0.925f, 1.0f}};
    static constexpr double kNegativeStopShare = 0.73;
    static constexpr std::array<std::array<float, 8>, kRatios - 1> kStops{{
        {{1.552f, 1.547f, 1.607f, 1.674f, 1.712f, 1.761f, 1.803f, 1.843f}},
        {{1.561f, 1.549f, 1.587f, 1.636f, 1.670f, 1.708f, 1.743f, 1.779f}},
        {{1.505f, 1.509f, 1.516f, 1.558f, 1.594f, 1.645f, 1.694f, 1.750f}},
        {{1.507f, 1.527f, 1.516f, 1.498f, 1.489f, 1.474f, 1.458f, 1.443f}},
        {{1.525f, 1.501f, 1.610f, 1.739f, 1.817f, 1.921f, 2.004f, 2.084f}},
        {{1.452f, 1.454f, 1.443f, 1.427f, 1.420f, 1.414f, 1.409f, 1.407f}},
        {{1.227f, 1.196f, 1.073f, 0.975f, 0.924f, 0.866f, 0.828f, 0.790f}},
        {{1.492f, 1.483f, 1.514f, 1.545f, 1.561f, 1.583f, 1.598f, 1.612f}},
        {{1.140f, 1.151f, 1.071f, 1.000f, 0.962f, 0.922f, 0.895f, 0.870f}},
        {{1.080f, 1.084f, 0.966f, 0.882f, 0.846f, 0.815f, 0.801f, 0.799f}}}};

    // The side-chain filter the SC Filter switch puts between the gain and the rectifier: a +3 dB/octave tilt from
    // 30 Hz to 16 kHz, 0 dB near 285 Hz. Three shelves (s + zero) / (s + pole) fit it within 0.17 dB to 6 kHz.
    static constexpr std::array<double, 3> kFilterZerosHz{{40.489922, 373.68417, 3357.3923}},
        kFilterPolesHz{{126.97172, 1118.7278, 13168.484}};
    static constexpr double kFilterGainDb = 20.9;

    struct Settings
    {
        const fetBlueCell::Table* bend = nullptr;   // null: the element is out
        float drive = 1.0f, elementGain = 1.0f, positiveStop = 0.0f, negativeStop = 0.0f;
        double reference = 1.0, lineScale = 1.0;
    };

    static const fetCircuit::Ratio& ratio(int position) noexcept
    {
        return fetCircuit::kBlueRatios[static_cast<size_t>(std::max(position, 1) - 1)];
    }
    static bool compresses(int position) noexcept { return position != kNone; }

    // Headroom: each 4 dB step past 16 dB drives the gain element 4 dB harder and trims the output back, so the gain
    // below the threshold stays.
    static Settings settings(const FetControls& c, double, float& inputDb, float& outputDb) noexcept
    {
        const float headroomDb = 4.0f * static_cast<float>(c.headroomStep - 3);
        const float ratioDb = kRatioGainsDb[static_cast<size_t>(c.ratio)];
        inputDb += headroomDb;
        outputDb -= headroomDb;
        const auto linear = [](float db) noexcept { return std::pow(10.0, static_cast<double>(db) / 20.0); };
        Settings s;
        s.reference = linear(kAmplifierReferenceDb);
        s.lineScale = linear(-headroomDb);
        s.elementGain = 1.0f;
        if (compresses(c.ratio))
        {
            s.bend = &fetBlueCell::kTables[static_cast<size_t>(c.ratio)];
            s.elementGain = static_cast<float>(linear(ratioDb));
            size_t i = 1;
            while (i + 1 < kStopReleases.size() && c.release > kStopReleases[i]) ++i;
            const auto& row = kStops[static_cast<size_t>(c.ratio - 1)];
            s.positiveStop = row[i - 1] + (c.release - kStopReleases[i - 1]) / (kStopReleases[i] - kStopReleases[i - 1])
                * (row[i] - row[i - 1]);
            s.negativeStop = static_cast<float>(-kNegativeStopShare * s.positiveStop);
        }
        else
            outputDb += ratioDb;
        s.drive = static_cast<float>(s.elementGain / s.reference);
        return s;
    }

    // The amplifier on one sample in its own unit. Past the fitted range it holds its end values: the last piece's end
    // tangent turns down, and extended along it the output fell as the drive rose and crossed zero near 4.5 times the
    // edge.
    static float amplifier(float x) noexcept
    {
        constexpr size_t last = kFetBlueAmplifierCubics.size();
        x = std::min(std::max(x, kFetBlueAmplifierBreaks[0]), kFetBlueAmplifierBreaks[last]);
        const size_t i = x < kFetBlueAmplifierBreaks[last] && x > kFetBlueAmplifierBreaks[0]
            ? static_cast<size_t>(fetBlueAmplifierSegment(x)) : (x > 0.0f ? last - 1 : 0);
        const auto& c = kFetBlueAmplifierCubics[i];
        const float d = x - kFetBlueAmplifierBreaks[i];
        return ((c[3] * d + c[2]) * d + c[1]) * d + c[0];
    }

    template <class L>
    static typename L::D colour(const Settings& s, typename L::D y, typename L::D gain, typename L::D) noexcept
    {
        const auto one = [&s](double signal, double at) noexcept {
            float x = static_cast<float>(signal) * s.drive;
            if (s.bend != nullptr)
                x = std::clamp(fetBlueCell::bend(x, static_cast<float>(at) * s.elementGain, *s.bend), s.negativeStop, s.positiveStop);
            return static_cast<double>(amplifier(x)) * s.reference;
        };
        return L::map(one, y, gain);
    }
};

template <class Voice>
class FetStage
{
public:
    // The oversampled rate. A change of it keeps what the capacitors and the filters hold.
    void setRate(double newRate) noexcept
    {
        rate = newRate;
        ahead = highPass(Voice::kAhead);
        behind = highPass(Voice::kBehind);
        if constexpr (Voice::kSideChainFilter)
            for (size_t i = 0; i < shelves.size(); ++i) shelves[i] = shelf(Voice::kFilterZerosHz[i], Voice::kFilterPolesHz[i]);
        configured = false;
    }

    void reset() noexcept { channels = {}; }

    // The gain the audio got last, over the gain at rest.
    float gain(int channel) const noexcept { return static_cast<float>(channels[static_cast<size_t>(channel)].applied); }

    // `samples` host samples of `factor` phases on one or two channels. `audio` (and `key`, another signal for the
    // detectors, or null) are taken as scratch. `outputDb` is OUTPUT per host sample; `link` the share of the other
    // channel's level each detector reads; `easing` null, or per phase what the reduction the audio gets is divided by.
    void process(int channelCount, const FetControls& wanted, double link, int samples, int factor,
                 const float* outputDb, float* const* audio, float* const* key, const float* const* easing,
                 float* const* out) noexcept
    {
        if (samples <= 0 || channelCount < 1) return;
        configure(wanted);
        const Block block{link, samples, factor, outputDb, audio, key != nullptr ? key : audio, easing, out};
#if defined(__aarch64__) && !defined(MC2_FET_SINGLE_LANE)   // (verification builds step a pair in turn everywhere)
        if (channelCount == 2) { run<lanes::Lane2, 1>(block, key != nullptr); return; }
#endif
        if (channelCount == 2) run<lanes::Lane1, 2>(block, key != nullptr);
        else run<lanes::Lane1, 1>(block, key != nullptr);
    }

private:
    struct Block
    {
        double link;
        int samples, factor;
        const float* outputDb;
        float* const* audio;
        float* const* detector;
        const float* const* easing;
        float* const* out;
    };
    struct Section { double b0 = 1.0, b1 = 0.0, b2 = 0.0, a1 = 0.0, a2 = 0.0; };
    struct Channel
    {
        double node = 0.0, memory = 0.0, gain = 1.0, reduction = 0.0;
        double read1 = 0.0, read2 = 0.0;                   // what the detector read one and two samples ago
        double ahead1 = 0.0, ahead2 = 0.0, key1 = 0.0, key2 = 0.0, behind1 = 0.0, behind2 = 0.0;
        std::array<double, 3> filter{};
        double applied = 1.0;
    };

    double rate = 48000.0;
    Section ahead, behind;
    std::array<Section, 3> shelves{};
    std::array<Channel, 2> channels{};
    fetCircuit::Loop loop;
    typename Voice::Settings settings;
    FetControls controls;
    bool configured = false;
    double inputGain = 1.0;
    float outputTrimDb = 0.0f;
    float outputGainAt = std::numeric_limits<float>::quiet_NaN();   // the OUTPUT that outputGain is for
    double outputGain = 1.0;

    static bool same(const FetControls& a, const FetControls& b) noexcept
    {
        return a.inputDb == b.inputDb && a.attack == b.attack && a.release == b.release && a.thresholdDb == b.thresholdDb
            && a.ratio == b.ratio && a.headroomStep == b.headroomStep && a.sideChainFilter == b.sideChainFilter;
    }

    void configure(const FetControls& c) noexcept
    {
        if (configured && same(c, controls)) return;
        const bool ratioChanged = configured && c.ratio != controls.ratio;
        const fetCircuit::Loop before = loop;
        controls = c;
        controls.ratio = std::clamp(c.ratio, 0, Voice::kRatios - 1);
        const double threshold = std::pow(10.0, (-10.0 - static_cast<double>(c.thresholdDb)) / 20.0);
        loop.set(Voice::ratio(controls.ratio), Voice::kAttackDetent, c.attack, c.release,
                 Voice::compresses(controls.ratio) ? threshold : 0.0, rate);
        if (ratioChanged)
            for (auto& d : channels)
            {
                const double share = loop.takeOver(before, d.node, d.memory);
                d.node *= share;
                d.memory *= share;
            }
        float inputDb = Voice::kInputTrimDb + fetPotDb(Voice::kInput, (c.inputDb + 20.0f) / 60.0f);
        outputTrimDb = Voice::kOutputTrimDb;
        settings = Voice::settings(controls, loop.knobGain, inputDb, outputTrimDb);
        inputGain = std::pow(10.0, static_cast<double>(inputDb) / 20.0);
        outputGainAt = std::numeric_limits<float>::quiet_NaN();
        configured = true;
    }

    double outputGainFor(float outputDb) noexcept
    {
        if (outputDb != outputGainAt)
        {
            outputGainAt = outputDb;
            outputGain = std::pow(10.0, static_cast<double>(outputTrimDb + fetPotDb(Voice::kOutput, (outputDb + 20.0f) / 40.0f)) / 20.0);
        }
        return outputGain;
    }

    // Second-order high-pass, bilinear.
    Section highPass(const FetHighPass& f) const noexcept
    {
        const double w = std::tan(3.14159265358979323846 * f.hz / rate), n = 1.0 / (1.0 + w / f.q + w * w);
        return {n, -2.0 * n, n, 2.0 * (w * w - 1.0) * n, (1.0 - w / f.q + w * w) * n};
    }

    // One shelf of the side-chain filter, (s + zero) / (s + pole): its corners prewarped, bilinear, at 96 kHz, the rate
    // the voice was measured at. At any other rate the section keeps that response: the same pole in time, and the
    // numerator that meets it at DC and at the top of the band. Bilinear at each rate instead, the top shelf warped with
    // the rate and moved the reduction by up to 2.1 dB.
    Section shelf(double zeroHz, double poleHz) const noexcept
    {
        constexpr double pi = 3.14159265358979323846, measuredRate = 96000.0, k = 2.0 * measuredRate;
        const auto prewarp = [&](double hz) noexcept { return k * std::tan(pi * hz / measuredRate); };
        const double wz = prewarp(zeroHz), wp = prewarp(poleHz);
        const double b0 = (k + wz) / (k + wp), b1 = (wz - k) / (k + wp), a1 = (wp - k) / (k + wp);
        if (rate == measuredRate) return {b0, b1, 0.0, a1, 0.0};
        // |c0 + c1 e^-jw|^2
        const auto power = [](double c0, double c1, double w) noexcept {
            return c0 * c0 + c1 * c1 + 2.0 * c0 * c1 * std::cos(w);
        };
        const double topHz = std::min(0.5 * rate, 20000.0);
        const double w = 2.0 * pi * topHz / rate, measuredW = 2.0 * pi * topHz / measuredRate;
        const double pole = -std::pow(-a1, measuredRate / rate);
        const double sum = (b0 + b1) / (1.0 + a1) * (1.0 + pole);
        const double top = power(b0, b1, measuredW) / power(1.0, a1, measuredW) * power(1.0, pole, w);
        const double product = (sum * sum - top) / (2.0 * (1.0 - std::cos(w)));
        const double n0 = 0.5 * (sum + std::sqrt(std::max(0.0, sum * sum - 4.0 * product)));
        return {n0, sum - n0, 0.0, pole, 0.0};
    }

    template <class L>
    static typename L::D filtered(const Section& c, typename L::D x, typename L::D& z1, typename L::D& z2) noexcept
    {
        const auto y = L::d(c.b0) * x + z1;
        z1 = L::d(c.b1) * x - L::d(c.a1) * y + z2;
        z2 = L::d(c.b2) * x - L::d(c.a2) * y;
        return y;
    }

    // Lane k of group g is channel g + k: a pair is one group of two lanes or two groups of one.
    template <class L>
    static typename L::D load(const float* const* from, int group, int k) noexcept
    {
        if constexpr (L::kLanes == 1) return L::d(static_cast<double>(from[group][k]));
        else return L::d(static_cast<double>(from[0][k]), static_cast<double>(from[1][k]));
    }
    template <class L>
    static void store(float* const* to, int group, int k, typename L::D x) noexcept
    {
        for (int lane = 0; lane < L::kLanes; ++lane) to[group + lane][k] = static_cast<float>(L::lane(x, lane));
    }
    template <class L>
    typename L::D gather(int group, double Channel::* m) const noexcept
    {
        if constexpr (L::kLanes == 1) return L::d(channels[static_cast<size_t>(group)].*m);
        else return L::d(channels[0].*m, channels[1].*m);
    }
    template <class L>
    void scatter(int group, double Channel::* m, typename L::D x) noexcept
    {
        for (int lane = 0; lane < L::kLanes; ++lane) channels[static_cast<size_t>(group + lane)].*m = L::lane(x, lane);
    }

    // The input gain and the high-pass ahead of the loop, in place.
    template <class L>
    void drive(float* const* signal, int group, int count, double Channel::* first, double Channel::* second) noexcept
    {
        auto z1 = gather<L>(group, first), z2 = gather<L>(group, second);
        for (int k = 0; k < count; ++k)
            store<L>(signal, group, k, filtered<L>(ahead, load<L>(signal, group, k) * L::d(inputGain), z1, z2));
        scatter<L>(group, first, z1);
        scatter<L>(group, second, z2);
    }

    template <class L, int Groups>
    void run(const Block& b, bool keyed) noexcept
    {
        using D = typename L::D;
        const auto K = [](double x) noexcept { return L::d(x); };
        const int count = b.samples * b.factor;
        const bool linked = b.link > 0.0 && Groups * L::kLanes == 2;
        struct Lanes
        {
            fetCircuit::Loop::State<L> loop;
            D read1, read2, behind1, behind2, applied;
            std::array<D, 3> filter;
        };
        std::array<Lanes, Groups> s;
        for (int g = 0; g < Groups; ++g)
        {
            drive<L>(b.audio, g, count, &Channel::ahead1, &Channel::ahead2);
            if (keyed) drive<L>(b.detector, g, count, &Channel::key1, &Channel::key2);
            else   // a key that comes in later goes on from the audio's own history
            {
                scatter<L>(g, &Channel::key1, gather<L>(g, &Channel::ahead1));
                scatter<L>(g, &Channel::key2, gather<L>(g, &Channel::ahead2));
            }
            Lanes& d = s[static_cast<size_t>(g)];
            d.loop = {gather<L>(g, &Channel::node), gather<L>(g, &Channel::memory), gather<L>(g, &Channel::gain),
                      gather<L>(g, &Channel::reduction)};
            d.read1 = gather<L>(g, &Channel::read1);
            d.read2 = gather<L>(g, &Channel::read2);
            d.behind1 = gather<L>(g, &Channel::behind1);
            d.behind2 = gather<L>(g, &Channel::behind2);
            d.applied = gather<L>(g, &Channel::applied);
            for (size_t i = 0; i < 3; ++i)
            {
                double z[L::kLanes];
                for (int lane = 0; lane < L::kLanes; ++lane) z[lane] = channels[static_cast<size_t>(g + lane)].filter[i];
                if constexpr (L::kLanes == 1) d.filter[i] = L::d(z[0]); else d.filter[i] = L::d(z[0], z[1]);
            }
        }

        const auto step = [&](const std::array<D, Groups>& read) noexcept {
            for (int g = 0; g < Groups; ++g)
            {
                const auto at = static_cast<size_t>(g);
                if (!linked) { loop.template advance<L>(s[at].loop, read[at], nullptr); continue; }
                D partner;
                if constexpr (Groups == 2) partner = K(b.link) * read[1 - at];
                else if constexpr (L::kLanes == 2) partner = K(b.link) * L::swap(read[0]);
                else partner = read[0];
                loop.template advance<L>(s[at].loop, read[at], &partner);
            }
        };

        const auto& line = Voice::kLine;
        const D lowestKnee = K(std::min(line.positiveKnee, line.negativeKnee) * settings.lineScale);
        for (int i = 0; i < b.samples; ++i)
        {
            const D level = K(outputGainFor(b.outputDb[i]));
            for (int k = i * b.factor; k < (i + 1) * b.factor; ++k)
            {
                std::array<D, Groups> read;
                for (int g = 0; g < Groups; ++g)
                {
                    Lanes& d = s[static_cast<size_t>(g)];
                    D x = load<L>(b.detector, g, k);
                    if constexpr (Voice::kSideChainFilter)
                    {
                        // It runs whether or not its switch is in, so that the switch takes effect without a transient.
                        D y = x * d.loop.gain;
                        D unused = K(0.0);
                        for (size_t n = 0; n < shelves.size(); ++n) y = filtered<L>(shelves[n], y, d.filter[n], unused);
                        if (controls.sideChainFilter) x = y * K(filterGain) / d.loop.gain;
                    }
                    read[static_cast<size_t>(g)] = x;
                }
                for (int j = 0; j + 1 < loop.steps; ++j)
                {
                    std::array<D, Groups> between;
                    for (size_t g = 0; g < between.size(); ++g)
                        between[g] = loop.template readBetween<L>(j, read[g], s[g].read1, s[g].read2);
                    step(between);
                }
                step(read);
                for (int g = 0; g < Groups; ++g)
                {
                    Lanes& d = s[static_cast<size_t>(g)];
                    d.read2 = d.read1;
                    d.read1 = read[static_cast<size_t>(g)];
                    D gain = d.loop.gain, reduction = d.loop.reduction;
                    if (b.easing != nullptr)
                    {
                        reduction = reduction / load<L>(b.easing, g, k);
                        gain = lanes::lanemath::exp(-reduction);
                    }
                    d.applied = gain;
                    D y = Voice::template colour<L>(settings, load<L>(b.audio, g, k) * gain, gain, reduction);
                    y = filtered<L>(behind, y, d.behind1, d.behind2) * level;
                    if (L::any(lanes::vabs(y) > lowestKnee))
                        y = L::map([&](double v) noexcept { return line(v, settings.lineScale); }, y);
                    store<L>(b.out, g, k, y);
                }
            }
        }

        for (int g = 0; g < Groups; ++g)
        {
            const Lanes& d = s[static_cast<size_t>(g)];
            scatter<L>(g, &Channel::node, d.loop.node);
            scatter<L>(g, &Channel::memory, d.loop.memory);
            scatter<L>(g, &Channel::gain, d.loop.gain);
            scatter<L>(g, &Channel::reduction, d.loop.reduction);
            scatter<L>(g, &Channel::read1, d.read1);
            scatter<L>(g, &Channel::read2, d.read2);
            scatter<L>(g, &Channel::behind1, d.behind1);
            scatter<L>(g, &Channel::behind2, d.behind2);
            scatter<L>(g, &Channel::applied, d.applied);
            for (size_t i = 0; i < 3; ++i)
                for (int lane = 0; lane < L::kLanes; ++lane)
                    channels[static_cast<size_t>(g + lane)].filter[i] = L::lane(d.filter[i], lane);
        }
    }

    double filterGain = [] {
        if constexpr (Voice::kSideChainFilter) return std::pow(10.0, Voice::kFilterGainDb / 20.0); else return 1.0;
    }();
};
}
