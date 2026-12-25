// Copyright (C) 2026 Dusk Audio, GNU GPL v3.0 or later (see repository LICENSE).
// FET BLACK's All buttons on the Measured curve: a feed-forward arm of its own, kept sample for sample so that a session
// made on it keeps its sound. Every other setting of the FET modes runs the feedback circuit (MultiCompFetStage.hpp).
//
//     INPUT --high-pass--> gain --colour--> sag --high-pass--> OUTPUT --> ceiling
//        \--> transformer --> peak --tilt--> curve --> fast + slow reduction --> gain (one sample later)
//
// The colour's tables are fitted over the reduction this arm reads per sample, -20 log10(gain + 0.001), and hold their
// ends. MultiCompDSP adds the first crest's ceiling and the output stage's behind the oversampler.
#pragma once

#include "MultiCompFetStage.hpp"
#include "MultiCompHardware.hpp"
#include "../../shared-daf/dsp/DuskFilters.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>

namespace duskaudio
{
class FetMeasuredAll
{
public:
    // The host rate: allocates, and finds the transformer pair's loss at 1 kHz for each oversampling factor.
    template <class Calibrate>
    void prepare(double hostRate, Calibrate&& calibrate)
    {
        const auto& profile = HardwareEmulation::HardwareProfiles::getFETCompressor();
        for (auto& t : inputTransformer) prepareTransformer(t, hostRate, profile.inputTransformer);
        prepareTransformer(outputTransformer, hostRate, profile.outputTransformer);
        for (size_t i = 0; i < chainGains.size(); ++i)
        {
            const double modeRate = hostRate * static_cast<double>(1 << i);
            for (auto& t : inputTransformer) t.setSampleRate(modeRate);
            outputTransformer.setSampleRate(modeRate);
            chainGains[i] = calibrate(modeRate, [this] { resetTransformers(); }, [this](float x) {
                return outputTransformer.processSample(inputTransformer[0].processSample(x, 0), 0); });
        }
        constexpr std::array<std::array<float, 2>, 10> points{{{{0.0f, 0.0f}}, {{1.0f, 0.9f}}, {{2.0f, 1.9f}},
            {{4.0f, 3.85f}}, {{6.0f, 5.8f}}, {{8.0f, 7.8f}}, {{10.0f, 9.8f}}, {{15.0f, 14.8f}}, {{20.0f, 19.7f}}, {{30.0f, 29.5f}}}};
        for (int i = 0; i < kCurveSize; ++i)
        {
            const float over = 30.0f * static_cast<float>(i) / static_cast<float>(kCurveSize - 1);
            for (size_t p = 0; p + 1 < points.size(); ++p)
                if (over >= points[p][0] && over <= points[p + 1][0])
                {
                    const float t = (over - points[p][0]) / (points[p + 1][0] - points[p][0]);
                    curve[static_cast<size_t>(i)] = points[p][1] + t * (points[p + 1][1] - points[p][1]);
                    break;
                }
        }
    }

    // The oversampled rate, `factor` times the host's.
    void setRate(double newRate, int factor) noexcept
    {
        for (auto& t : inputTransformer) t.setSampleRate(newRate);
        rate = static_cast<float>(newRate);
        chainGain = chainGains[factor == 4 ? 2 : factor == 2 ? 1 : 0];
        ahead = highPass(3.0176f, 0.6949f, newRate);
        behind = highPass(7.1905f, 0.7186f, newRate);
        tiltStep = 1.0f - std::exp(-2.0f * kDuskPi * 800.0f / rate);
        corner250 = 1.0f - std::exp(-2.0f * kDuskPi * 250.0f / rate);
        dcAlpha = 1.0f / (1.0f + kDuskTwoPi * 10.0f / rate);
        colourPeakRelease = decay(0.1f);
        releaseStep = decay(0.020f);
        slowAttack = decay(1.50f);
        sagAttack = decay(0.05f);
        sagRelease = decay(0.3f);
        sagLimit = static_cast<int>(rate * 0.1f);
        silenceHold = std::max(1, static_cast<int>(std::lround(0.002f * rate)));
    }

    void reset() noexcept
    {
        channels = {};
        resetTransformers();
    }

    // A channel the host has stopped feeding: its programme's memory does not wait for the channel to come back.
    void clearProgramme(int channel) noexcept
    {
        channels[static_cast<size_t>(channel)].maximumGrDb = 0.0f;
        channels[static_cast<size_t>(channel)].silentSamples = 0;
    }

