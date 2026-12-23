// Copyright (C) 2026 Dusk Audio, GNU GPL v3.0 or later (see repository LICENSE).
// The two FET modes: the feedback loop of MultiCompFetCircuit.hpp between a voice's pots, colour and output stage.
//
//     INPUT --high-pass--> clamp --> gain ==> colour --> clamp --> OUTPUT --> line amplifier --high-pass-->
//
// A voice says what its stages are; FetStage runs them on one or two channels, a block at a time: up to the gain at the
// host rate, where the loop runs (MultiCompFetCircuit.hpp), and from the double arrow on at the oversampled one. On arm64 a stereo pair shares two-lane registers (MultiCompLanes.hpp); elsewhere its channels step in turn. A
// channel's arithmetic is the same either way.
#pragma once

#include "MultiCompFetBlueCellLaw.hpp"
#include "MultiCompFetCircuit.hpp"
#include "MultiCompFetSideChainFilter.hpp"
#include "MultiCompLaneMath.hpp"
#include "MultiCompLanes.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>

namespace duskaudio
{
// A pot's law: dB at the 17 positions k / 16, linear between them.
using FetPot = std::array<float, 17>;
inline float fetPotDb(const FetPot& pot, float position) noexcept
{
    const float at = std::clamp(position, 0.0f, 1.0f) * 16.0f;
    const size_t high = std::max(static_cast<size_t>(std::ceil(at)), size_t{1});
    return pot[high - 1] + (at - static_cast<float>(high - 1)) * (pot[high] - pot[high - 1]);
}

// What a FET mode's controls ask of its stage. INPUT and OUTPUT are the parameters' dB (-20..40 and -20..20), which stand
// for the pots' travel; Attack and Release are pot positions.
struct FetControls
{
    float inputDb = 0.0f;
    float attack = 0.5f, release = 0.5f;
    bool atSlo = false;            // Attack is in FET BLUE's detent at the slow stop
    float thresholdDb = -10.0f;    // FET BLACK's Threshold extension; the reference's threshold is at -10
    int ratio = 0;
    int headroomStep = 3;          // FET BLUE's, 4 dB each
    bool sideChainFilter = false;  // FET BLUE's
};

// The line amplifier behind OUTPUT: linear, sample for sample, up to nine tenths of its ceiling, then a parabola into it.
// Read on both references off one tone at two Outputs: the output coupling stands behind it (its flat tops droop at that
// coupling's rate), and with that undone every harmonic to the 60th agrees within 0.3 dB, up to 24 dB into the ceiling.
struct FetLineAmplifier
{
    double positiveCeiling, negativeCeiling;
    static constexpr double kKnee = 0.9;
    double operator()(double x, double scale) const noexcept
    {
        const double ceiling = (x < 0.0 ? negativeCeiling : positiveCeiling) * scale;
        const double over = std::abs(x) - kKnee * ceiling, corner = 2.0 * (1.0 - kKnee) * ceiling;
        if (!(over > 0.0)) return x;
        return std::copysign(over < corner ? kKnee * ceiling + over - over * over / (2.0 * corner) : ceiling, x);
    }
};

struct FetHighPass { double hz, q; };

// FET BLACK: Ratio 4:1, 8:1, 12:1, 20:1, All. Input / Output: the reference's pots (2026-09-16), read at 17 positions
// to 0.000 dB and between them to 0.01. Input's slow stop is -41.95 dB, not mute.
struct FetBlackVoice
{
    static constexpr int kRatios = 5, kAllButtons = 4;
    // (INPUT shows no ceiling of its own up to 6 dB over full scale at its end.)
    static constexpr bool kSideChainFilter = false, kInputStops = false;
    static constexpr FetHighPass kAhead{3.0176, 0.6949}, kBehind{7.1905, 0.7186};
    static constexpr FetLineAmplifier kLine{6.609, 6.609};
    static constexpr FetPot kInput{{-41.949972f, -40.349972f, -37.919972f, -35.199972f, -27.579973f, -25.519973f,
        -23.209974f, -17.159975f, -13.389977f, -9.519981f, -8.019983f, -6.429985f, -4.549989f, -0.419998f, -0.090000f,
        -0.030000f, 0.000000f}};
    static constexpr FetPot kOutput{{-99.990001f, -91.940000f, -66.070001f, -56.780000f, -47.990000f, -39.920000f,
        -33.170000f, -27.200001f, -21.810001f, -16.860000f, -12.900000f, -9.240000f, -6.060000f, -3.500000f, -1.529999f,
        -0.150000f, 0.000000f}};
    static constexpr float kInputTrimDb = 31.3535f, kOutputTrimDb = 12.8464f;

