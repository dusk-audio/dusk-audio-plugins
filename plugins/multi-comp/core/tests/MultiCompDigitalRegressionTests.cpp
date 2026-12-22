// Copyright (C) 2026 Dusk Audio, GNU GPL v3.0 or later (see repository LICENSE).
#include "../MultiCompDSP.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <vector>

namespace
{
using duskaudio::MultiCompDSP;
using duskaudio::MultiCompMode;
using duskaudio::MultiCompModes;
using duskaudio::MultiCompParameterState;
using Parameter = MultiCompDSP::Parameter;

int failures = 0;

void check(bool condition, const char* message)
{
    std::printf("%s: %s\n", condition ? "PASS" : "FAIL", message);
    if (!condition) ++failures;
}

void configure(MultiCompParameterState& p)
{
    p.digitalThreshold.store(-20.0f);
    p.digitalRatio.store(4.0f);
    p.digitalKnee.store(0.0f);
    p.digitalAttack.store(0.01f);
    p.digitalRelease.store(1.0f);
    p.digitalOutput.store(0.0f);
    p.digitalLookahead.store(0.0f);
    p.digitalAdaptive.store(false);
}

void testAttackRange()
{
    double maxError = 0.0;
    float fastestFirst = 0.0f, slowerFirst = 0.0f;
    constexpr float carrier = 0.02f, key = 0.8f;
    const double reduction = (20.0 * std::log10(static_cast<double>(key)) + 20.0) * 0.9;
    const double target = std::pow(10.0, -reduction / 20.0);
    for (double rate : {48000.0, 96000.0, 192000.0})
        for (int factor : {1, 2, 4})
            for (float attackMs : {0.01f, 0.02f, 0.05f, 0.09f, 0.1f, 1.0f, 100.0f})
            {
                MultiCompModes modes;
                modes.prepare(rate, 256, factor);
                MultiCompParameterState p;
                configure(p);
                p.digitalRatio.store(10.0f);
                p.digitalAttack.store(attackMs);
                const double coefficient = std::exp(-1.0 / (static_cast<double>(attackMs) * 0.001 * rate * factor));
                double reference = 1.0;
                for (int n = 0; n < 16; ++n)
                {
                    reference = coefficient * reference + (1.0 - coefficient) * target;
                    const float output = modes.process(MultiCompMode::Digital, carrier, 0, key, p);
                    maxError = std::max(maxError, std::abs(output - carrier * reference));
                    if (rate == 48000.0 && factor == 1 && n == 0)
                    {
                        if (attackMs == 0.01f) fastestFirst = output;
                        if (attackMs == 0.09f) slowerFirst = output;
                    }
                }
            }
    std::printf("attack range: rates=48/96/192k factors=1/2/4 settings=0.01..100ms max_sample_error=%.9g first_0.01ms=%.9g first_0.09ms=%.9g\n",
                maxError, fastestFirst, slowerFirst);
    check(maxError < 1.0e-7 && slowerFirst - fastestFirst > 0.005f,
          "every advertised Digital attack follows the one-pole time constant, including 0.01..0.09 ms");
}

void testTimingChanges()
{
    MultiCompModes modes;
    modes.prepare(48000.0, 256, 1);
    MultiCompParameterState p;
    configure(p);
    // A 0 dB key is 20 dB over threshold. At 4:1 its target is -15 dB.
    // Keep the envelope running through both automation and rate changes.
    double reference = 1.0, maxError = 0.0;
    const auto cycle = [&](double rate, int factor, float attackMs, float releaseMs) {
        modes.setRate(rate, factor);
        p.digitalAttack.store(attackMs);
        p.digitalRelease.store(releaseMs);
        for (bool attacking : {true, false})
        {
            const double target = attacking ? std::pow(10.0, -15.0 / 20.0) : 1.0;
            const double seconds = (attacking ? attackMs : releaseMs) * 0.001;
            const double start = reference;
            for (int n = 1; n <= 256; ++n)
            {
                reference = target + (start - target) * std::exp(-n / (seconds * rate * factor));
                const float output = modes.process(MultiCompMode::Digital, 1.0f, 0, attacking ? 1.0f : 0.0f, p);
                const double error = std::abs(output - reference);
                maxError = std::isfinite(error) ? std::max(maxError, error) : 1.0;
            }
        }
    };
    cycle(48000.0, 1, 0.1f, 1.0f);
    cycle(48000.0, 1, 2.0f, 3.0f);
    cycle(48000.0, 4, 2.0f, 3.0f);
    cycle(96000.0, 4, 2.0f, 3.0f);
    std::printf("Digital timing changes max_sample_error=%.9g\n", maxError);
    check(maxError < 1.0e-6, "Digital attack and release follow automation, oversampling and rate changes");
}

void testAdaptiveRateChange()
{
    // Start from rest so only the rate setup differs. A short high crest
    // followed by a quieter plateau exercises both peak and RMS decay.
    const auto render = [](int initialFactor, bool adaptive) {
        MultiCompModes modes;
        modes.prepare(48000.0, 256, initialFactor);
        modes.setRate(48000.0, 4);
        MultiCompParameterState p;
        configure(p);
        p.digitalAdaptive.store(adaptive);
        p.digitalRelease.store(80.0f);
        std::vector<float> result(32000);
        for (size_t i = 0; i < result.size(); ++i)
        {
            const float key = i < 512 ? 1.0f : i < 16000 ? 0.4f : 0.0f;
            result[i] = modes.process(MultiCompMode::Digital, 1.0f, 0, key, p);
        }
        return result;
    };
    const auto fresh = render(4, true);
    const auto switched = render(1, true);
    const auto fixed = render(4, false);
    const float effect = std::abs(fresh.back() - fixed.back());
    std::printf("Digital Adaptive release fresh=%.9g switched=%.9g fixed=%.9g\n",
                fresh.back(), switched.back(), fixed.back());
    check(effect > 0.01f && fresh == switched,
          "Digital Adaptive release after an oversampling change matches fresh preparation");
}

float staticReduction(float levelDb, float threshold, float knee, float ratio)
{
    MultiCompModes modes;
    modes.prepare(48000.0, 256, 1);
    MultiCompParameterState p;
    configure(p);
    p.digitalThreshold.store(threshold);
    p.digitalKnee.store(knee);
    p.digitalRatio.store(ratio);
    const float key = std::pow(10.0f, levelDb / 20.0f);
    float output = 0.0f;
    for (int n = 0; n < 256; ++n)
        output = modes.process(MultiCompMode::Digital, 0.02f, 0, key, p);
    return -20.0f * std::log10(output / 0.02f);
}

void testSoftKnee()
{
    double maxError = 0.0;
    int points = 0;
    for (float threshold : {-40.0f, -20.0f, -6.0f})
        for (float ratio : {1.0f, 2.0f, 4.0f, 20.0f})
            for (float knee : {0.0f, 6.0f, 12.0f})
                for (float offset : {-12.0f, -6.1f, -6.0f, -5.9f, -3.1f, -3.0f, -2.9f,
                                      -1.0f, 0.0f, 1.0f, 2.9f, 3.0f, 3.1f, 5.9f, 6.0f, 6.1f, 12.0f})
                {
                    const double slope = 1.0 - 1.0 / ratio;
                    const double distance = offset + knee * 0.5;
                    const double expected = knee > 0.0f && offset > -knee * 0.5f && offset < knee * 0.5f
                        ? slope * distance * distance / (2.0 * knee)
                        : slope * std::max(0.0f, offset);
                    const float measured = staticReduction(threshold + offset, threshold, knee, ratio);
                    maxError = std::max(maxError, std::abs(measured - expected));
                    ++points;
                }
    constexpr float step = 0.05f;
    const float lower = staticReduction(-26.0f, -20.0f, 12.0f, 4.0f);
    const float upper = staticReduction(-14.0f, -20.0f, 12.0f, 4.0f);
    const float lowerLeft = (lower - staticReduction(-26.0f - step, -20.0f, 12.0f, 4.0f)) / step;
    const float lowerRight = (staticReduction(-26.0f + step, -20.0f, 12.0f, 4.0f) - lower) / step;
    const float upperLeft = (upper - staticReduction(-14.0f - step, -20.0f, 12.0f, 4.0f)) / step;
    const float upperRight = (staticReduction(-14.0f + step, -20.0f, 12.0f, 4.0f) - upper) / step;
    std::printf("soft knee: %d settled points max_GR_error_db=%.9g lower_slopes=%.9g/%.9g upper_slopes=%.9g/%.9g midpoint_GR_db=%.9g\n",
                points, maxError, lowerLeft, lowerRight, upperLeft, upperRight,
                staticReduction(-20.0f, -20.0f, 12.0f, 4.0f));
    check(maxError < 3.0e-5 && std::abs(lowerRight - lowerLeft) < 0.005f
              && std::abs(upperRight - upperLeft) < 0.005f,
          "Digital quadratic soft knee joins both outer laws smoothly and preserves hard-knee and 1:1 controls");
}

struct Render
{
    std::array<std::vector<float>, 2> output;
    int releaseAt = 0;
};

// The unequal main histories expose the original bug without changing the
// common linked key. Independent key histories are the opposite control.
Render renderAdaptive(bool adaptive, bool external, int factorSetting,
                      int linkMode, float linkPercent, int channels,
                      bool unequalMain = true, bool unequalKey = false,
                      int lifecycle = 0, bool relinkDuringRelease = false)
{
    constexpr double rate = 48000.0;
    constexpr int count = 76800, releaseAt = 28800, block = 256;
    MultiCompDSP dsp;
    dsp.setMode(static_cast<int>(MultiCompMode::Digital));
    dsp.setOversampling(factorSetting);
    dsp.setStereoLink(linkPercent);
    dsp.setParameter(Parameter::StereoLinkMode, static_cast<float>(linkMode));
    dsp.setParameter(Parameter::DigitalThreshold, -30.0f);
    dsp.setParameter(Parameter::DigitalRatio, 10.0f);
    dsp.setParameter(Parameter::DigitalKnee, 0.0f);
    dsp.setParameter(Parameter::DigitalAttack, 0.1f);
    dsp.setParameter(Parameter::DigitalRelease, 200.0f);
    dsp.setParameter(Parameter::DigitalAdaptive, adaptive ? 1.0f : 0.0f);
    dsp.setParameter(Parameter::ExternalSidechain, external ? 1.0f : 0.0f);
    dsp.setParameter(Parameter::NoiseEnable, 0.0f);
    dsp.setParameter(Parameter::AutoMakeup, 0.0f);
    dsp.prepare(rate, block);
    std::array<std::vector<float>, 2> input, key;
    Render result;
    result.releaseAt = releaseAt;
    for (int ch = 0; ch < 2; ++ch)
    {
        input[ch].resize(count);
        key[ch].resize(count);
        result.output[ch].resize(count);
        for (int n = 0; n < count; ++n)
        {
            const float main = external ? 0.05f : (n < releaseAt ? 0.2f : 0.005f);
            input[ch][n] = unequalMain && ch == 1 && n < releaseAt && n % 128 != 0 ? 0.0f : main;
            key[ch][n] = n < releaseAt && (!unequalKey || ch == 0 || n % 128 == 0) ? 0.5f : 0.0f;
            if (relinkDuringRelease && ch == 0 && n >= releaseAt + 12000)
                key[ch][n] = 0.5f;
        }
    }
    // Exercise stale adaptive/envelope/delay state before a lifecycle boundary.
    // reset and mode re-entry must give the same subsequent render as fresh.
    // Lifecycle 3 is re-entry's control: the same Multiband block and switch
    // back from an instance that ran only that first Digital block.
    if (lifecycle != 0)
    {
        const int warmup = lifecycle == 3 ? block : count;
        for (int start = 0; start < warmup; start += block)
        {
            const float* ip[] = {input[0].data() + start, input[1].data() + start};
            const float* sp[] = {key[0].data() + start, key[1].data() + start};
            float* op[] = {result.output[0].data() + start, result.output[1].data() + start};
            dsp.processBlockExternal(ip, external ? sp : nullptr, op, channels, block);
        }
        if (lifecycle == 1) dsp.reset();
        else
        {
            dsp.setMode(static_cast<int>(MultiCompMode::Multiband));
            const float* ip[] = {input[0].data(), input[1].data()};
            float* op[] = {result.output[0].data(), result.output[1].data()};
            dsp.processBlock(ip, op, channels, block);
            dsp.setMode(static_cast<int>(MultiCompMode::Digital));
        }
    }
    for (int start = 0; start < count; start += block)
    {
        if (relinkDuringRelease && start >= releaseAt && start < releaseAt + block)
            dsp.setStereoLink(100.0f);
        const float* ip[] = {input[0].data() + start, input[1].data() + start};
        const float* sp[] = {key[0].data() + start, key[1].data() + start};
        float* op[] = {result.output[0].data() + start, result.output[1].data() + start};
        dsp.processBlockExternal(ip, external ? sp : nullptr, op, channels, block);
    }
    return result;
}

double channelDifference(const Render& render)
{
    double delta = 0.0;
    for (int n = render.releaseAt + 256; n < render.releaseAt + 12000; ++n)
        delta = std::max(delta, static_cast<double>(std::abs(render.output[0][n] - render.output[1][n])));
    return delta;
}

double renderDifference(const Render& a, const Render& b, int channels = 2)
{
    double delta = 0.0;
    for (int ch = 0; ch < channels; ++ch)
        for (size_t n = 0; n < a.output[ch].size(); ++n)
            delta = std::max(delta, static_cast<double>(std::abs(a.output[ch][n] - b.output[ch][n])));
    return delta;
}

void testAdaptiveLink()
{
    double linkedError = 0.0, offError = 0.0, smallestAdaptiveEffect = 1.0;
    for (int setting : {0, 1, 2})
        for (bool external : {false, true})
        {
            const auto linked = renderAdaptive(true, external, setting, 0, 100.0f, 2);
            const auto fixed = renderAdaptive(false, external, setting, 0, 100.0f, 2);
            linkedError = std::max(linkedError, channelDifference(linked));
            offError = std::max(offError, channelDifference(fixed));
            smallestAdaptiveEffect = std::min(smallestAdaptiveEffect, renderDifference(linked, fixed));
            std::printf("adaptive link: external=%d OS_setting=%d linked_delta=%.9g fixed_delta=%.9g adaptive_effect=%.9g\n",
                        external, setting, channelDifference(linked), channelDifference(fixed), renderDifference(linked, fixed));
        }
    check(linkedError < 1.0e-8 && offError < 1.0e-8 && smallestAdaptiveEffect > 1.0e-4,
          "100% Digital stereo link has equal nontrivial gain recovery with Adaptive on/off, internal/external, OS off/2x/4x");

    // Once the key falls silent, relinking must preserve the unequal release
    // histories. A second left-only key must then drive the right channel
    // in stereo, while Dual Mono ignores the change in link amount.
    const auto unlinked = renderAdaptive(true, true, 2, 2, 0.0f, 2, false, true, 0, true);
    const auto relinked = renderAdaptive(true, true, 2, 0, 0.0f, 2, false, true, 0, true);
    double recoveryError = 0.0;
    for (int ch = 0; ch < 2; ++ch)
        for (int n = relinked.releaseAt; n < relinked.releaseAt + 12000; ++n)
            recoveryError = std::max(recoveryError, static_cast<double>(
                std::abs(unlinked.output[ch][n] - relinked.output[ch][n])));
    const float secondHit = unlinked.output[1].back() - relinked.output[1].back();
    std::printf("Digital relink: channel difference %.9g, recovery error %.9g, second hit %.9g\n",
                channelDifference(unlinked), recoveryError, secondHit);
    check(channelDifference(unlinked) > 1.0e-4 && recoveryError < 1.0e-8 && secondHit > 1.0e-3f,
          "Digital full link retains unequal detector histories during release at 4x");

    const auto independent = renderAdaptive(true, true, 0, 2, 100.0f, 2, false, true);
    const auto zeroLink = renderAdaptive(true, true, 0, 0, 0.0f, 2, false, true);
    const auto partialLink = renderAdaptive(true, true, 0, 0, 50.0f, 2, false, true);
    const auto fullyLinked = renderAdaptive(true, true, 0, 0, 100.0f, 2, false, true);
    const auto mono = renderAdaptive(true, true, 0, 0, 100.0f, 1, false, true);
    const auto ms = renderAdaptive(true, true, 0, 1, 100.0f, 2, false, true);
    const auto msZeroLink = renderAdaptive(true, true, 0, 1, 0.0f, 2, false, true);
    std::printf("adaptive neighbours: dualmono_vs_0link=%.9g mono_vs_dualmono_left=%.9g dualmono_delta=%.9g partial_delta=%.9g full_delta=%.9g MS_link_control_delta=%.9g\n",
                renderDifference(independent, zeroLink), renderDifference(mono, independent, 1),
                channelDifference(independent), channelDifference(partialLink), channelDifference(fullyLinked),
                renderDifference(ms, msZeroLink));
    // The unequal keys keep Dual Mono's channels apart, so its equalities below are not vacuous; the link amount
    // closes that gap in order, to nothing at 100 %.
    check(renderDifference(independent, zeroLink) < 1.0e-8 && renderDifference(mono, independent, 1) < 1.0e-8
              && renderDifference(ms, msZeroLink) < 1.0e-8 && channelDifference(independent) > 1.0e-3
              && channelDifference(fullyLinked) < 1.0e-8
              && channelDifference(partialLink) > channelDifference(fullyLinked)
              && channelDifference(partialLink) < channelDifference(independent),
          "Adaptive Digital: Dual Mono is 0% link, mono is Dual Mono's left, Mid-Side ignores the link amount");

    const auto fresh = renderAdaptive(true, true, 2, 0, 100.0f, 2);
    const auto reset = renderAdaptive(true, true, 2, 0, 100.0f, 2, true, false, 1);
    const auto reentry = renderAdaptive(true, true, 2, 0, 100.0f, 2, true, false, 2);
    // Re-entry's reference is an instance taken through the same switches with no stale state behind them: since
    // 2026-11-05 every mode switch is ducked, so the re-entered mode starts from rest at the switch's silence, not at
    // the block start a fresh render starts at, and only the same switch sequence lands on the same samples. Mode
    // transitions crossfade at the output, so compare the settled recovery rather than the transition itself.
    const auto reentryControl = renderAdaptive(true, true, 2, 0, 100.0f, 2, true, false, 3);
    double resetError = renderDifference(fresh, reset), reentryError = 0.0;
    for (int ch = 0; ch < 2; ++ch)
        for (size_t n = static_cast<size_t>(fresh.releaseAt); n < fresh.output[ch].size(); ++n)
            reentryError = std::max(reentryError,
                static_cast<double>(std::abs(reentryControl.output[ch][n] - reentry.output[ch][n])));
    std::printf("adaptive lifecycle: reset_delta=%.9g reentry_release_delta=%.9g fresh_release_peak=%.9g\n",
                resetError, reentryError, fresh.output[0][fresh.releaseAt + 4800]);
    check(resetError < 1.0e-8 && reentryError < 1.0e-8 && std::abs(fresh.output[0][fresh.releaseAt + 4800]) > 1.0e-3f,
          "Adaptive Digital starts from rest after reset() and after re-entry from a Multiband block");
}

// The settled level (dBFS) of a tone through DIGITAL in one layout: linked, dual mono, Mid-Side, or a mono instance.
double toneLevel(double hz, int factorSetting, int linkMode, float linkPercent, int channels, bool adaptive)
{
    constexpr double rate = 48000.0, pi = 3.14159265358979323846;
    constexpr int block = 256, count = 48000, measure = 24000;
    MultiCompDSP dsp;
    dsp.setMode(static_cast<int>(MultiCompMode::Digital));
    dsp.setOversampling(factorSetting);
    dsp.setStereoLink(linkPercent);
    dsp.setParameter(Parameter::StereoLinkMode, static_cast<float>(linkMode));
    dsp.setParameter(Parameter::DigitalThreshold, -30.0f);
    dsp.setParameter(Parameter::DigitalRatio, 4.0f);
    // ADAPTIVE RELEASE runs the per-sample loop, off the block path one detector has: both must read alike.
    dsp.setParameter(Parameter::DigitalAdaptive, adaptive ? 1.0f : 0.0f);
    dsp.prepare(rate, block);
    std::array<float, block> input{}, left{}, right{};
    const float* in[] = {input.data(), input.data()};
    float* out[] = {left.data(), right.data()};
    double power = 0.0;
    int measured = 0;
    for (int start = 0; start < count; start += block)
    {
        for (int i = 0; i < block; ++i)
            input[static_cast<size_t>(i)] = static_cast<float>(0.5 * std::sin(2.0 * pi * hz * (start + i) / rate));
        dsp.processBlock(in, out, channels, block);
        for (int i = 0; i < block; ++i)
            if (start + i >= measure)
            {
                power += static_cast<double>(left[static_cast<size_t>(i)]) * left[static_cast<size_t>(i)];
                ++measured;
            }
    }
    return 10.0 * std::log10(2.0 * power / measured);
}

// The same signal compresses alike in every layout. Interpolating a signed key through its zero crossings read high
// frequencies low wherever the link did not rectify it first: up to 2.9 dB less reduction near 18 kHz at 2X and 4X.
// (Not at 4 or 12 kHz, whose zeros fall on samples at 48 kHz: there the signed key reads right by accident.)
void testDigitalKeyIsRectifiedAlikeInEveryLayout()
{
    struct Layout { const char* name; int linkMode; float linkPercent; int channels; };
    constexpr std::array<Layout, 4> layouts{{{"unlinked", 0, 0.0f, 2}, {"dual mono", 2, 100.0f, 2},
                                             {"Mid-Side", 1, 100.0f, 2}, {"mono", 0, 100.0f, 1}}};
    double worst = 0.0;
    for (const bool adaptive : {false, true})
        for (const int factorSetting : {0, 1, 2})
            for (const double hz : {4100.0, 12100.0, 17900.0})
            {
                const double linked = toneLevel(hz, factorSetting, 0, 100.0f, 2, adaptive);
                for (const auto& layout : layouts)
                {
                    const double level = toneLevel(hz, factorSetting, layout.linkMode, layout.linkPercent,
                                                   layout.channels, adaptive);
                    const double error = std::abs(level - linked);
                    if (!(error < 0.05))
                        std::printf("  %s, %.0f Hz, factor setting %d: %+.2f dBFS, linked %+.2f\n", layout.name, hz,
                                    factorSetting, level, linked);
                    worst = std::isfinite(error) ? std::max(worst, error) : 1.0e9;
                }
            }
    std::printf("Digital layouts: worst %.3f dB off the linked pair\n", worst);
    check(worst < 0.05, "Digital compresses the same signal alike linked, unlinked, dual mono, Mid-Side and mono");
}
} // namespace

int main()
{
    testDigitalKeyIsRectifiedAlikeInEveryLayout();
    testAttackRange();
    testTimingChanges();
    testAdaptiveRateChange();
    testSoftKnee();
    testAdaptiveLink();
    std::printf("Digital regression checks: %d failures\n", failures);
    return failures == 0 ? 0 : 1;
}