    float gain(int channel) const noexcept { return channels[static_cast<size_t>(channel)].envelope; }

    // The knobs of a block.
    void configure(const FetControls& c) noexcept
    {
        inputGain = decibelsToGain(39.850671f + fetPotDb(FetBlackVoice::kInput, (c.inputDb + 20.0f) / 60.0f));
        threshold = decibelsToGain(c.thresholdDb) * 0.5f;
        const float a = c.attack;
        attackPosition = a;
        slowOffset = 0.8f * (a * a) * (a * a);
        attackSeconds = (0.000047f - 0.000026f * a - 0.000008f * a * a) * 0.90f;
        attackShape = 6.5f + 5.7f * a - 9.4f * a * a;
        releaseShare = std::clamp(2.5f * c.release - 1.25f, 0.0f, 1.0f);
    }

    // One oversampled sample. `key` is what the detector reads (ahead of INPUT) where `keyed`: another signal, or the
    // linked pair's; otherwise it reads the audio, through the input transformer. `easing` divides the reduction.
    float process(float input, int ch, float key, bool keyed, float easing, float outputDb) noexcept
    {
        Channel& d = channels[static_cast<size_t>(ch)];
        const float transformed = inputTransformer[static_cast<size_t>(ch)].processSample(input, ch);
        const float gained = input * inputGain;
        const float coloured = colour(d, static_cast<float>(filtered(ahead, gained, d.aheadZ)) * d.envelope);
        const float detected = keyed ? key * inputGain : transformed * inputGain;
        advance(d, std::abs(detected), easing);

        const float gr = -gainToDecibels(d.envelope + 0.001f);
        d.sagCounter = gr > 15.0f ? std::min(d.sagCounter + 1, sagLimit + 1) : std::max(0, d.sagCounter - 1);
        const float targetSag = d.sagCounter > sagLimit ? 0.75f : 0.0f;
        d.sag += (1.0f - (targetSag > d.sag ? sagAttack : sagRelease)) * (targetSag - d.sag);

        const float out = static_cast<float>(filtered(behind, coloured * decibelsToGain(-d.sag) * chainGain, d.behindZ));
        if (outputDb != outputGainAt)
        {
            outputGainAt = outputDb;
            outputGain = decibelsToGain(4.360566f + fetPotDb(FetBlackVoice::kOutput, (outputDb + 20.0f) / 40.0f));
        }
        const float driven = out * outputGain;
        constexpr float knee = 1.97879118f, span = 5.16417142f, scale = 6.11998526f;
        const float magnitude = std::abs(driven);
        if (magnitude <= knee) return driven;
        return std::copysign(knee + span * (2.0f / kDuskPi) * std::atan((magnitude - knee) / scale), driven);
    }

private:
    struct Channel
    {
        float envelope = 1.0f;
        std::array<double, 2> aheadZ{}, behindZ{};
        // The colour: its last exact logarithm, the squares' DC, and the peaks its polynomials are normalised by.
        float gainAt = std::numeric_limits<float>::quiet_NaN(), gainInverse = 0.0f, gainDb = 0.0f;
        float squareDc = 0.0f, square = 0.0f, lowSquareDc = 0.0f, lowSquare = 0.0f, lowHarmonicDc = 0.0f;
        float high = 0.0f, higher = 0.0f, highPeak = 0.0f, low = 0.0f, lower = 0.0f, lowPeak = 0.0f;
        // The detector and the two reductions, dB. (The slow one in double: a step of its seconds is below a float's
        // spacing at high rates.)
        float peak = 0.0f, tilt = 0.0f, fastDb = 0.0f, maximumGrDb = 0.0f;
        double slowDb = 0.0;
        int silentSamples = 0;
        float sag = 0.0f;
        int sagCounter = 0;
    };
    using Biquad = std::array<double, 5>;   // b0 b1 b2 a1 a2

    static constexpr int kCurveSize = 512;
    std::array<float, kCurveSize> curve{};
    std::array<HardwareEmulation::TransformerEmulation, 2> inputTransformer;
    HardwareEmulation::TransformerEmulation outputTransformer;
    std::array<float, 3> chainGains{{1.0f, 1.0f, 1.0f}};
    std::array<Channel, 2> channels{};
    Biquad ahead{}, behind{};
    float rate = 48000.0f, chainGain = 1.0f, tiltStep = 0.0f, corner250 = 0.0f, dcAlpha = 0.0f, colourPeakRelease = 0.0f;
    float releaseStep = 0.0f, slowAttack = 0.0f, sagAttack = 0.0f, sagRelease = 0.0f;
    int sagLimit = 0, silenceHold = 1;
    float inputGain = 1.0f, threshold = 1.0f, attackPosition = 0.5f, slowOffset = 0.0f, attackSeconds = 1.0e-5f;
    float attackShape = 1.0f, releaseShare = 0.0f;
    float outputGainAt = std::numeric_limits<float>::quiet_NaN(), outputGain = 1.0f;   // the OUTPUT outputGain is for