    // The output stage ahead of OUTPUT, on the gain's product x over the level the loop holds it to: the element's own even
    // and odd terms, which follow the reduction G, and the amplifier's fifth, x + even(G) x^2 + odd(G) x^3 + fifth x^5; then
    // straight on for `kStraight` of the way to a ceiling and level into it along a parabola. The terms are the settled
    // harmonics', the rest is read off the first crests after silence, up to four times over the ceilings, both ways up.
    // One stage serves every Ratio, which differ in the level they bring to it: theirs over 4:1's is `kStageLevel`.
    static constexpr std::array<double, kRatios> kStageLevel{{1.0, 1.0475, 1.068, 1.117, 0.82}};
    static constexpr std::array<double, 16> kColourReductionsDb{{0.0, 1.0, 2.5, 5.0, 7.5, 10.0, 13.0, 16.0, 19.0, 22.0, 24.0, 27.0, 29.0, 31.0, 33.5, 34.5}};
    static constexpr std::array<double, 16> kEven{{-.0104, -.0088, -.0072, -.0049, -.0020, .0009, .0052, .0094, .0140, .0205, .0252, .0362, .0442, .0450, .0456, .0458}};
    static constexpr std::array<double, 16> kOdd{{-.0299, -.0314, -.0321, -.0314, -.0314, -.0300, -.0262, -.0193, -.0100, -.0020, .0004, -.0018, -.0027, .0023, .0057, .0101}};
    static constexpr double kFifth = .0021, kColourLimit = 5.0;   // past the limit the bend holds: the ceilings are nearer
    static constexpr double kPositiveCeiling = 2.898, kNegativeCeiling = 2.435, kStraight = .565;
    // All buttons hold the element in a state of its own until something charges the detector: other terms, and ceilings that
    // stop it dead, in the same unit. The first dB of reduction brings it onto the curve above. Below `lowest` the terms
    // would turn back.
    struct Rest { double even, odd, fourth, fifth, lowest, highest, negativeCeiling, positiveCeiling; };
    static constexpr Rest kAllAtRest{-.0186, -.01763, .00245, -.00026, -3.348, 3.9, -2.403, 2.810};
    // The terms on an even grid, half a dB apart, up to where the deepest fitted slope ends.
    static constexpr int kColourSteps = 69;
    struct Terms { double even, odd, lowest; };   // the negative side is level below `lowest`, where it would turn back
    static constexpr std::array<Terms, kColourSteps + 1> kColourTerms = [] {
        std::array<Terms, kColourSteps + 1> terms{};
        for (int i = 0; i <= kColourSteps; ++i)
        {
            const double x = 0.5 * i;
            size_t k = 0;
            while (k + 2 < kColourReductionsDb.size() && x > kColourReductionsDb[k + 1]) ++k;
            const double way = (x - kColourReductionsDb[k]) / (kColourReductionsDb[k + 1] - kColourReductionsDb[k]);
            Terms& t = terms[static_cast<size_t>(i)];
            t = {kEven[k] + way * (kEven[k + 1] - kEven[k]), kOdd[k] + way * (kOdd[k + 1] - kOdd[k]), 0.0};
            const auto slope = [&](double y) { return 1.0 + y * (2.0 * t.even + y * (3.0 * t.odd + y * y * 5.0 * kFifth)); };
            // Down in small steps to where the slope passes zero, if it does, and then halving in on it.
            double falling = 0.0;
            while (falling > -kColourLimit && slope(falling) >= 0.0) { t.lowest = falling; falling -= 0.0625; }
            if (falling <= -kColourLimit) t.lowest = -kColourLimit;
            else for (int n = 0; n < 16; ++n) { const double y = 0.5 * (t.lowest + falling); (slope(y) > 0.0 ? t.lowest : falling) = y; }
        }
        return terms;
    }();

