// Copyright (C) 2026 Dusk Audio, GNU GPL v3.0 or later (see repository LICENSE).
#include "MultiCompDSP.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>

namespace duskaudio
{
struct MultiCompDSPTestAccess
{
    // What a fresh True Peak detector holds: empty histories. Between blocks only.
    static void restartTruePeak(MultiCompDSP& dsp) noexcept { dsp.truePeakDetector.prepare(); }
};
} // namespace duskaudio

namespace
{
using duskaudio::MultiCompDSP;
using duskaudio::MultiCompMode;
using P = MultiCompDSP::Parameter;
using B = MultiCompDSP::MultibandParameter;
constexpr int kRate = 48000;
constexpr int kBlock = 256;
constexpr double kPi = 3.14159265358979323846;
int failures = 0;
bool finiteAudio = true;

void check(const char* name, bool passed)
{
    passed = passed && finiteAudio;
    std::printf("%s: %s\n", passed ? "PASS" : "FAIL", name);
    if (!passed) ++failures;
    finiteAudio = true;
}

float tone(int sample, float frequency, float amplitude)
{
    return amplitude * static_cast<float>(std::sin(2.0 * kPi * frequency * sample / kRate));
}

void configure(MultiCompDSP& dsp, MultiCompMode mode = MultiCompMode::Multiband,
               bool compression = false)
{
    dsp.setMode(static_cast<int>(mode));
    dsp.setOversampling(0);
    dsp.setParameter(P::AutoMakeup, 0.0f);
    dsp.setParameter(P::NoiseEnable, 0.0f);
    dsp.setParameter(P::Distortion, 0.0f);
    dsp.setParameter(P::DigitalMix, 100.0f);
    dsp.setParameter(P::DigitalOutput, 0.0f);
    dsp.setParameter(P::DigitalThreshold, compression ? -30.0f : 0.0f);
    dsp.setParameter(P::DigitalRatio, compression ? 8.0f : 1.0f);
    dsp.setParameter(P::DigitalAttack, 10.0f);
    dsp.setParameter(P::DigitalRelease, 100.0f);
    dsp.setParameter(P::MbMix, 100.0f);
    dsp.setParameter(P::MbOutput, 0.0f);
    for (int band = 0; band < 4; ++band)
    {
        dsp.setMultibandParameter(band, B::Threshold, compression ? -30.0f : 0.0f);
        dsp.setMultibandParameter(band, B::Ratio, compression ? 8.0f : 1.0f);
        dsp.setMultibandParameter(band, B::Attack, 10.0f);
        dsp.setMultibandParameter(band, B::Release, 100.0f);
        dsp.setMultibandParameter(band, B::Makeup, 0.0f);
    }
}

struct Render
{
    std::array<std::vector<float>, 2> audio;
    float reduction = 0.0f;
    int latency = 0;
};

template <typename Signal>
Render renderPrepared(MultiCompDSP& dsp, int count, int channels, bool external, Signal signal)
{
    Render result;
    result.latency = dsp.getLatencySamples();
    for (auto& channel : result.audio) channel.resize(static_cast<size_t>(count));
    std::array<std::array<float, kBlock>, 2> input{}, key{}, output{};
    const float* in[] = {input[0].data(), input[1].data()};
    const float* sc[] = {key[0].data(), key[1].data()};
    float* out[] = {output[0].data(), output[1].data()};
    for (int position = 0; position < count; position += kBlock)
    {
        const int length = std::min(kBlock, count - position);
        for (int ch = 0; ch < channels; ++ch)
            for (int i = 0; i < length; ++i)
                signal(position + i, ch, input[static_cast<size_t>(ch)][static_cast<size_t>(i)],
                       key[static_cast<size_t>(ch)][static_cast<size_t>(i)]);
        if (external) dsp.processBlockExternal(in, sc, out, channels, length);
        else dsp.processBlock(in, out, channels, length);
        result.reduction = std::min(result.reduction, dsp.getGainReduction());
        for (int ch = 0; ch < channels; ++ch)
        {
            for (int i = 0; i < length; ++i)
                finiteAudio = finiteAudio && std::isfinite(output[static_cast<size_t>(ch)][static_cast<size_t>(i)]);
            std::copy_n(output[static_cast<size_t>(ch)].data(), length,
                        result.audio[static_cast<size_t>(ch)].data() + position);
        }
    }
    return result;
}

double rms(const std::vector<float>& samples, int start)
{
    double energy = 0.0;
    for (size_t i = static_cast<size_t>(start); i < samples.size(); ++i)
        energy += static_cast<double>(samples[i]) * samples[i];
    return std::sqrt(energy / (samples.size() - static_cast<size_t>(start)));
}

double delta(const std::vector<float>& a, const std::vector<float>& b, int start = 0)
{
    double largest = 0.0;
    for (size_t i = static_cast<size_t>(start); i < a.size(); ++i)
        largest = std::max(largest, std::abs(static_cast<double>(a[i]) - b[i]));
    return largest;
}

// The first short block ends on a transient. The next must interpolate
// from that key, then the remaining quiet blocks must continue releasing.
// In Multiband the crossover and phase histories cross the same boundaries.
void testBlockBoundaries()
{
    for (const auto mode : {MultiCompMode::Digital, MultiCompMode::Multiband})
    {
        const auto render = [mode](int frames) {
            MultiCompDSP dsp;
            configure(dsp, mode, true);
            dsp.setOversampling(2);
            dsp.setParameter(P::DigitalAttack, 0.01f);
            for (int band = 0; band < 4; ++band)
                dsp.setMultibandParameter(band, B::Attack, 0.1f + band * 0.1f);
            dsp.prepare(kRate, kBlock);
            std::array<std::array<float, kBlock>, 2> audio{};
            audio[1][15] = 0.9f;
            for (int i = 0; i < kBlock; ++i) audio[0][i] = tone(i, 700.0f, 0.01f);
            for (int i = 0; i < kBlock; i += frames)
            {
                float* channels[] = {audio[0].data() + i, audio[1].data() + i};
                dsp.processBlock(channels, channels, 2, frames);
            }
            return audio;
        };
        const auto whole = render(kBlock);
        const auto split = render(16);
        float error = 0.0f, tail = 0.0f;
        for (int ch = 0; ch < 2; ++ch)
            for (int i = 0; i < kBlock; ++i)
            {
                finiteAudio &= std::isfinite(whole[ch][i]) && std::isfinite(split[ch][i]);
                error = std::max(error, std::abs(whole[ch][i] - split[ch][i]));
                if (ch == 0 && i >= kBlock / 2) tail = std::max(tail, std::abs(whole[ch][i]));
            }
        std::printf("Mode %d block boundaries: peak error %.9g, tail %.9g\n", static_cast<int>(mode), error, tail);
        check(mode == MultiCompMode::Digital ? "Digital preserves interpolation and release across quiet blocks"
                                             : "Multiband preserves crossover and band histories across blocks",
              tail > 0.001f && error < 1.0e-6f);
    }
}

void testCrossover()
{
    // Every host-valid topology with at least two bands, including non-adjacent
    // enabled bands. A coherent multitone measures each frequency separately.
    constexpr std::array<float, 12> frequencies{{50, 100, 200, 300, 500, 600, 750, 1000, 2000, 3000, 8000, 12000}};
    constexpr int count = 65536, start = count - kRate;
    double worstDb = 0.0, minimumMagnitude = 1.0;
    int worstMask = 0, worstConfig = 0, worstFrequency = 0, cases = 0;
    for (int config = 0; config < 2; ++config)
        for (int mask = 0; mask < 16; ++mask)
        {
            int enabled = 0;
            for (int band = 0; band < 4; ++band) enabled += (mask >> band) & 1;
            if (enabled < 2) continue;
            for (float mix : {0.0f, 50.0f, 100.0f})
            {
                MultiCompDSP dsp;
                configure(dsp);
                dsp.setParameter(P::MbMix, mix);
                if (config == 1)
                {
                    dsp.setParameter(P::Crossover1, 500.0f);
                    dsp.setParameter(P::Crossover2, 750.0f);
                    dsp.setParameter(P::Crossover3, 2000.0f);
                }
                // Enable first so the public setter's two-band guard does not
                // silently repair a temporary invalid mask during this sweep.
                for (int band = 0; band < 4; ++band) dsp.setMultibandParameter(band, B::Enabled, 1.0f);
                for (int band = 0; band < 4; ++band)
                    if ((mask & (1 << band)) == 0) dsp.setMultibandParameter(band, B::Enabled, 0.0f);
                dsp.prepare(kRate, kBlock);
                const auto result = renderPrepared(dsp, count, 1, false,
                    [&](int sample, int, float& input, float& key)
                    {
                        input = 0.0f;
                        for (float hz : frequencies) input += tone(sample, hz, 0.005f);
                        key = input;
                    });
                for (float hz : frequencies)
                {
                    double real = 0.0, imag = 0.0;
                    for (int i = start; i < count; ++i)
                    {
                        const double phase = 2.0 * kPi * hz * i / kRate;
                        real += result.audio[0][static_cast<size_t>(i)] * std::sin(phase);
                        imag += result.audio[0][static_cast<size_t>(i)] * std::cos(phase);
                    }
                    const double magnitude = 2.0 * std::hypot(real, imag) / (kRate * 0.005);
                    const double db = std::abs(20.0 * std::log10(magnitude));
                    minimumMagnitude = std::min(minimumMagnitude, magnitude);
                    if (db > worstDb)
                    {
                        worstDb = db;
                        worstMask = mask;
                        worstConfig = config;
                        worstFrequency = static_cast<int>(hz);
                    }
                }
                ++cases;
            }
        }
    std::printf("crossover: renders=%d tones=%zu worst=%.9g dB mask=%d config=%d Hz=%d minimumMagnitude=%.9g\n",
                cases, frequencies.size(), worstDb, worstMask, worstConfig, worstFrequency, minimumMagnitude);
    check("neutral Multiband remains flat for every enabled topology and dry/wet endpoint", cases == 66 && minimumMagnitude > 0.9 && worstDb < 0.025);
}

void testDigitalHighPass()
{
    double minimumRelief = 1000.0, largestDryDifference = 0.0, minimumWetRms = 1.0;
    float strongestCompression = 0.0f;
    for (int channels : {1, 2})
        for (bool external : {false, true})
            for (float mix : {0.0f, 100.0f})
            {
                std::array<Render, 2> results;
                for (int filter = 0; filter < 2; ++filter)
                {
                    MultiCompDSP dsp;
                    configure(dsp, MultiCompMode::Digital, true);
                    dsp.setExternalSidechain(external);
                    dsp.setParameter(P::DigitalAttack, 1.0f);
                    dsp.setParameter(P::DigitalMix, mix);
                    dsp.setParameter(P::SidechainHP, filter == 0 ? 0.0f : 500.0f);
                    dsp.prepare(kRate, kBlock);
                    results[static_cast<size_t>(filter)] = renderPrepared(dsp, kRate, channels, external,
                        [](int sample, int ch, float& input, float& key)
                        { input = tone(sample, 50.0f, ch == 0 ? 0.25f : 0.2f); key = input; });
                }
                strongestCompression = std::min(strongestCompression, results[0].reduction);
                for (int ch = 0; ch < channels; ++ch)
                    if (mix == 0.0f)
                        largestDryDifference = std::max(largestDryDifference, delta(results[0].audio[static_cast<size_t>(ch)], results[1].audio[static_cast<size_t>(ch)]));
                    else
                    {
                        const double reference = rms(results[0].audio[static_cast<size_t>(ch)], kRate / 2);
                        minimumWetRms = std::min(minimumWetRms, reference);
                        minimumRelief = std::min(minimumRelief, 20.0 * std::log10(rms(results[1].audio[static_cast<size_t>(ch)], kRate / 2) / reference));
                    }
            }
    std::printf("Digital SC HP: minimum LF compression relief=%.9g dB dryDelta=%.9g activeGR=%.9g dB\n", minimumRelief, largestDryDifference, strongestCompression);
    check("Digital SC HP filters internal and external detectors in mono/stereo while preserving dry audio", minimumWetRms > 0.001 && minimumRelief > 3.0 && largestDryDifference < 1.0e-7 && strongestCompression < -6.0f);
}

void testLookahead()
{
    double largestPeakRatio = 0.0, largestDryDelta = 0.0;
    bool correctLatency = true, excited = true;
    float weakestCompression = -100.0f;
    for (MultiCompMode mode : {MultiCompMode::Multiband, MultiCompMode::Digital})
        for (int channels : {1, 2})
            for (bool external : {false, true})
                for (float mix : {0.0f, 100.0f})
                {
                    std::array<Render, 2> results;
                    for (int setting = 0; setting < 2; ++setting)
                    {
                        MultiCompDSP dsp;
                        configure(dsp, mode, true);
                        dsp.setExternalSidechain(external);
                        dsp.setParameter(P::GlobalLookahead, setting == 0 ? 0.0f : 10.0f);
                        dsp.setParameter(mode == MultiCompMode::Multiband ? P::MbMix : P::DigitalMix, mix);
                        dsp.prepare(kRate, kBlock);
                        results[static_cast<size_t>(setting)] = renderPrepared(dsp, 32768, channels, external,
                            [](int sample, int, float& input, float& key)
                            { input = sample >= 2048 && sample < 18000 ? tone(sample - 2048, 1000.0f, 0.6f) : 0.0f; key = input; });
                    }
                    correctLatency = correctLatency && results[1].latency - results[0].latency == 480;
                    if (mix == 0.0f)
                    {
                        for (size_t i = 0; i + 480 < results[0].audio[0].size(); ++i)
                            largestDryDelta = std::max(largestDryDelta, std::abs(static_cast<double>(results[0].audio[0][i]) - results[1].audio[0][i + 480]));
                    }
                    else
                    {
                        double originalPeak = 0.0, anticipatedPeak = 0.0;
                        for (int i = 2048; i < 2288; ++i)
                        {
                            originalPeak = std::max(originalPeak, std::abs(static_cast<double>(results[0].audio[0][static_cast<size_t>(i)])));
                            anticipatedPeak = std::max(anticipatedPeak, std::abs(static_cast<double>(results[1].audio[0][static_cast<size_t>(i + 480)])));
                        }
                        largestPeakRatio = std::max(largestPeakRatio, anticipatedPeak / originalPeak);
                        excited = excited && originalPeak > 0.1 && anticipatedPeak > 0.01;
                        weakestCompression = std::max(weakestCompression, results[1].reduction);
                        std::printf("lookahead: mode=%d channels=%d external=%d peak0=%.9g peak10=%.9g ratio=%.9g\n", static_cast<int>(mode), channels, external, originalPeak, anticipatedPeak, anticipatedPeak / originalPeak);
                    }
                }
    std::printf("lookahead: worst onset ratio=%.9g dryDelta=%.9g weakestGR=%.9g dB latencyCorrect=%d\n", largestPeakRatio, largestDryDelta, weakestCompression, correctLatency);
    check("global lookahead anticipates internal and external compression without altering aligned dry audio", excited && correctLatency && largestPeakRatio < 0.8 && largestDryDelta < 1.0e-6 && weakestCompression < -6.0f);
}

void testMidSideKey()
{
    double largestOrthogonalDifference = 0.0, minimumMatchingAttenuation = 1000.0;
    double minimumReferenceRms = 1.0;
    for (MultiCompMode mode : {MultiCompMode::Multiband, MultiCompMode::Digital})
        for (int audioSide = 0; audioSide < 2; ++audioSide)
        {
            std::array<double, 3> levels{};
            // Silent, orthogonal, matching key. Both audio components and
            // both external-key components must exercise real compression.
            for (int keyKind = 0; keyKind < 3; ++keyKind)
            {
                MultiCompDSP dsp;
                configure(dsp, mode, true);
                dsp.setParameter(P::StereoLinkMode, 1.0f);
                dsp.setExternalSidechain(true);
                dsp.prepare(kRate, kBlock);
                auto result = renderPrepared(dsp, 65536, 2, true,
                    [&](int sample, int ch, float& input, float& key)
                    {
                        input = tone(sample, 1000.0f, 0.15f) * (ch == 1 && audioSide ? -1.0f : 1.0f);
                        const bool keySide = keyKind == 2 ? audioSide != 0 : audioSide == 0;
                        key = keyKind == 0 ? 0.0f : tone(sample, 1000.0f, 0.6f) * (ch == 1 && keySide ? -1.0f : 1.0f);
                    });
                levels[static_cast<size_t>(keyKind)] = rms(result.audio[0], 32768);
            }
            minimumReferenceRms = std::min(minimumReferenceRms, levels[0]);
            const double orthogonal = std::abs(20.0 * std::log10(levels[1] / levels[0]));
            const double matching = -20.0 * std::log10(levels[2] / levels[0]);
            largestOrthogonalDifference = std::max(largestOrthogonalDifference, orthogonal);
            minimumMatchingAttenuation = std::min(minimumMatchingAttenuation, matching);
            std::printf("M/S key: mode=%d audioSide=%d orthogonalDelta=%.9g dB matchingAttenuation=%.9g dB\n", static_cast<int>(mode), audioSide, orthogonal, matching);
        }
    check("external M/S keys compress their matching component and preserve the orthogonal component", minimumReferenceRms > 0.05 && largestOrthogonalDifference < 0.05 && minimumMatchingAttenuation > 6.0);
}

void testAutoMakeup()
{
    double largestAutomaticDelta = 0.0, largestManualError = 0.0, minimumRms = 1.0;
    for (MultiCompMode mode : {MultiCompMode::Multiband, MultiCompMode::Digital})
        for (bool external : {false, true})
            for (bool automatic : {false, true})
            {
                std::array<double, 2> levels{};
                for (int output = 0; output < 2; ++output)
                {
                    MultiCompDSP dsp;
                    configure(dsp, mode);
                    dsp.setExternalSidechain(external);
                    dsp.setParameter(P::AutoMakeup, automatic ? 1.0f : 0.0f);
                    dsp.setParameter(mode == MultiCompMode::Multiband ? P::MbOutput : P::DigitalOutput, output == 0 ? 0.0f : 24.0f);
                    dsp.prepare(kRate, kBlock);
                    const auto result = renderPrepared(dsp, 6 * kRate, 1, external,
                        [](int sample, int, float& input, float& key) { input = tone(sample, 1000.0f, 0.01f); key = 0.0f; });
                    levels[static_cast<size_t>(output)] = rms(result.audio[0], 5 * kRate);
                }
                minimumRms = std::min(minimumRms, levels[0]);
                const double change = 20.0 * std::log10(levels[1] / levels[0]);
                std::printf("output gain: mode=%d automatic=%d external=%d output0to24=%.9g dB\n", static_cast<int>(mode), automatic, external, change);
                if (automatic && !external) largestAutomaticDelta = std::max(largestAutomaticDelta, std::abs(change));
                else largestManualError = std::max(largestManualError, std::abs(change - 24.0));
            }
    check("Auto Makeup owns internal-key output while manual and external-key output remain effective", minimumRms > 0.001 && largestAutomaticDelta < 0.025 && largestManualError < 0.025);
}

void testDisabledSolo()
{
    double largestIgnoredSoloDelta = 0.0, largestBypassDelta = 0.0;
    double minimumAudibleRms = 1.0, minimumActiveSoloAttenuation = 1000.0;
    for (float mix : {0.0f, 50.0f, 100.0f})
        for (bool bypass : {false, true})
        {
            std::array<Render, 3> results;
            for (int soloKind = 0; soloKind < 3; ++soloKind)
            {
                MultiCompDSP dsp;
                configure(dsp);
                dsp.setParameter(P::MbMix, mix);
                dsp.setBypass(bypass);
                if (soloKind == 1) dsp.setMultibandParameter(1, B::Solo, 1.0f);
                if (soloKind == 2) dsp.setMultibandParameter(0, B::Solo, 1.0f);
                dsp.prepare(kRate, kBlock);
                // Reproduce the UI sequence: run an enabled solo, disable it,
                // then let the output settle with the solo value retained.
                renderPrepared(dsp, 2048, 2, false,
                    [](int sample, int, float& input, float& key) { input = tone(sample, 8000.0f, 0.1f); key = input; });
                dsp.setMultibandParameter(1, B::Enabled, 0.0f);
                results[static_cast<size_t>(soloKind)] = renderPrepared(dsp, 16384, 2, false,
                    [](int sample, int, float& input, float& key) { input = tone(sample + 2048, 8000.0f, 0.1f); key = input; });
            }
            const double audibleRms = rms(results[0].audio[0], 8192);
            minimumAudibleRms = std::min(minimumAudibleRms, audibleRms);
            const double ignoredDelta = delta(results[0].audio[0], results[1].audio[0], 8192);
            largestIgnoredSoloDelta = std::max(largestIgnoredSoloDelta, ignoredDelta);
            if (bypass) largestBypassDelta = std::max(largestBypassDelta, delta(results[0].audio[0], results[2].audio[0], 8192));
            else minimumActiveSoloAttenuation = std::min(minimumActiveSoloAttenuation, -20.0 * std::log10(rms(results[2].audio[0], 8192) / audibleRms));
        }
    std::printf("disabled Solo: ignoredDelta=%.9g bypassDelta=%.9g minimumReferenceRms=%.9g activeSoloAttenuation=%.9g dB\n", largestIgnoredSoloDelta, largestBypassDelta, minimumAudibleRms, minimumActiveSoloAttenuation);
    check("disabled-band Solo cannot hide or mute active bands while enabled Solo and bypass retain their behavior", minimumAudibleRms > 0.05 && largestIgnoredSoloDelta < 1.0e-6 && largestBypassDelta < 1.0e-6 && minimumActiveSoloAttenuation > 20.0);
}

void testMixAlignment()
{
    double largestError = 0.0, largestPhaseError = 0.0, minimumEndpointDifference = 1.0;
    for (bool padding : {false, true})
        for (bool external : {false, true})
            for (bool midSide : {false, true})
                for (float lookahead : {0.0f, 10.0f})
                    for (bool compression : {false, true})
                    {
                        std::array<Render, 3> results;
                        for (int mix = 0; mix < 3; ++mix)
                        {
                            MultiCompDSP dsp;
                            configure(dsp, MultiCompMode::Multiband, compression);
                            if (!compression) dsp.setParameter(P::MbOutput, -6.020599913f);
                            dsp.setParameter(P::Crossover1, 500.0f);
                            dsp.setParameter(P::Crossover2, 750.0f);
                            dsp.setParameter(P::Crossover3, 2000.0f);
                            dsp.setParameter(P::MbMix, mix * 50.0f);
                            dsp.setParameter(P::GlobalLookahead, lookahead);
                            dsp.setParameter(P::StereoLinkMode, midSide ? 1.0f : 0.0f);
                            dsp.setExternalSidechain(external);
                            dsp.setHostLatencyPadding(padding);
                            dsp.prepare(kRate, kBlock);
                            results[static_cast<size_t>(mix)] = renderPrepared(dsp, 16384, 2, external,
                                [](int sample, int ch, float& input, float& key)
                                {
                                    input = tone(sample, 80.0f, 0.1f) + tone(sample, ch == 0 ? 600.0f : 1000.0f, 0.05f)
                                          + tone(sample, 3000.0f, 0.05f) + tone(sample, 12000.0f, 0.02f);
                                    key = input;
                                });
                        }
                        minimumEndpointDifference = std::min(minimumEndpointDifference, delta(results[0].audio[0], results[2].audio[0], 8192));
                        for (int ch = 0; ch < 2; ++ch)
                            for (size_t sample = 8192; sample < results[0].audio[0].size(); ++sample)
                            {
                                const double expected = 0.5 * (results[0].audio[static_cast<size_t>(ch)][sample] + results[2].audio[static_cast<size_t>(ch)][sample]);
                                largestError = std::max(largestError, std::abs(results[1].audio[static_cast<size_t>(ch)][sample] - expected));
                                if (!compression)
                                    largestPhaseError = std::max(largestPhaseError, std::abs(results[2].audio[static_cast<size_t>(ch)][sample] - 0.5 * results[0].audio[static_cast<size_t>(ch)][sample]));
                            }
                    }
    std::printf("Multiband mix: midpointError=%.9g phaseError=%.9g minimumDryWetDifference=%.9g\n", largestError, largestPhaseError, minimumEndpointDifference);
    check("Multiband dry/wet interpolation preserves aligned L/R and M/S audio with latency padding and lookahead", largestError < 2.0e-6 && largestPhaseError < 2.0e-6 && minimumEndpointDifference > 0.01);
}

void testCrossoverLifecycle()
{
    const auto programme = [](int sample, int ch, float& input, float& key)
    {
        input = tone(sample, ch == 0 ? 600.0f : 3000.0f, 0.1f);
        key = input;
    };
    const auto silence = [](int, int, float& input, float& key) { input = key = 0.0f; };
    const auto initialize = [](MultiCompDSP& dsp)
    {
        configure(dsp, MultiCompMode::Multiband, true);
        dsp.setParameter(P::Crossover1, 500.0f);
        dsp.setParameter(P::Crossover2, 750.0f);
        dsp.setParameter(P::Crossover3, 2000.0f);
        dsp.setParameter(P::GlobalLookahead, 10.0f);
        dsp.setExternalSidechain(true);
    };
    double largestResetDelta = 0.0, largestPrepareDelta = 0.0;
    for (int channels : {1, 2})
    {
        MultiCompDSP reused, fresh;
        initialize(reused);
        initialize(fresh);
        reused.prepare(kRate, kBlock);
        renderPrepared(reused, 4096, channels, true, programme);
        reused.reset();
        fresh.prepare(kRate, kBlock);
        const auto resetRender = renderPrepared(reused, 4096, channels, true, programme);
        const auto freshRender = renderPrepared(fresh, 4096, channels, true, programme);
        for (int ch = 0; ch < channels; ++ch)
            largestResetDelta = std::max(largestResetDelta, delta(resetRender.audio[static_cast<size_t>(ch)], freshRender.audio[static_cast<size_t>(ch)]));
        // Re-prepare twice after nonzero history and a rate/block-size change.
        reused.prepare(96000.0, 128);
        reused.prepare(96000.0, 128);
        fresh.prepare(96000.0, 128);
        const auto repeatRender = renderPrepared(reused, 4096, channels, true, programme);
        const auto rateRender = renderPrepared(fresh, 4096, channels, true, programme);
        for (int ch = 0; ch < channels; ++ch)
            largestPrepareDelta = std::max(largestPrepareDelta, delta(repeatRender.audio[static_cast<size_t>(ch)], rateRender.audio[static_cast<size_t>(ch)]));
    }

    MultiCompDSP topology;
    initialize(topology);
    topology.setParameter(P::GlobalLookahead, 0.0f);
    topology.prepare(kRate, kBlock);
    const auto warm = renderPrepared(topology, 4096, 2, true, programme);
    topology.setMultibandParameter(1, B::Enabled, 0.0f);
    topology.setMultibandParameter(2, B::Enabled, 0.0f);
    renderPrepared(topology, 8192, 2, true, silence);
    topology.setMultibandParameter(1, B::Enabled, 1.0f);
    topology.setMultibandParameter(2, B::Enabled, 1.0f);
    const auto restored = renderPrepared(topology, 512, 2, true, silence);
    double topologyTail = 0.0;
    for (const auto& channel : restored.audio)
        for (float sample : channel) topologyTail = std::max(topologyTail, std::abs(static_cast<double>(sample)));

    // A reduced-channel callback must retire an absent channel's crossover,
    // compensation and detector histories rather than exposing a stale tail.
    MultiCompDSP mono;
    configure(mono);
    mono.prepare(kRate, kBlock);
    const auto stereoWarm = renderPrepared(mono, 4096, 2, false, programme);
    renderPrepared(mono, 8192, 1, false, silence);
    const auto resumed = renderPrepared(mono, 512, 2, false, silence);
    double resumedRight = 0.0;
    for (float sample : resumed.audio[1]) resumedRight = std::max(resumedRight, std::abs(static_cast<double>(sample)));
    const double warmLevel = std::min(rms(warm.audio[0], 2048), rms(stereoWarm.audio[1], 2048));
    std::printf("crossover lifecycle: resetDelta=%.9g reprepareDelta=%.9g restoredTopologyTail=%.9g resumedRightPeak=%.9g warmRms=%.9g\n", largestResetDelta, largestPrepareDelta, topologyTail, resumedRight, warmLevel);
    check("Multiband crossover and detector histories clear on reset, prepare, topology reactivation and reduced channels", warmLevel > 0.001 && largestResetDelta < 1.0e-7 && largestPrepareDelta < 1.0e-7 && topologyTail < 1.0e-7 && resumedRight < 1.0e-7);
}

// Amplitude of the `hz` component of `samples` over [start, end).
double toneLevel(const std::vector<float>& samples, float hz, int start, int end)
{
    double real = 0.0, imag = 0.0;
    for (int i = start; i < end; ++i)
    {
        const double phase = 2.0 * kPi * hz * i / kRate;
        real += samples[static_cast<size_t>(i)] * std::sin(phase);
        imag += samples[static_cast<size_t>(i)] * std::cos(phase);
    }
    return 2.0 * std::hypot(real, imag) / (end - start);
}

// True Peak's reading of a key has a step at every zero crossing. Multiband splits its key into bands after it, and
// there those steps opened the bands above the key's own (a 1 kHz key held HIGH down by 6 dB), so Multiband detects
// without it, on the track and on a key the host supplies. The other modes react to it on any external key, and on the
// track in Opto, VCA and Digital: truePeakApplies(), which the editor greys the button by. SC Listen plays the key
// itself, not its reading, in every mode. A 12 kHz tone at -6 dBFS whose samples all miss its peaks by 3 dB, over a
// 100 Hz one.
void testTruePeakActsWhereItSays()
{
    constexpr int count = kRate / 2;
    const float crest = static_cast<float>(std::pow(10.0, -6.0 / 20.0));
    bool reacts = true, listens = true;
    float weakestCompression = -100.0f;
    for (int mode = 0; mode < duskaudio::kMultiCompModes; ++mode)
        for (int channels : {1, 2})
            for (bool external : {false, true})
            {
                const auto renderWith = [&](bool truePeak, float quality, bool listen) {
                    MultiCompDSP dsp;
                    configure(dsp, static_cast<MultiCompMode>(mode), true);
                    dsp.setParameter(P::OptoPeakReduction, 80.0f);
                    dsp.setParameter(P::FetInput, 20.0f);
                    dsp.setParameter(P::VcaThreshold, -30.0f);
                    dsp.setParameter(P::BusThreshold, -20.0f);
                    dsp.setParameter(P::StudioVcaThreshold, -30.0f);
                    dsp.setParameter(P::TruePeakEnable, truePeak ? 1.0f : 0.0f);
                    dsp.setParameter(P::TruePeakQuality, quality);
                    dsp.setParameter(P::GlobalSidechainListen, listen ? 1.0f : 0.0f);
                    dsp.setExternalSidechain(external);
                    dsp.prepare(kRate, kBlock);
                    return renderPrepared(dsp, count, channels, external, [crest](int sample, int, float& input, float& key)
                        { input = tone(2 * sample + 1, 6000.0f, crest) + tone(sample, 100.0f, 0.01f); key = input; });
                };
                const auto difference = [channels](const Render& a, const Render& b) {
                    double most = 0.0;
                    for (int ch = 0; ch < channels; ++ch)
                        most = std::max(most, delta(a.audio[static_cast<size_t>(ch)], b.audio[static_cast<size_t>(ch)]));
                    return most;
                };
                const bool applies = duskaudio::truePeakApplies(static_cast<MultiCompMode>(mode), external);
                const Render off = renderWith(false, 0.0f, false), heard = renderWith(false, 0.0f, true);
                weakestCompression = std::max(weakestCompression, off.reduction);
                for (float quality : {0.0f, 1.0f})
                {
                    const double change = difference(off, renderWith(true, quality, false));
                    const double listenChange = difference(heard, renderWith(true, quality, true));
                    if ((applies ? change < 1.0e-3 : change != 0.0) || listenChange != 0.0)
                        std::printf("True Peak %dX, mode=%d channels=%d external=%d: output changes by %.3g (%s), SC Listen by %.3g (wanted 0)\n",
                                    quality > 0.0f ? 8 : 4, mode, channels, external, change, applies ? "wanted more" : "wanted 0", listenChange);
                    reacts = reacts && (applies ? change > 1.0e-3 : change == 0.0);
                    listens = listens && listenChange == 0.0;
                }
            }
    std::printf("True Peak in 8 modes, mono and stereo, on the track and an external key: weakest reduction %.2f dB\n",
                static_cast<double>(weakestCompression));
    check("True Peak acts on every detector it applies to and on no other", reacts && weakestCompression < -3.0f);
    check("SC Listen plays the key itself with True Peak on", listens);
}

// RMS of `samples` over [start, start + length), in dB.
double windowDb(const std::vector<float>& samples, int start, int length)
{
    double energy = 0.0;
    for (int i = start; i < start + length; ++i)
        energy += static_cast<double>(samples[static_cast<size_t>(i)]) * samples[static_cast<size_t>(i)];
    return 10.0 * std::log10(std::max(energy / length, 1.0e-30));
}

// A reduced-channel (mono) callback returns channel 1's band envelopes to rest, as it already does that channel's
// filters, so stereo resumed after it starts the right channel from rest whatever that channel compressed before.
// The right channel compresses hard (1 kHz at -6 dBFS, bands at -30 dB 8:1), then the host sends mono callbacks,
// then stereo with the right channel at -40 dBFS, below every knee. Over the first 100 ms of the resumed stereo the
// right channel's 10 ms levels must match a control whose right channel was silent before the same mono period. A
// fresh instance given only the resumed stereo is a second from-rest render: the bound is the larger of 0.01 dB
// and ten times the two controls' own disagreement.
void testMultibandMonoResume()
{
    static constexpr int stereoBefore = 8192, monoCallbacks = 8, resumed = 8192, window = kRate / 100, windows = 10;
    const auto render = [](bool rightCompressed, bool history)
    {
        MultiCompDSP dsp;
        configure(dsp, MultiCompMode::Multiband, true);
        dsp.prepare(kRate, kBlock);
        float reduction = 0.0f;
        if (history)
        {
            reduction = renderPrepared(dsp, stereoBefore, 2, false,
                [rightCompressed](int sample, int ch, float& input, float& key)
                {
                    input = ch == 0 ? tone(sample, 600.0f, 0.01f) : rightCompressed ? tone(sample, 1000.0f, 0.5f) : 0.0f;
                    key = input;
                }).reduction;
            renderPrepared(dsp, monoCallbacks * kBlock, 1, false,
                [](int sample, int, float& input, float& key) { input = tone(sample + stereoBefore, 600.0f, 0.01f); key = input; });
        }
        auto result = renderPrepared(dsp, resumed, 2, false,
            [](int sample, int ch, float& input, float& key) { input = tone(sample, ch == 0 ? 600.0f : 1000.0f, 0.01f); key = input; });
        result.reduction = std::min(result.reduction, reduction);
        return result;
    };
    const Render stale = render(true, true), control = render(false, true), fresh = render(false, false);
    double resumeError = 0.0, controlSpread = 0.0, deepestResume = 0.0;
    for (int w = 0; w < windows; ++w)
    {
        const double reference = windowDb(control.audio[1], w * window, window);
        const double staleDb = windowDb(stale.audio[1], w * window, window);
        resumeError = std::max(resumeError, std::abs(staleDb - reference));
        controlSpread = std::max(controlSpread, std::abs(windowDb(fresh.audio[1], w * window, window) - reference));
        deepestResume = std::min(deepestResume, staleDb - reference);
    }
    const double bound = std::max(0.01, 10.0 * controlSpread);
    const double restingLevel = windowDb(control.audio[1], resumed - window, window);
    std::printf("Multiband mono resume: right channel over the first 100 ms error=%.9g dB (deepest %.9g dB) bound=%.9g dB controlSpread=%.9g dB beforeGR=%.9g dB restingLevel=%.9g dB\n",
                resumeError, deepestResume, bound, controlSpread, stale.reduction, restingLevel);
    check("a mono callback returns the right channel's band envelopes to rest for the stereo that follows",
          stale.reduction < -6.0f && restingLevel > -45.0 && resumeError <= bound);
}

// One stretch of programme: the mode, True Peak, the external key, the 1 kHz tone's peak level and its length.
struct Phase
{
    MultiCompMode mode;
    bool truePeak;
    bool externalKey;
    float level;
    int samples;
};

// The phases in order on one instance, the tone continuous across them on both channels and as the external key.
// Returns the last phase's audio, with the deepest gain reduction of the phases before it. `restart` hands the last
// phase a fresh True Peak detector (MultiCompDSPTestAccess::restartTruePeak) as it begins.
Render renderPhases(const std::vector<Phase>& phases, bool restart)
{
    MultiCompDSP dsp;
    configure(dsp, phases.front().mode, true);
    // The fastest Digital and band attacks, and Opto well into its range, so a key that reads stale peaks pulls the
    // gain down within those few samples.
    dsp.setParameter(P::DigitalAttack, 0.01f);
    for (int band = 0; band < 4; ++band) dsp.setMultibandParameter(band, B::Attack, 0.1f);
    dsp.setParameter(P::OptoPeakReduction, 80.0f);
    dsp.setParameter(P::StudioVcaThreshold, -30.0f);
    dsp.setParameter(P::StudioVcaAutoRelease, 0.0f);
    dsp.setParameter(P::StudioVcaRelease, 100.0f);
    dsp.prepare(kRate, kBlock);
    Render result;
    int start = 0;
    for (size_t p = 0; p < phases.size(); ++p)
    {
        const Phase& phase = phases[p];
        const bool last = p + 1 == phases.size();
        dsp.setMode(static_cast<int>(phase.mode));
        dsp.setParameter(P::TruePeakEnable, phase.truePeak ? 1.0f : 0.0f);
        dsp.setExternalSidechain(phase.externalKey);
        if (last && restart) duskaudio::MultiCompDSPTestAccess::restartTruePeak(dsp);
        const Render part = renderPrepared(dsp, phase.samples, 2, phase.externalKey,
            [&phase, start](int sample, int, float& input, float& key) { input = key = tone(start + sample, 1000.0f, phase.level); });
        if (last) result.audio = part.audio;
        else result.reduction = std::min(result.reduction, part.reduction);
        start += phase.samples;
    }
    return result;
}

// The largest difference of 10 ms levels over the first `windows` windows of both channels, in dB.
double windowError(const Render& a, const Render& b, int windows)
{
    constexpr int window = kRate / 100;
    double error = 0.0;
    for (int ch = 0; ch < 2; ++ch)
        for (int w = 0; w < windows; ++w)
            error = std::max(error, std::abs(windowDb(a.audio[static_cast<size_t>(ch)], w * window, window)
                                             - windowDb(b.audio[static_cast<size_t>(ch)], w * window, window)));
    return error;
}

// True Peak's detector reads a 16-sample history per channel, and nothing reads it in a mode it does not apply to or
// while True Peak is off. When it is read again it must start from rest, not from the audio before
// that idle stretch, which its first samples read as peaks: a loud programme played before Multiband pulled the next
// mode down by as much as 18 dB over its first 10 ms. A 1 kHz tone throughout, True Peak on unless stated.
//   [a] Digital, then Opto: the mode with the tone at -0.9 dBFS, Multiband on its internal key at -40 dBFS, then the
//       mode again at -40 dBFS. Over its first 120 ms both channels' 10 ms levels must match a control whose tone
//       before Multiband was -40 dBFS. A second control, silent before Multiband, is a second from-rest render: the
//       bound is the larger of 0.01 dB and ten times the two controls' own disagreement.
//   [b] Digital with True Peak switched off after the loud tone and on again at -40 dBFS: the render must equal,
//       sample for sample, the same render given a fresh detector where True Peak comes back.
//   [c] Studio VCA on an external key (the loud tone), then on the track, which it does not read through True Peak,
//       then on the external key again at -40 dBFS: the same, where the external key comes back.
void testTruePeakRestart()
{
    static constexpr int loud = 12288, idle = 24576, after = 6144, windows = 12;
    static constexpr float loudLevel = 0.9f, quietLevel = 0.01f;
    for (MultiCompMode mode : {MultiCompMode::Digital, MultiCompMode::Opto})
    {
        const auto programme = [mode](float before) {
            return std::vector<Phase>{{mode, true, false, before, loud},
                                      {MultiCompMode::Multiband, true, false, quietLevel, idle},
                                      {mode, true, false, quietLevel, after}};
        };
        const Render stale = renderPhases(programme(loudLevel), false);
        const Render control = renderPhases(programme(quietLevel), false);
        const Render silent = renderPhases(programme(0.0f), false);
        const double error = windowError(stale, control, windows);
        const double controlSpread = windowError(silent, control, windows);
        const double bound = std::max(0.01, 10.0 * controlSpread);
        const double firstWindow = windowDb(stale.audio[0], 0, kRate / 100) - windowDb(control.audio[0], 0, kRate / 100);
        const double level = windowDb(control.audio[0], 0, windows * kRate / 100);
        std::printf("True Peak after Multiband's internal key: mode=%d first 120 ms error=%.9g dB (first 10 ms %.9g dB) bound=%.9g dB controlSpread=%.9g dB beforeGR=%.9g dB level=%.9g dB\n",
                    static_cast<int>(mode), error, firstWindow, bound, controlSpread, stale.reduction, level);
        check(mode == MultiCompMode::Digital
                  ? "Digital entered from Multiband's internal key starts True Peak from rest"
                  : "Opto entered from Multiband's internal key starts True Peak from rest",
              stale.reduction < -6.0f && level > -50.0 && error <= bound);
    }

    const auto exactRestart = [](const char* name, const std::vector<Phase>& phases)
    {
        const Render stale = renderPhases(phases, false);
        const Render fresh = renderPhases(phases, true);
        double difference = 0.0;
        for (int ch = 0; ch < 2; ++ch)
            difference = std::max(difference, delta(stale.audio[static_cast<size_t>(ch)], fresh.audio[static_cast<size_t>(ch)]));
        const double level = windowDb(fresh.audio[0], 0, windows * kRate / 100);
        std::printf("True Peak %s: largest difference from a fresh detector=%.9g (worst 10 ms level over the first 120 ms %.9g dB) beforeGR=%.9g dB level=%.9g dB\n",
                    name, difference, windowError(stale, fresh, windows), stale.reduction, level);
        return stale.reduction < -6.0f && level > -50.0 && difference == 0.0;
    };
    check("True Peak switched off and on again in Digital restarts its detector",
          exactRestart("off and on again in Digital",
                       {{MultiCompMode::Digital, true, false, loudLevel, loud},
                        {MultiCompMode::Digital, false, false, quietLevel, idle},
                        {MultiCompMode::Digital, true, false, quietLevel, after}}));
    check("Studio VCA's external key after the track restarts the True Peak detector",
          exactRestart("on Studio VCA's external key after the track",
                       {{MultiCompMode::StudioVCA, true, true, loudLevel, loud},
                        {MultiCompMode::StudioVCA, true, false, quietLevel, idle},
                        {MultiCompMode::StudioVCA, true, true, quietLevel, after}}));
}
}

int main(int argc, char** argv)
{
    const auto selected = [&](const char* name) { return argc == 1 || (argc == 2 && std::strcmp(argv[1], name) == 0); };
    if (selected("--boundaries")) testBlockBoundaries();
    if (selected("--crossover")) testCrossover();
    if (selected("--digital-hp")) testDigitalHighPass();
    if (selected("--lookahead")) testLookahead();
    if (selected("--mid-side")) testMidSideKey();
    if (selected("--auto-makeup")) testAutoMakeup();
    if (selected("--disabled-solo")) testDisabledSolo();
    if (selected("--mix-alignment")) testMixAlignment();
    if (selected("--crossover-lifecycle")) testCrossoverLifecycle();
    if (selected("--true-peak-key")) testTruePeakActsWhereItSays();
    if (selected("--mono-resume")) testMultibandMonoResume();
    if (selected("--true-peak-restart")) testTruePeakRestart();
    std::printf("Modern compressor regression failures: %d\n", failures);
    return failures == 0 ? 0 : 1;
}