    template <class Profile>
    static void prepareTransformer(HardwareEmulation::TransformerEmulation& t, double hostRate, const Profile& profile)
    {
        t.prepare(hostRate, 2);
        t.setProfile(profile);
        t.setEnabled(true);
    }
    void resetTransformers() noexcept
    {
        for (auto& t : inputTransformer) t.reset();
        outputTransformer.reset();
    }

    // What a one-pole of `seconds` keeps over one sample.
    float decay(float seconds) const noexcept { return std::exp(-1.0f / (seconds * rate)); }

    static Biquad highPass(float hz, float q, double modeRate) noexcept
    {
        const double w0 = 2.0 * 3.14159265358979323846 * static_cast<double>(hz) / modeRate;
        const double alpha = std::sin(w0) / (2.0 * static_cast<double>(q));
        const double c = std::cos(w0), a0 = 1.0 + alpha;
        return {{(1.0 + c) / (2.0 * a0), -(1.0 + c) / a0, (1.0 + c) / (2.0 * a0), -2.0 * c / a0, (1.0 - alpha) / a0}};
    }
    static double filtered(const Biquad& c, float input, std::array<double, 2>& z) noexcept
    {
        const double x = input;
        const double y = c[0] * x + z[0];
        z[0] = c[1] * x - c[3] * y + z[1];
        z[1] = c[2] * x - c[4] * y;
        return y;
    }

    // Straight lines through the points, holding both ends.
    template <size_t N>
    static float through(const std::array<float, N>& x, const std::array<float, N>& y, float at) noexcept
    {
        if (at <= x.front()) return y.front();
        at = std::min(at, x.back());
        for (size_t i = 1; i < N; ++i)
            if (at <= x[i])
            {
                const float fraction = (at - x[i - 1]) / (x[i] - x[i - 1]);
                return y[i - 1] + fraction * (y[i] - y[i - 1]);
            }
        return y.back();
    }

    // -20 log10 of a gain above 0.001, exact at an anchor and by its series within 1 % of it.
    static float reductionDb(Channel& d, float gain) noexcept
    {
        float u = (gain - d.gainAt) * d.gainInverse;
        if (!(std::abs(u) <= 0.01f))
        {
            d.gainAt = gain;
            d.gainInverse = 1.0f / gain;
            d.gainDb = gainToDecibels(gain);
            u = 0.0f;
        }
        return -(d.gainDb + 8.68588964f * u * (1.0f - u * (0.5f - u * 0.333333333f)));
    }