    struct Settings
    {
        double scale = 1.0, inverse = 1.0, lineScale = 1.0;
        bool restApart = false;   // the element's state at rest is not the common curve's
    };

    static const fetCircuit::Ratio& ratio(int position) noexcept { return fetCircuit::kBlackRatios[static_cast<size_t>(position)]; }
    static bool compresses(int) noexcept { return true; }

    // All buttons play 1.2 dB louder below the threshold. Returns the settings; inputDb and outputDb may be moved.
    static Settings settings(const FetControls& c, double knobGain, float& inputDb, float&) noexcept
    {
        if (c.ratio == kAllButtons) inputDb += 1.2f;
        const double level = knobGain / kStageLevel[static_cast<size_t>(c.ratio)];
        return {level, 1.0 / level, 1.0, c.ratio == kAllButtons};
    }

    // What the colour follows: nepers of reduction.
    template <class L>
    static typename L::D followed(typename L::D, typename L::D reduction) noexcept { return reduction; }
    static constexpr float kFollowedAtRest = 0.0f;

    // One phase behind the gain.
    template <class L>
    static typename L::D colour(const Settings& s, typename L::D y, typename L::D reduction) noexcept
    {
        using D = typename L::D;
        const auto K = [](double x) noexcept { return L::d(x); };
        const auto clamp = [](D x, D low, D high) noexcept { return lanes::vmin(lanes::vmax(x, low), high); };
        double even[L::kLanes], odd[L::kLanes], lowest[L::kLanes];
        for (int k = 0; k < L::kLanes; ++k)
        {
            const double at = std::min(2.0 * fetCircuit::Loop::kDbPerNeper * L::lane(reduction, k), kColourSteps - 1.0e-6);
            const auto i = static_cast<size_t>(at);
            const double way = at - static_cast<double>(i);
            const Terms &here = kColourTerms[i], &next = kColourTerms[i + 1];
            even[k] = here.even + way * (next.even - here.even);
            odd[k] = here.odd + way * (next.odd - here.odd);
            lowest[k] = here.lowest + way * (next.lowest - here.lowest);
        }
        const D driven = y * K(s.scale), x = clamp(driven, fromLanes<L>(lowest), K(kColourLimit)), x2 = x * x;
        const D bent = x + x2 * (fromLanes<L>(even) + x * (fromLanes<L>(odd) + x2 * K(kFifth)));
        constexpr double up = kStraight * kPositiveCeiling, down = kStraight * kNegativeCeiling;
        const auto over = [&](D past, double room) noexcept {   // `past` the straight part, with `room` left to the ceiling
            const D by = clamp(past, K(0.0), K(2.0 * room));
            return by * (K(1.0) - by * K(0.25 / room));
        };
        D out = clamp(bent, K(-down), K(up)) + over(bent - K(up), kPositiveCeiling - up)
            - over(K(-down) - bent, kNegativeCeiling - down);
        const D firstDb = K(1.0) - reduction * K(fetCircuit::Loop::kDbPerNeper);
        if (s.restApart && L::any(firstDb > K(0.0)))
        {
            constexpr Rest r = kAllAtRest;
            const D z = clamp(driven, K(r.lowest), K(r.highest));
            const D apart = clamp(z + z * z * (K(r.even) + z * (K(r.odd) + z * (K(r.fourth) + z * K(r.fifth)))),
                                  K(r.negativeCeiling), K(r.positiveCeiling));
            out = out + clamp(firstDb, K(0.0), K(1.0)) * (apart - out);
        }
        return out * K(s.inverse);
    }

    static bool bendsDetector(const Settings&) noexcept { return false; }
    template <class L>
    static typename L::D detected(const Settings&, typename L::D u, typename L::D) noexcept { return u; }