    // The gain element's and the transformer's harmonics on the compressed signal: a broadband square, cube and fifth
    // (above 250 Hz), and the low band's second to fifth, whose polynomials read it over its own peak.
    float colour(Channel& d, float x) const noexcept
    {
        const float gr = reductionDb(d, d.envelope + 0.001f);
        const float k2 = through(kSecondGr, kSecond, gr);
        const float k3 = through(kThirdGr, kThird, gr);
        const float lowK2 = through(kLowSecondGr, kLowSecond, gr);
        const float cubed = std::clamp(x, -8.0f, 8.0f);   // the cube's fitted range
        const float square = x * x;
        const float h2 = dcAlpha * (d.squareDc + square - d.square);
        d.squareDc = h2;
        d.square = square;
        const auto follow = [this](float& peak, float value) noexcept {
            const float magnitude = std::abs(value);
            peak = magnitude >= peak ? magnitude : magnitude + (peak - magnitude) * colourPeakRelease;
            return std::clamp(value / std::max(peak, 1.0e-9f), -1.0f, 1.0f);
        };
        d.high += corner250 * (x - d.high);
        float above = x - d.high;
        d.higher += corner250 * (above - d.higher);
        above -= d.higher;
        const float n = follow(d.highPeak, above);
        const float n2 = n * n;
        const float n3 = n2 * n;
        const float n5 = n2 * n3;
        const float depth = std::clamp(gr / 14.0f, 0.0f, 1.0f);
        const float h5 = d.highPeak * depth * through(kFifthGr, kFifth, gr) * (16.0f * n5 - 20.0f * n3 + 5.0f * n);

        d.low += corner250 * (x - d.low);
        d.lower += corner250 * (d.low - d.lower);
        const float lowSquare = d.lower * d.lower;
        const float lowH2 = dcAlpha * (d.lowSquareDc + lowSquare - d.lowSquare);
        d.lowSquareDc = lowH2;
        d.lowSquare = lowSquare;
        const float m = follow(d.lowPeak, d.lower);
        const float m2 = m * m;
        const float m3 = m2 * m;
        const float m4 = m2 * m2;
        const float m5 = m4 * m;
        const float third = 4.0f * m3 - 3.0f * m;
        float lowHarmonics = d.lowPeak * depth
            * (through(kLowThirdGr, kLowThird, gr) * third + 0.0037f * (8.0f * m4 - 8.0f * m2)
               + through(kLowFifthGr, kLowFifth, gr) * (16.0f * m5 - 20.0f * m3 + 5.0f * m));
        d.lowHarmonicDc += (1.0f - dcAlpha) * (lowHarmonics - d.lowHarmonicDc);
        lowHarmonics -= d.lowHarmonicDc;
        return x + (k2 * h2 + lowK2 * lowH2 + k3 * cubed * cubed * cubed + h5 + lowHarmonics);
    }

    // The reduction, from the detector's rectified level.
    void advance(Channel& d, float level, float easing) noexcept
    {
        const bool active = level > 0.03f;
        const float programmeDepth = std::clamp((d.maximumGrDb - 8.0f) / (9.1406f - 8.0f), 0.0f, 1.0f);
        if (level > d.peak) d.peak = level;
        else d.peak += (1.0f - decay(0.040f + (0.004f - 0.040f) * releaseShare * programmeDepth)) * (level - d.peak);
        d.tilt += tiltStep * (d.peak - d.tilt);
        const float detect = std::max(d.peak + (d.peak - d.tilt) * 0.35f, 0.0f);
        const float reduction = (detect > threshold ? curveDb(gainToDecibels(detect / threshold)) : 0.0f) / easing;
        const float slow = reduction > 0.0f ? std::min(reduction, 1.4f + 0.058f * reduction + 1.90f + slowOffset) : 0.0f;
        const float fast = reduction - slow;

        d.silentSamples = active ? 0 : std::min(d.silentSamples + 1, silenceHold + 1);
        const bool silent = d.silentSamples > silenceHold;
        if (!silent) d.maximumGrDb = std::max(d.maximumGrDb, reduction);

        const float fastStep = fast > d.fastDb
            ? decay(std::max(1.0e-6f, attackSeconds * driveScale(reduction) * attackShape * knobScale(reduction))) : releaseStep;
        d.fastDb = fast + (d.fastDb - fast) * fastStep;
        d.slowDb = slow + (d.slowDb - slow) * (slow > d.slowDb ? slowAttack : releaseStep);
        d.envelope = std::clamp(decibelsToGain(-static_cast<float>(d.fastDb + d.slowDb)), 0.001f, 1.0f);
        if (!std::isfinite(d.envelope)) d.envelope = 1.0f;
        if (silent && d.fastDb + d.slowDb < 0.05f) d.maximumGrDb = 0.0f;
    }

    // Reduction at a level over the threshold, dB. (A level that is not a number reads as the threshold.)
    float curveDb(float overDb) const noexcept
    {
        const float over = overDb >= 0.0f ? std::min(overDb, 30.0f) : 0.0f;
        const float index = over * static_cast<float>(kCurveSize - 1) / 30.0f;
        const int i0 = static_cast<int>(index), i1 = std::min(i0 + 1, kCurveSize - 1);
        const float fraction = index - static_cast<float>(i0);
        return curve[static_cast<size_t>(i0)]
            + fraction * (curve[static_cast<size_t>(i1)] - curve[static_cast<size_t>(i0)]);
    }

    // How much longer the attack takes at a settled reduction: constant ratios between six measured points.
    static float driveScale(float gr) noexcept
    {
        constexpr std::array<float, 6> at{{4.2865f, 6.6572f, 9.1406f, 14.1087f, 24.0669f, 34.0261f}};
        constexpr std::array<float, 6> scale{{14.8651f, 10.6649f, 7.8264f, 5.0588f, 2.9199f, 2.3322f}};
        if (gr <= at.front()) return scale.front();
        for (size_t i = 1; i < at.size(); ++i)
            if (gr <= at[i])
            {
                const float fraction = (gr - at[i - 1]) / (at[i] - at[i - 1]);
                return scale[i - 1] * std::pow(scale[i] / scale[i - 1], fraction);
            }
        return scale.back();
    }