    template <class L>
    static typename L::D fromLanes(const double* v) noexcept
    {
        if constexpr (L::kLanes == 1) return L::d(v[0]); else return L::d(v[0], v[1]);
    }
};

// FET BLUE: Ratio None, 2:1, 4:1, 8:1, 20:1 and the two-button pairs 2:1+4:1, 4:1+8:1, 8:1+20:1, 2:1+8:1, 4:1+20:1,
// 2:1+20:1, in the reference's own order. Input / Output: its pots, linear on the same 17 positions to the 0.01 dB the
// capture reads.
struct FetBlueVoice
{
    static constexpr int kRatios = 11, kNone = 0;
    static constexpr bool kSideChainFilter = true, kInputStops = true;
    static constexpr FetHighPass kAhead{4.19861269, 0.70767647}, kBehind{3.7668848, 1.67501724};
    // Clips one side 5.7 dB earlier than the other.
    static constexpr FetLineAmplifier kLine{5.1281, 2.6612};
    static constexpr FetPot kInput{{-36.30f, -34.50f, -30.50f, -28.80f, -26.10f, -22.10f, -21.30f, -16.70f, -13.50f,
        -9.20f, -7.70f, -6.20f, -4.10f, -0.50f, -0.30f, -0.10f, 0.0f}};
    static constexpr FetPot kOutput{{-100.0f, -61.90f, -45.80f, -40.30f, -35.70f, -31.40f, -28.70f, -26.90f, -26.00f,
        -25.20f, -20.80f, -18.10f, -14.80f, -9.00f, -3.40f, -0.01f, 0.0f}};
    static constexpr float kInputTrimDb = 37.940697f, kOutputTrimDb = 4.360566f;
    // The amplifier between the element and the Output pot, in its own unit (the driven level of a 0 dBFS sine at the
    // reference Input): one polynomial a side. Read off the reference's waveform with the element out (Ratio None):
    // 100 Hz tones from -48 dBFS to 28 dB into the ceiling, the coupling behind it undone. Rising and falling it is one
    // curve to 0.0003, and every harmonic above -100 dBc agrees within about 0.1 dB to the 60th.
    static constexpr float kAmplifierReferenceDb = 16.640697f;
    static constexpr double kPositiveEnd = 5.0, kNegativeEnd = 2.75;   // the curves are level there
    static constexpr std::array<double, 7> kPositiveSide{{0.999900895, -0.228754999, -0.00504076561, 0.0118771881,
        -0.000814471482, -0.00018783501, 1.27441214e-05}};
    static constexpr std::array<double, 6> kNegativeSide{{0.999900895, 0.0139459106, -0.271412674, 0.139639045,
        -0.0292747893, 0.00196127423}};
    // Each position's linear gain re the 4:1's: the ratio network loads the circuit, and the gain element stands that
    // much further up its own curve. None has the element switched out, so its gain is the output's.
    static constexpr std::array<float, kRatios> kRatioGainsDb{{-0.1006f, -0.1002f, 0.0f, 0.1003f, -0.3004f, -0.0386f,
        1.2816f, 1.7017f, 1.7516f, 1.7517f, 1.3517f}};

    // The amplifier's output stops dead at a ceiling. The ratio network loads the circuit by what the knobs ask of it: the
    // higher they set the detector's gain, the lower the ceiling (as one over it, within 1% for the single buttons and 5%
    // for the pairs with 20:1), and the more the element bends. That gain is 1 where both are None's, and this much at
    // the nominal knobs, by Ratio. Read off pulses of up to four times full scale at 24 positions of Attack and Release.
    static constexpr std::array<double, kRatios> kKnobGains{{1.0, 0.993, 1.016, 1.030, 1.059, 1.012, 1.065, 1.193, 1.018,
        1.195, 1.258}};
    static constexpr double kNegativeCeiling = 1.2000, kPositiveCeiling = 1.6514, kPositiveShare = 1.43;
    // The input stops dead as well, both sides alike and at one over the same gain. Only Headroom or a signal over full
    // scale takes it there: 0 dBFS at INPUT's end stays 7 dB below at the reference's own Headroom.
    static constexpr double kInputCeiling = 192.0;

    struct Settings
    {
        bool element = false;                       // None has it switched out
        bool detectorBends = false;                 // the detector reads the second layer of its bend
        float drive = 1.0f, elementGain = 1.0f, excess = 0.0f;
        double positiveCeiling = kPositiveCeiling, negativeCeiling = -kNegativeCeiling;
        double inputCeiling = kInputCeiling;
        double reference = 1.0, lineScale = 1.0;
    };

    static const fetCircuit::Ratio& ratio(int position) noexcept
    {
        return fetCircuit::kBlueRatios[static_cast<size_t>(std::max(position, 1) - 1)];
    }
    static bool compresses(int position) noexcept { return position != kNone; }

    // Headroom: each 4 dB step past 16 dB drives the gain element 4 dB harder and trims the output back, so the gain
    // below the threshold stays.
    static Settings settings(const FetControls& c, double knobGain, float& inputDb, float& outputDb) noexcept
    {
        const float headroomDb = 4.0f * static_cast<float>(c.headroomStep - 3);
        const float ratioDb = kRatioGainsDb[static_cast<size_t>(c.ratio)];
        inputDb += headroomDb;
        outputDb -= headroomDb;
        const auto linear = [](float db) noexcept { return std::pow(10.0, static_cast<double>(db) / 20.0); };
        Settings s;
        s.reference = linear(kAmplifierReferenceDb);
        s.lineScale = linear(-headroomDb);
        s.element = compresses(c.ratio);
        if (s.element)
        {
            const double knobs = kKnobGains[static_cast<size_t>(c.ratio)] * knobGain;
            s.elementGain = static_cast<float>(linear(ratioDb));
            s.excess = static_cast<float>(knobs - 1.0);
            s.negativeCeiling = -kNegativeCeiling / knobs;
            s.positiveCeiling = kPositiveCeiling - kPositiveShare * (kNegativeCeiling + s.negativeCeiling);
            s.inputCeiling = kInputCeiling / knobs;
            s.detectorBends = c.atSlo;
        }
        else
            outputDb += ratioDb;
        s.drive = static_cast<float>(s.elementGain / s.reference);
        return s;
    }

    static double amplifier(double x) noexcept
    {
        const auto side = [](const auto& c, double at) noexcept {
            double sum = c[c.size() - 1];
            for (size_t i = c.size() - 1; i-- > 0;) sum = sum * at + c[i];
            return sum * at;
        };
        return x < 0.0 ? -side(kNegativeSide, std::min(-x, kNegativeEnd)) : side(kPositiveSide, std::min(x, kPositiveEnd));
    }

    // What the colour follows: the gain.
    template <class L>
    static typename L::D followed(typename L::D gain, typename L::D) noexcept { return gain; }
    static constexpr float kFollowedAtRest = 1.0f;

    template <class L>
    static typename L::D colour(const Settings& s, typename L::D y, typename L::D gain) noexcept
    {
        const auto one = [&s](double signal, double at) noexcept {
            float x = static_cast<float>(signal) * s.drive;
            if (s.element) x = fetBlueCell::bend(x, static_cast<float>(at) * s.elementGain, s.excess);
            return std::clamp(amplifier(x), s.negativeCeiling, s.positiveCeiling) * s.reference;
        };
        return L::map(one, y, gain);
    }

    // What the detector reads for a signal `u` ahead of the gain. At the slow Attack stop, where it charges hardly
    // anything a cycle, the element's second layer shows in it; elsewhere the loop's own values hold that.
    static bool bendsDetector(const Settings& s) noexcept { return s.detectorBends; }
    template <class L>
    static typename L::D detected(const Settings& s, typename L::D u, typename L::D gain) noexcept
    {
        const auto one = [&s](double signal, double at) noexcept {
            const float x = static_cast<float>(signal * at) * s.drive;
            return signal * static_cast<double>(fetBlueCell::excessBend(x, static_cast<float>(at) * s.elementGain, s.excess));
        };
        return L::map(one, u, gain);
    }
};

template <class Voice>
class FetStage
{
public:
    // The host's rate and the oversampled one. A change keeps what the capacitors and the filters hold.
    void setRate(double newHostRate, double newRate) noexcept
    {
        hostRate = newHostRate;
        ahead = highPass(Voice::kAhead, hostRate);
        behind = highPass(Voice::kBehind, newRate);
        if constexpr (Voice::kSideChainFilter)
            sideChainFilter.setRate(hostRate);
        configured = false;
    }