    // The Attack knob's slow half, longer at shallow reduction than at deep.
    float knobScale(float gr) const noexcept
    {
        const float depth = std::clamp((gr - 14.0f) / 20.0f, 0.0f, 1.0f);
        const float atSlowStop = 1.45f - 0.20f * depth;
        const float atQuarter = 1.25f - 0.25f * depth;
        if (attackPosition <= 0.25f) return atSlowStop + 4.0f * attackPosition * (atQuarter - atSlowStop);
        if (attackPosition < 0.50f) return atQuarter + 4.0f * (attackPosition - 0.25f) * (1.0f - atQuarter);
        return 1.0f;
    }

    static constexpr std::array<float, 14> kSecondGr{{0.0f, 0.6f, 1.5f, 3.2f, 5.0f, 7.0f, 9.0f, 13.0f, 17.5f, 20.0f,
        23.0f, 25.5f, 28.0f, 40.0f}};
    static constexpr std::array<float, 14> kSecond{{0.003912f, 0.004212f, 0.003316f, 0.002510f, 0.002094f, 0.001966f,
        0.002194f, 0.003210f, 0.005215f, 0.006591f, 0.009206f, 0.012971f, 0.016280f, 0.018549f}};
    static constexpr std::array<float, 13> kThirdGr{{0.0f, 0.3543f, 1.0175f, 3.2496f, 6.9921f, 10.0089f, 12.6634f,
        19.8974f, 22.6659f, 27.5467f, 31.0579f, 33.4397f, 40.0f}};
    static constexpr std::array<float, 13> kThird{{-0.004527116f, -0.004527116f, -0.005052484f, -0.005072347f,
        -0.005519443f, -0.005649644f, -0.005065947f, -0.003015710f, -0.002580895f, -0.002362978f, -0.001939411f,
        -0.001867239f, -0.001867239f}};
    static constexpr std::array<float, 8> kFifthGr{{0.0f, 2.6305f, 3.2496f, 4.5656f, 6.9921f, 13.9253f, 33.4397f, 40.0f}};
    static constexpr std::array<float, 8> kFifth{{-0.000098400f, -0.000098400f, -0.000104240f, -0.000101680f,
        -0.000086860f, -0.000062020f, -0.000093440f, -0.000093440f}};
    static constexpr std::array<float, 14> kLowSecondGr{{0.0f, 0.9f, 1.4f, 2.0f, 2.6f, 4.0f, 7.0f, 8.9f, 12.6f, 18.0f,
        22.0f, 28.0f, 31.0f, 40.0f}};
    static constexpr std::array<float, 14> kLowSecond{{0.000000f, 0.000497f, 0.005382f, 0.009019f, 0.011509f, 0.016751f,
        0.024972f, 0.029460f, 0.032097f, 0.032621f, 0.032929f, 0.032396f, 0.031305f, 0.031302f}};
    static constexpr std::array<float, 8> kLowThirdGr{{0.0f, 0.2378f, 0.5373f, 0.7234f, 1.3622f, 2.5753f, 13.8515f, 40.0f}};
    static constexpr std::array<float, 8> kLowThird{{-0.002084180f, -0.004712892f, -0.003397340f, -0.003469579f,
        -0.005932644f, -0.006994165f, -0.004806491f, -0.006058491f}};
    static constexpr std::array<float, 18> kLowFifthGr{{0.0f, 0.7234f, 0.8882f, 0.9345f, 1.1328f, 1.3622f, 1.7057f,
        2.1781f, 2.5753f, 3.1896f, 3.9931f, 6.9247f, 9.8790f, 12.0660f, 13.8515f, 24.6525f, 34.3368f, 40.0f}};
    static constexpr std::array<float, 18> kLowFifth{{0.002167500f, 0.002167500f, 0.001150000f, 0.001378785f,
        0.001957890f, 0.002406180f, 0.002787915f, 0.003019200f, 0.002900880f, 0.002935050f, 0.002883795f, 0.002550765f,
        0.002316930f, 0.002024700f, 0.001853085f, 0.002283525f, 0.002515575f, 0.002515575f}};
};
}