    void reset() noexcept { channels = {}; }

    // The gain the audio got last, over the gain at rest.
    float gain(int channel) const noexcept { return static_cast<float>(channels[static_cast<size_t>(channel)].applied); }

    // The way there at the host rate: `audio` on one or two channels, in place. `key` is another signal for the detectors,
    // taken as scratch, or null; `link` the share of the other channel's level each detector reads; `easing` null, or what
    // the reduction the audio gets is divided by. `followed` takes, behind kPast samples of the blocks before, what the
    // colour follows.
    static constexpr int kPast = 40;
    void reduce(int channelCount, const FetControls& wanted, double link, int samples, float* const* audio,
                float* const* key, const float* const* easing, float* const* followed) noexcept
    {
        if (samples <= 0 || channelCount < 1) return;
        configure(wanted);
        const Reduction block{link, samples, audio, key != nullptr ? key : audio, easing, followed};
#if defined(__aarch64__) && !defined(MC2_FET_SINGLE_LANE)   // (verification builds step a pair in turn everywhere)
        if (channelCount == 2) { runLoop<lanes::Lane2, 1>(block, key != nullptr); return; }
#endif
        if (channelCount == 2) runLoop<lanes::Lane1, 2>(block, key != nullptr);
        else runLoop<lanes::Lane1, 1>(block, key != nullptr);
    }

    // The rest of it, on that audio oversampled to `factor` phases a host sample. Phase k is what went into the
    // oversampler `late[k]` samples before its host sample; `outputDb` is OUTPUT per host sample.
    void finish(int channelCount, int samples, int factor, const float* late, const float* outputDb,
                const float* const* audio, const float* const* followed, float* const* out) noexcept
    {
        if (samples <= 0 || channelCount < 1) return;
#if defined(__aarch64__) && !defined(MC2_FET_SINGLE_LANE)
        if (channelCount == 2) { runOutput<lanes::Lane2>(0, samples, factor, late, outputDb, audio, followed, out); return; }
#endif
        for (int ch = 0; ch < channelCount; ++ch) runOutput<lanes::Lane1>(ch, samples, factor, late, outputDb, audio, followed, out);
    }

private:
    struct Reduction
    {
        double link;
        int samples;
        float* const* audio;
        float* const* detector;
        const float* const* easing;
        float* const* followed;
    };
    struct Section { double b0 = 1.0, b1 = 0.0, b2 = 0.0, a1 = 0.0, a2 = 0.0; };
    struct Channel
    {
        double node = 0.0, memory = 0.0, gain = 1.0, reduction = 0.0;
        std::array<float, kPast> followed = [] { std::array<float, kPast> rest{}; rest.fill(Voice::kFollowedAtRest); return rest; }();
        double ahead1 = 0.0, ahead2 = 0.0, key1 = 0.0, key2 = 0.0, behind1 = 0.0, behind2 = 0.0;
        std::array<double, FetSideChainFilter::kMemory> filter{};
        double applied = 1.0;
    };

    double hostRate = 48000.0;
    Section ahead, behind;
    FetSideChainFilter sideChainFilter;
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
        return a.inputDb == b.inputDb && a.attack == b.attack && a.release == b.release && a.atSlo == b.atSlo
            && a.thresholdDb == b.thresholdDb && a.ratio == b.ratio && a.headroomStep == b.headroomStep
            && a.sideChainFilter == b.sideChainFilter;
    }

    void configure(const FetControls& c) noexcept
    {
        if (configured && same(c, controls)) return;
        const bool ratioChanged = configured && c.ratio != controls.ratio;
        const fetCircuit::Loop before = loop;
        controls = c;
        controls.ratio = std::clamp(c.ratio, 0, Voice::kRatios - 1);
        const double threshold = std::pow(10.0, (-10.0 - static_cast<double>(c.thresholdDb)) / 20.0);
        loop.set(Voice::ratio(controls.ratio), c.atSlo, c.attack, c.release,
                 Voice::compresses(controls.ratio) ? threshold : 0.0, hostRate);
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
    static Section highPass(const FetHighPass& f, double rate) noexcept
    {
        const double w = std::tan(3.14159265358979323846 * f.hz / rate), n = 1.0 / (1.0 + w / f.q + w * w);
        return {n, -2.0 * n, n, 2.0 * (w * w - 1.0) * n, (1.0 - w / f.q + w * w) * n};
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
    template <class L, size_t N>
    std::array<typename L::D, N> gatherAll(int group, std::array<double, N> Channel::* m) const noexcept
    {
        std::array<typename L::D, N> all;
        for (size_t i = 0; i < N; ++i)
            if constexpr (L::kLanes == 1) all[i] = L::d((channels[static_cast<size_t>(group)].*m)[i]);
            else all[i] = L::d((channels[0].*m)[i], (channels[1].*m)[i]);
        return all;
    }
    template <class L, size_t N>
    void scatterAll(int group, std::array<double, N> Channel::* m, const std::array<typename L::D, N>& all) noexcept
    {
        for (size_t i = 0; i < N; ++i)
            for (int lane = 0; lane < L::kLanes; ++lane) (channels[static_cast<size_t>(group + lane)].*m)[i] = L::lane(all[i], lane);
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

    // The input gain, the high-pass ahead of the loop and the ceiling of a voice whose input has one, in place.
    template <class L>
    void drive(float* const* signal, int group, int count, double Channel::* first, double Channel::* second) noexcept
    {
        auto z1 = gather<L>(group, first), z2 = gather<L>(group, second);
        for (int k = 0; k < count; ++k)
        {
            auto x = filtered<L>(ahead, load<L>(signal, group, k) * L::d(inputGain), z1, z2);
            if constexpr (Voice::kInputStops)
                x = lanes::vmin(lanes::vmax(x, L::d(-settings.inputCeiling)), L::d(settings.inputCeiling));
            store<L>(signal, group, k, x);
        }
        scatter<L>(group, first, z1);
        scatter<L>(group, second, z2);
    }

    template <class L, int Groups>
    void runLoop(const Reduction& b, bool keyed) noexcept
    {
        using D = typename L::D;
        const auto K = [](double x) noexcept { return L::d(x); };
        const bool linked = b.link > 0.0 && Groups * L::kLanes == 2;
        struct Lanes
        {
            fetCircuit::Loop::State<L> loop;
            D applied;
            std::array<D, FetSideChainFilter::kMemory> filter;
        };
        std::array<Lanes, Groups> s;
        for (int g = 0; g < Groups; ++g)
        {
            drive<L>(b.audio, g, b.samples, &Channel::ahead1, &Channel::ahead2);
            if (keyed) drive<L>(b.detector, g, b.samples, &Channel::key1, &Channel::key2);
            else   // a key that comes in later goes on from the audio's own history
            {
                scatter<L>(g, &Channel::key1, gather<L>(g, &Channel::ahead1));
                scatter<L>(g, &Channel::key2, gather<L>(g, &Channel::ahead2));
            }
            for (int lane = 0; lane < L::kLanes; ++lane)
                std::copy_n(channels[static_cast<size_t>(g + lane)].followed.begin(), kPast, b.followed[g + lane]);
            Lanes& d = s[static_cast<size_t>(g)];
            d.loop = {gather<L>(g, &Channel::node), gather<L>(g, &Channel::memory),
                      gather<L>(g, &Channel::gain), gather<L>(g, &Channel::reduction)};
            d.applied = gather<L>(g, &Channel::applied);
            d.filter = gatherAll<L>(g, &Channel::filter);
        }

        const bool detectorBent = Voice::bendsDetector(settings);
        for (int i = 0; i < b.samples; ++i)
        {
            std::array<D, Groups> read;
            for (int g = 0; g < Groups; ++g)
            {
                Lanes& d = s[static_cast<size_t>(g)];
                D x = load<L>(b.detector, g, i);
                if (detectorBent) x = Voice::template detected<L>(settings, x, d.loop.gain);
                if constexpr (Voice::kSideChainFilter)
                {
                    // It runs whether or not its switch is in, so that the switch takes effect without a transient.
                    const D tilted = sideChainFilter.process<L>(d.filter, x * d.loop.gain);
                    if (controls.sideChainFilter) x = tilted / d.loop.gain;
                }
                read[static_cast<size_t>(g)] = x;
            }
            for (int g = 0; g < Groups; ++g)
            {
                Lanes& d = s[static_cast<size_t>(g)];
                const D own = read[static_cast<size_t>(g)];
                if (linked)
                {
                    D partner = own;
                    if constexpr (Groups == 2) partner = K(b.link) * read[static_cast<size_t>(1 - g)];
                    else if constexpr (L::kLanes == 2) partner = K(b.link) * L::swap(own);
                    loop.template advance<L>(d.loop, own, &partner);
                }
                else loop.template advance<L>(d.loop, own, nullptr);
                D gain = d.loop.gain, reduction = d.loop.reduction;
                if (b.easing != nullptr)
                {
                    reduction = reduction / load<L>(b.easing, g, i);
                    gain = lanes::lanemath::exp(-reduction);
                }
                d.applied = gain;
                store<L>(b.audio, g, i, load<L>(b.audio, g, i) * gain);
                store<L>(b.followed, g, kPast + i, Voice::template followed<L>(gain, reduction));
            }
        }

        for (int g = 0; g < Groups; ++g)
        {
            const Lanes& d = s[static_cast<size_t>(g)];
            scatter<L>(g, &Channel::node, d.loop.node);
            scatter<L>(g, &Channel::memory, d.loop.memory);
            scatter<L>(g, &Channel::gain, d.loop.gain);
            scatter<L>(g, &Channel::reduction, d.loop.reduction);
            scatter<L>(g, &Channel::applied, d.applied);
            scatterAll<L>(g, &Channel::filter, d.filter);
            for (int lane = 0; lane < L::kLanes; ++lane)
                std::copy_n(b.followed[g + lane] + b.samples, kPast, channels[static_cast<size_t>(g + lane)].followed.begin());
        }
    }

    template <class L>
    void runOutput(int group, int samples, int factor, const float* late, const float* outputDb,
                   const float* const* audio, const float* const* followed, float* const* out) noexcept
    {
        using D = typename L::D;
        const auto K = [](double x) noexcept { return L::d(x); };
        const auto& line = Voice::kLine;
        const D lowestKnee = K(line.kKnee * std::min(line.positiveCeiling, line.negativeCeiling) * settings.lineScale);
        D z1 = gather<L>(group, &Channel::behind1), z2 = gather<L>(group, &Channel::behind2);
        for (int i = 0; i < samples; ++i)
        {
            const D level = K(outputGainFor(outputDb[i]));
            for (int phase = 0; phase < factor; ++phase)
            {
                const int whole = static_cast<int>(late[phase]), newest = kPast + i - whole, k = i * factor + phase;
                const D before = load<L>(followed, group, newest - 1), after = load<L>(followed, group, newest);
                const D at = after + K(static_cast<double>(late[phase]) - whole) * (before - after);
                D y = Voice::template colour<L>(settings, load<L>(audio, group, k), at) * level;
                if (L::any(lanes::vabs(y) > lowestKnee))
                    y = L::map([&](double v) noexcept { return line(v, settings.lineScale); }, y);
                store<L>(out, group, k, filtered<L>(behind, y, z1, z2));
            }
        }
        scatter<L>(group, &Channel::behind1, z1);
        scatter<L>(group, &Channel::behind2, z2);
    }
};
}
