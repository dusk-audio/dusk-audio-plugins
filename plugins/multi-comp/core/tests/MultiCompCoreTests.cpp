#include "../../../shared-daf/tests/DuskTestGroups.hpp"
#include "MultiCompFetProgrammeFixtures.hpp"
#include "../MultiCompDSP.hpp"
#include "../MultiCompPresets.hpp"
#include "MultiCompOptoParityFixtures.hpp"
#include "MultiCompFetBlueFixtures.hpp"
#include "MultiCompStudioVcaFixtures.hpp"
#include "MultiCompVcaSwitchFixtures.hpp"
#include "../../../shared-daf/dsp/DuskCrossover.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <functional>
#include <limits>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

namespace duskaudio
{
struct MultiCompDSPTestAccess
{
    static void forceSeparateDetector(MultiCompDSP& dsp) noexcept { dsp.separateBandDetector = true; }
    static bool separateDetector(const MultiCompDSP& dsp) noexcept { return dsp.separateBandDetector; }

    // The switches the duck has made at its silence (MultiCompDSP::switchDuckSwitches). The output alone cannot tell
    // a ducked switch from one into a path that restarts near-silent on its own (VCA's anti-alias filters, the way
    // out of Multiband), so the switch tests count them too.
    static unsigned duckedSwitches(const MultiCompDSP& dsp) noexcept { return dsp.switchDuckSwitches; }
    static float mix(const MultiCompDSP& dsp) noexcept { return dsp.globalMixSmoother.value(); }
    static float bandEnvelope(const MultiCompDSP& dsp, int band, int channel) noexcept
    {
        return dsp.multibandEnvelopes[static_cast<size_t>(band * MultiCompDSP::kMaxChannels + channel)];
    }
    static float vcaReduction(const MultiCompDSP& dsp, int channel) noexcept
    {
        return dsp.modes.gainReduction(MultiCompMode::VCA, channel);
    }

    // The auto makeup gain the output is taking now (dB): the smoother's value, which the matcher's targets move.
    static float autoGainDb(const MultiCompDSP& dsp) noexcept
    {
        return 20.0f * std::log10(std::max(dsp.autoGainSmoother.value(), 1.0e-9f));
    }

    // The FET mode's gain (dB) straight off the mode state, not the published meter, which is smoothed and clamped.
    static float fetGainReductionDb(const MultiCompDSP& dsp, int channel) noexcept
    {
        return dsp.modes.gainReduction(MultiCompMode::FET, channel);
    }

    // A fault arising inside a stage, the output recovery's remaining trigger (no sub-ceiling input overflows a mode):
    // both of FET BLUE's channels take one sample that is not a number, which its filters keep, so its next output
    // sample is NaN. Between blocks only.
    static void faultFetBlue(MultiCompDSP& dsp) noexcept
    {
        float bad[2]{std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::quiet_NaN()};
        float past[2][MultiCompModes::kFetPast + 1]{};
        float* audio[]{&bad[0], &bad[1]};
        float* followed[]{past[0], past[1]};
        dsp.modes.reduceFetBlock(MultiCompMode::FetBlue, 2, dsp.params, 0.0f, 1, audio, nullptr, nullptr, followed);
    }

    static void setFetStartupState(
        MultiCompDSP& dsp, std::array<float, 2> peaks,
        std::array<int, 2> activeSamples,
        std::array<int, 2> silentSamples) noexcept
    {
        dsp.fetStartupInputPeak = peaks;
        dsp.fetStartupActiveSamples = activeSamples;
        dsp.fetStartupSilentSamples = silentSamples;
    }

    static bool fetStartupStateIsClear(const MultiCompDSP& dsp) noexcept
    {
        return dsp.fetStartupInputPeak == std::array<float, 2>{{0.0f, 0.0f}}
            && dsp.fetStartupActiveSamples == std::array<int, 2>{{0, 0}}
            && dsp.fetStartupSilentSamples == std::array<int, 2>{{0, 0}};
    }

    // The same trio as a readable value, so a path that is NOT a lifecycle
    // boundary can be asserted against the numbers it is supposed to hold
    // rather than against "not cleared".
    struct FetStartupState
    {
        std::array<float, 2> inputPeak;
        std::array<int, 2> activeSamples;
        std::array<int, 2> silentSamples;
    };

    static FetStartupState fetStartupState(const MultiCompDSP& dsp) noexcept
    {
        return {dsp.fetStartupInputPeak, dsp.fetStartupActiveSamples,
                dsp.fetStartupSilentSamples};
    }

    static float advanceFetStartupBlend(
        int& activeSamples, int fullCorrectionSamples,
        int correctionEndSamples) noexcept
    {
        return MultiCompDSP::advanceFetStartupBlend(
            activeSamples, fullCorrectionSamples, correctionEndSamples);
    }
};

static bool optoStageMatchesSamples(MultiCompModes& modes)
{
    int mismatches = 0;
    float peak = 0.0f;
    for (int factor : {1, 2, 4})
    {
        constexpr int frames = 67;
        modes.prepare(48000.0, frames, factor);
        OptoStageOversampler stage;
        // At 1x the key's doubler has already delayed the audio by part of the stage's latency.
        const int waited = modes.optoKeyDoubled() ? OptoKeyDoubler::kDelay : 0;
        stage.configure(factor, optoStageLatencyHost(48000.0) - waited, factor > 1);
        OptoSubsonicHighPass highPass;
        highPass.prepare(48000.0 * factor, kOptoPostHighPassHz, kOptoPostHighPassQ);
        int t = 0;
        for (int n : {1, 3, 4, 31, 32, 67, 5, 64, 37})
        {
            MultiCompModes::OptoStageFeed feeds[frames];
            float expected[frames], actual[frames];
            for (int k = 0; k < n; ++k, ++t)
            {
                auto& feed = feeds[k];
                feed.input = 0.23f * std::cos(0.21f * t);
                feed.muted = t == 42 || t == 80;
                const float shaped = stage.process(feed.muted ? 0.0f : feed.input, optocurve::OutputCurve{});
                const float filtered = highPass.process(shaped);
                expected[k] = feed.muted ? 0.0f : filtered;
                peak = std::max(peak, std::abs(expected[k]));
            }
            modes.optoStageBlock(0, feeds, n, actual);
            for (int k = 0; k < n; ++k)
                if (actual[k] != expected[k]) ++mismatches;
        }
    }
    std::printf("Opto output stage peak %.6f, %d mismatches\n", peak, mismatches);
    return peak > 0.01f && mismatches == 0;
}
}

using duskaudio::DuskCrossover;
using duskaudio::MultiCompDSP;

namespace
{
constexpr float kPi = duskaudio::kDuskPi;
constexpr int kOversamplingOffSetting = 0;
constexpr int kOversampling2xSetting = 1;
constexpr int kOversampling4xSetting = 2;

// The default run is the release gate. Assertions against measured reference
// data belong to the report-only parity run instead (--parity, the
// MultiCompParity CTest): every test in runParityTests() and every
// requireParity() below. There they all run and every failure is counted, so
// an accuracy gap against the reference is reported without blocking a build.
// Single-test switches keep every assertion fatal, as campaign scripts expect.
enum class AssertMode { Fatal, GateRun, ReportRun };
AssertMode assertMode = AssertMode::Fatal;
int reportedFailures = 0;

void require(bool condition, const char* message)
{
    if (condition) return;
    std::fprintf(stderr, "FAIL: %s\n", message);
    if (assertMode == AssertMode::ReportRun)
    {
        ++reportedFailures;
        return;
    }
    std::exit(1);
}

// A precondition a measurement helper depends on (an index inside its buffer, a
// carrier it must find): fatal in every run, including the report-only one,
// where require() records and continues and the helper would go on to read
// outside its data.
void requireStructure(bool condition, const char* message)
{
    if (condition) return;
    std::fprintf(stderr, "FAIL: %s\n", message);
    std::exit(1);
}

// A reference-accuracy assertion inside a test that also checks mechanism:
// reported, not enforced, in the gate run.
void requireParity(bool condition, const char* message)
{
    if (assertMode == AssertMode::GateRun)
    {
        if (!condition) std::fprintf(stderr, "PARITY (report-only, see --parity): %s\n", message);
        return;
    }
    require(condition, message);
}

float rms(const std::vector<float>& x, size_t start = 0)
{
    double sum = 0.0;
    for (size_t i = start; i < x.size(); ++i) sum += static_cast<double>(x[i]) * x[i];
    return static_cast<float>(std::sqrt(sum / std::max<size_t>(1, x.size() - start)));
}

float renderSine(duskaudio::MultiCompMode mode, float amplitude, double sr = 48000.0)
{
    MultiCompDSP dsp;
    dsp.prepare(sr, 256);
    dsp.setOversampling(0);
    dsp.setMode(static_cast<int>(mode));
    dsp.setMix(100.0f);
    dsp.setParameter(MultiCompDSP::Parameter::SidechainHP, 0.0f);
    dsp.setParameter(MultiCompDSP::Parameter::FetInput, 20.0f);
    dsp.setParameter(MultiCompDSP::Parameter::OptoPeakReduction, 75.0f);
    dsp.setParameter(MultiCompDSP::Parameter::VcaThreshold, -20.0f);
    dsp.setParameter(MultiCompDSP::Parameter::BusThreshold, -25.0f);
    dsp.setParameter(MultiCompDSP::Parameter::StudioVcaThreshold, -20.0f);
    dsp.setParameter(MultiCompDSP::Parameter::DigitalThreshold, -20.0f);
    for (int block = 0; block < 100; ++block)
    {
        std::vector<float> in(256), out(256);
        for (int i = 0; i < 256; ++i) in[static_cast<size_t>(i)] = amplitude * std::sin(2.0f * kPi * 1000.0f * static_cast<float>(block * 256 + i) / static_cast<float>(sr));
        const float* inputs[] = {in.data()}; float* outputs[] = {out.data()};
        dsp.processBlock(inputs, outputs, 1, 256);
        if (block == 99) return rms(out);
    }
    return 0.0f;
}

struct OptoStaticRender
{
    float rms = 0.0f;
    float meter = 0.0f;
};

struct OptoOutputRender
{
    float inputRms = 0.0f;
    float outputRms = 0.0f;
    float outputPeak = 0.0f;
    // Peak over the render's last 8192 samples; equals outputPeak at 0.5 s.
    float finalPeak = 0.0f;
};

// Float computes the tone's phase in float, which drifts as n grows. Exact
// uses that 1 kHz repeats every 48 samples at 48 kHz: the index is reduced
// mod 48 and the phase computed in double, so a long tone does not drift.
enum class OptoTonePhase { Float, Exact };

// RMS and outputPeak are read over samples [15808, 24000), the last 8192 of
// a 0.5 s render; a longer render reads that same window and adds finalPeak.
OptoOutputRender renderOptoOutput(float inputDbfs, float gainKnob,
                                  int distortion = 0, float drive = 50.0f,
                                  int renderSamples = 24000,
                                  OptoTonePhase tonePhase = OptoTonePhase::Float)
{
    constexpr int kWindowEnd = 24000;
    constexpr int kMeasureSamples = 8192;
    constexpr int kBlockSize = 256;
    constexpr double pi = 3.14159265358979323846;
    MultiCompDSP dsp;
    dsp.setMode(static_cast<int>(duskaudio::MultiCompMode::Opto));
    dsp.setMix(100.0f);
    dsp.setParameter(MultiCompDSP::Parameter::SidechainHP, 0.0f);
    dsp.setParameter(MultiCompDSP::Parameter::TruePeakEnable, 0.0f);
    dsp.setParameter(MultiCompDSP::Parameter::AutoMakeup, 0.0f);
    dsp.setParameter(MultiCompDSP::Parameter::Distortion, static_cast<float>(distortion));
    dsp.setParameter(MultiCompDSP::Parameter::DistortionAmount, drive);
    dsp.setParameter(MultiCompDSP::Parameter::GlobalLookahead, 0.0f);
    dsp.setParameter(MultiCompDSP::Parameter::NoiseEnable, 0.0f);
    dsp.setParameter(MultiCompDSP::Parameter::OptoPeakReduction, 0.0f);
    dsp.setParameter(MultiCompDSP::Parameter::OptoGain, gainKnob);
    dsp.setParameter(MultiCompDSP::Parameter::OptoLimit, 0.0f);
    dsp.prepare(48000.0, kBlockSize);

    const float amplitude = duskaudio::decibelsToGain(inputDbfs);
    double inputPower = 0.0;
    double outputPower = 0.0;
    float outputPeak = 0.0f;
    float finalPeak = 0.0f;
    std::array<float, kBlockSize> input{};
    std::array<float, kBlockSize> output{};
    for (int blockStart = 0; blockStart < renderSamples; blockStart += kBlockSize)
    {
        const int count = std::min(kBlockSize, renderSamples - blockStart);
        for (int i = 0; i < count; ++i)
        {
            const int n = blockStart + i;
            input[static_cast<size_t>(i)] = tonePhase == OptoTonePhase::Exact
                ? static_cast<float>(static_cast<double>(amplitude) * std::sin(
                    2.0 * pi * static_cast<double>(n % 48) / 48.0))
                : amplitude * std::sin(
                    2.0f * kPi * 1000.0f * static_cast<float>(n) / 48000.0f);
        }
        const float* inputs[] = {input.data()};
        float* outputs[] = {output.data()};
        dsp.processBlock(inputs, outputs, 1, count);
        for (int i = 0; i < count; ++i)
        {
            const int sample = blockStart + i;
            const float out = output[static_cast<size_t>(i)];
            if (sample >= renderSamples - kMeasureSamples)
                finalPeak = std::max(finalPeak, std::abs(out));
            if (sample < kWindowEnd - kMeasureSamples || sample >= kWindowEnd) continue;
            const float in = input[static_cast<size_t>(i)];
            inputPower += static_cast<double>(in) * in;
            outputPower += static_cast<double>(out) * out;
            outputPeak = std::max(outputPeak, std::abs(out));
        }
    }
    return {
        static_cast<float>(std::sqrt(inputPower / kMeasureSamples)),
        static_cast<float>(std::sqrt(outputPower / kMeasureSamples)),
        outputPeak,
        finalPeak
    };
}

void testOptoMeasuredGainTaper()
{
    struct TaperPoint { float knob; float gainDb; bool silent; };
    constexpr std::array<TaperPoint, 16> points{{
        {0.0f, 0.0f, true}, {5.0f, 0.0f, true},
        // Native Gain + HF shelf promotion: knob 10 at 1 kHz -21.951 -> -21.938238 dB.
        {10.0f, -21.938238f, false}, {15.0f, -8.777f, false},
        {20.0f, -3.017f, false}, {23.75f, 0.214f, false},
        {30.0f, 4.191f, false}, {35.0f, 7.823f, false},
        {40.0f, 10.615f, false}, {50.0f, 14.501f, false},
        {60.0f, 18.813f, false}, {70.0f, 26.646f, false},
        {80.0f, 33.269f, false}, {90.0f, 37.271f, false},
        {95.0f, 37.702f, false}, {100.0f, 37.702f, false}
    }};
    bool allMatch = true;
    float worstErrorDb = 0.0f;
    for (const auto& point : points)
    {
        const auto measured = renderOptoOutput(-60.0f, point.knob);
        if (point.silent)
        {
            std::printf("opto gain taper: knob %.4f reference silent measured RMS %.9g\n",
                        point.knob * 0.01f, measured.outputRms);
            allMatch = allMatch && measured.outputRms == 0.0f;
            continue;
        }
        const float measuredGainDb = duskaudio::gainToDecibels(
            measured.outputRms / measured.inputRms);
        const float errorDb = measuredGainDb - point.gainDb;
        worstErrorDb = std::max(worstErrorDb, std::abs(errorDb));
        std::printf("opto gain taper: knob %.4f reference %+.3f dB measured %+.6f dB error %+.6f dB\n",
                    point.knob * 0.01f, point.gainDb, measuredGainDb, errorDb);
    }
    std::printf("opto gain taper summary: worst error %.6f dB\n", worstErrorDb);
    require(allMatch && worstErrorDb < 0.01f,
            "Opto Gain reproduces all sixteen measured taper positions");
}

void testOptoMeasuredOutputCeiling()
{
    // The peak clause's +4.741 dBFS is native's STEADY-STATE peak. Native's
    // ~1 Hz output high-pass is still settling the curve's DC at 0.5 s (C4.1
    // render: +4.966 dBFS over samples 15808-24000, +4.741 settled, within
    // 2e-4 dB from 2.5 s on), so the tones run 4 s and the peak is read over
    // their last 8192 samples. The shortfall clause keeps its 0.5 s window.
    // The tones are phase-exact: by 4 s a float phase is off by up to 3.2e-3
    // rad, which lifted the peak read (native +0.030 dB, ours up to +0.044).
    constexpr int kRenderSamples = 4 * 48000;
    constexpr std::array<float, 7> knobs{{40.0f, 50.0f, 60.0f, 70.0f,
                                          80.0f, 90.0f, 100.0f}};
    constexpr std::array<float, 7> taperDb{{10.615f, 14.501f, 18.813f,
                                            26.646f, 33.269f, 37.271f, 37.702f}};
    constexpr std::array<std::array<float, 7>, 2> referenceShortfallDb{{
        {{0.0f, 0.01f, 0.01f, -0.18f, -3.68f, -6.90f, -7.27f}},
        {{0.0f, -0.16f, -1.94f, -8.10f, -14.27f, -18.15f, -18.57f}}
    }};
    constexpr std::array<float, 2> inputDbfs{{-24.0f, -12.0f}};

    float worstErrorDb = 0.0f;
    float maximumDrivePeakDbfs = 0.0f;
    for (size_t inputRow = 0; inputRow < inputDbfs.size(); ++inputRow)
    {
        for (size_t point = 0; point < knobs.size(); ++point)
        {
            const auto measured = renderOptoOutput(inputDbfs[inputRow], knobs[point],
                                                   0, 50.0f, kRenderSamples,
                                                   OptoTonePhase::Exact);
            const float measuredGainDb = duskaudio::gainToDecibels(
                measured.outputRms / measured.inputRms);
            const float shortfallDb = measuredGainDb - taperDb[point];
            const float errorDb = shortfallDb - referenceShortfallDb[inputRow][point];
            worstErrorDb = std::max(worstErrorDb, std::abs(errorDb));
            std::printf("opto output ceiling: input %.0f dBFS knob %.2f reference %+.2f dB measured %+.6f dB error %+.6f dB\n",
                        inputDbfs[inputRow], knobs[point] * 0.01f,
                        referenceShortfallDb[inputRow][point], shortfallDb, errorDb);
            if (inputRow + 1 == inputDbfs.size() && point + 1 == knobs.size())
                maximumDrivePeakDbfs = duskaudio::gainToDecibels(measured.finalPeak);
        }
    }
    std::printf("opto output ceiling summary: worst shortfall error %.6f dB; maximum-drive peak %+.6f dBFS\n",
                worstErrorDb, maximumDrivePeakDbfs);
    require(worstErrorDb < 0.30f && std::abs(maximumDrivePeakDbfs - 4.741f) < 0.15f,
            "Opto output stage matches both measured shortfall curves and the observed peak plateau");
}

void testOptoDriveApplicability()
{
    const auto offAtZero = renderOptoOutput(-6.0f, duskaudio::kOptoGainUnityKnob, 0, 0.0f);
    const auto offAtHalf = renderOptoOutput(-6.0f, duskaudio::kOptoGainUnityKnob, 0, 50.0f);
    const auto softAtZero = renderOptoOutput(-6.0f, duskaudio::kOptoGainUnityKnob, 1, 0.0f);
    const auto softAtHalf = renderOptoOutput(-6.0f, duskaudio::kOptoGainUnityKnob, 1, 50.0f);
    const float offDelta = offAtHalf.outputRms - offAtZero.outputRms;
    const float softDeltaDb = duskaudio::gainToDecibels(
        softAtHalf.outputRms / softAtZero.outputRms);
    std::printf("opto Drive applicability: Distortion Off RMS delta %.9g; Soft Drive 0->0.5 delta %+.6f dB\n",
                offDelta, softDeltaDb);
    require(offDelta == 0.0f && std::abs(softDeltaDb) > 0.10f,
            "Opto Drive is inert only when Distortion is Off and controls a selected distortion");
}

OptoStaticRender renderOptoStatic(float inputDbfs, float peakReduction, bool limit,
                                  float frequencyHz = 997.0f,
                                  float gainKnob = duskaudio::optoGainDbToKnob(0.0f),
                                  double sampleRate = 48000.0)
{
    const int kSamples = static_cast<int>(std::lround(0.5 * sampleRate));
    const int kMeasureSamples = static_cast<int>(
        std::lround((4096.0 / 48000.0) * sampleRate));
    constexpr int kBlockSize = 256;
    MultiCompDSP dsp;
    dsp.setMode(static_cast<int>(duskaudio::MultiCompMode::Opto));
    dsp.setMix(100.0f);
    dsp.setParameter(MultiCompDSP::Parameter::SidechainHP, 0.0f);
    dsp.setParameter(MultiCompDSP::Parameter::TruePeakEnable, 0.0f);
    dsp.setParameter(MultiCompDSP::Parameter::AutoMakeup, 0.0f);
    dsp.setParameter(MultiCompDSP::Parameter::Distortion, 0.0f);
    dsp.setParameter(MultiCompDSP::Parameter::GlobalLookahead, 0.0f);
    dsp.setParameter(MultiCompDSP::Parameter::NoiseEnable, 0.0f);
    dsp.setParameter(MultiCompDSP::Parameter::OptoPeakReduction, peakReduction);
    dsp.setParameter(MultiCompDSP::Parameter::OptoGain, gainKnob);
    dsp.setParameter(MultiCompDSP::Parameter::OptoLimit, limit ? 1.0f : 0.0f);
    dsp.prepare(sampleRate, kBlockSize);
    const float amplitude = duskaudio::decibelsToGain(inputDbfs);
    double sum = 0.0;
    std::array<float, kBlockSize> input{};
    std::array<float, kBlockSize> output{};
    for (int blockStart = 0; blockStart < kSamples; blockStart += kBlockSize)
    {
        const int count = std::min(kBlockSize, kSamples - blockStart);
        for (int i = 0; i < count; ++i)
            input[static_cast<size_t>(i)] = amplitude * std::sin(
                2.0f * kPi * frequencyHz * static_cast<float>(blockStart + i)
                / static_cast<float>(sampleRate));
        const float* inputs[] = {input.data()};
        float* outputs[] = {output.data()};
        dsp.processBlock(inputs, outputs, 1, count);
        for (int i = 0; i < count; ++i)
            if (blockStart + i >= kSamples - kMeasureSamples)
                sum += static_cast<double>(output[static_cast<size_t>(i)])
                    * output[static_cast<size_t>(i)];
    }
    return {static_cast<float>(std::sqrt(sum / kMeasureSamples)), dsp.getGainReduction()};
}

float renderOptoStaticRms(float inputDbfs, float peakReduction, bool limit)
{
    return renderOptoStatic(inputDbfs, peakReduction, limit).rms;
}

float renderOptoStaticMeter(float inputDbfs, float peakReduction, bool limit)
{
    return renderOptoStatic(inputDbfs, peakReduction, limit).meter;
}

float measureOptoStaticGr(float inputDbfs, float peakReduction, bool limit,
                          float frequencyHz = 997.0f,
                          float gainKnob = duskaudio::optoGainDbToKnob(0.0f),
                          double sampleRate = 48000.0)
{
    // Reference definition: output(PR=0) minus output(PR=x), at identical
    // input level and Gain.  Input-minus-output is intentionally never used.
    const float baseline = renderOptoStatic(
        inputDbfs, 0.0f, limit, frequencyHz, gainKnob, sampleRate).rms;
    const float reduced = renderOptoStatic(
        inputDbfs, peakReduction, limit, frequencyHz, gainKnob, sampleRate).rms;
    require(baseline > 1.0e-7f && reduced > 1.0e-9f,
            "Opto static-law comparison produces measurable output");
    return duskaudio::gainToDecibels(baseline) - duskaudio::gainToDecibels(reduced);
}

void testOptoMeterMatchesOutputReduction()
{
    constexpr std::array<float, 3> levels{{-40.0f, -24.0f, -12.0f}};
    for (const float level : levels)
    {
        const float baseline = renderOptoStaticRms(level, 0.0f, false);
        const float reduced = renderOptoStaticRms(level, 100.0f, false);
        const float outputReduction = duskaudio::gainToDecibels(baseline)
            - duskaudio::gainToDecibels(reduced);
        const float meter = renderOptoStaticMeter(level, 100.0f, false);
        const float discrepancy = meter + outputReduction;
        std::printf("opto meter: level %.1f dB output_reduction %.6f dB meter %.6f dB discrepancy %.6f dB\n",
                    level, outputReduction, meter, discrepancy);
        require(std::abs(discrepancy) < 0.05f,
                "Opto gain-reduction meter agrees with measured output reduction");
    }
}

void testOptoPluginLevelReferencePoints()
{
    constexpr std::array<float, 4> levels{{-40.0f, -30.0f, -18.0f, -4.0f}};
    // 2026-10-14 fixture gate (patch 55b): stale constants re-read at this test's 0.5 s render (old: the settled reference).
    constexpr std::array<float, 4> reference{{4.142f, 12.176f, 22.000f, 32.121f}};
    for (size_t i = 0; i < levels.size(); ++i)
    {
        const float measured = measureOptoStaticGr(levels[i], 100.0f, false);
        const float delta = measured - reference[i];
        std::printf("opto processBlock reference: level %.1f dB reference %.3f dB measured %.6f dB delta %+.6f dB\n",
                    levels[i], reference[i], measured, delta);
        require(std::abs(delta) < 0.50f,
                "Opto processBlock output reduction matches the measured reference");
    }
}

void testOptoDetectorFrequencyWeighting()
{
    // Detector weighting is normalised at 1 kHz, so its shape score removes a
    // uniform operating-point offset. Absolute mean and 1 kHz anchors below
    // keep that removal from hiding a real detector-level regression; the
    // static-law and broadband gates independently own level accuracy.
    constexpr std::array<float, 31> frequencies{{
        20.0f, 25.178508f, 31.697864f, 39.905247f, 50.237728f,
        63.245552f, 79.621437f, 100.237450f, 126.191467f, 158.865646f,
        200.0f, 251.785080f, 316.978638f, 399.052460f, 502.377289f,
        632.455505f, 796.214355f, 1002.374451f, 1261.914673f, 1588.656494f,
        2000.0f, 2517.850830f, 3169.786377f, 3990.524658f, 5023.772949f,
        6324.555176f, 7962.143555f, 10023.745117f, 12619.146484f,
        15886.564453f, 20000.0f
    }};
    // 2026-10-14 fixture gate (patch 55b): stale constants re-read at this test's 0.5 s render (old: the settled reference).
    constexpr std::array<float, 31> referenceGr{{
        10.768305f, 10.747162f, 10.814213f, 10.920433f, 11.063026f,
        11.202740f, 11.346340f, 11.456741f, 11.443399f, 11.248468f,
        10.845142f, 10.262306f, 9.583641f, 8.917500f, 8.353031f,
        7.942434f, 7.697958f, 7.604828f, 7.632761f, 7.747688f,
        7.913794f, 8.093285f, 8.248270f, 8.344736f, 8.348658f,
        8.181210f, 7.697989f, 7.271481f, 7.301352f, 7.463602f,
        7.621662f
    }};

    std::array<float, frequencies.size()> deltas{};
    float meanDelta = 0.0f;
    for (size_t i = 0; i < frequencies.size(); ++i)
    {
        const float measured = measureOptoStaticGr(-24.0f, 70.0f, false, frequencies[i]);
        const float delta = measured - referenceGr[i];
        deltas[i] = delta;
        meanDelta += delta;
        std::printf("opto detector weighting: %.3f Hz reference %.6f dB measured %.6f dB delta %+.6f dB\n",
                    frequencies[i], referenceGr[i], measured, delta);
    }
    meanDelta /= static_cast<float>(deltas.size());
    float shapeSquaredError = 0.0f;
    for (const float delta : deltas)
        shapeSquaredError += (delta - meanDelta) * (delta - meanDelta);
    const float shapeRms = std::sqrt(shapeSquaredError / static_cast<float>(deltas.size()));
    constexpr size_t kOneKhzRow = 17;
    const float oneKhzDelta = deltas[kOneKhzRow];
    std::printf("opto detector weighting summary: mean offset %+.6f dB "
                "1 kHz offset %+.6f dB shape RMS %.6f dB\n",
                meanDelta, oneKhzDelta, shapeRms);
    require(std::abs(meanDelta) < 0.30f && std::abs(oneKhzDelta) < 0.25f,
            "Opto detector weighting keeps its absolute operating-point anchor");
    require(shapeRms < 0.12f,
            "Opto detector weighting shape survives after removing broadband offset");
}

void testOptoSubBassFloorContinuity()
{
    constexpr std::array<float, 6> frequencies{{
        32.0f, 33.0f, 33.4f, 33.5f, 34.0f, 35.0f}};
    float previous = 0.0f;
    float worstAdjacentDelta = 0.0f;
    for (size_t i = 0; i < frequencies.size(); ++i)
    {
        const float reduction = measureOptoStaticGr(
            -38.0f, 100.0f, false, frequencies[i]);
        if (i > 0)
            worstAdjacentDelta = std::max(
                worstAdjacentDelta, std::abs(reduction - previous));
        previous = reduction;
        std::printf("opto sub-bass floor: %.1f Hz %.6f dB GR\n",
                    frequencies[i], reduction);
    }
    std::printf("opto sub-bass floor: worst adjacent delta %.6f dB\n",
                worstAdjacentDelta);
    require(worstAdjacentDelta < 0.10f,
            "Opto sustained sub-bass response is continuous across the floor hold boundary");
}

void testOptoInactivePeakReduction()
{
    for (const bool limit : {false, true})
    for (const float peakReduction : {0.0f, 10.0f})
    {
        const float gr = measureOptoStaticGr(0.0f, peakReduction, limit);
        std::printf("opto inactive: limit=%d PR=%.1f GR=%.6f dB\n",
                    limit ? 1 : 0, peakReduction * 0.01f, gr);
        require(std::abs(gr) < 1.0e-6f, "Opto PR 0.0 and 0.1 never compress");
    }
}

void testOptoMeasuredOnsets()
{
    constexpr std::array<float, 12> peakReductions{{17, 19, 20, 22.5f, 30, 40, 50, 60, 70, 80, 90, 100}};
    // 2026-10-14 fixture gate (patch 55b): stale constants re-read at this test's 0.5 s render (old: the settled reference).
    // PR17, PR19 and PR22.5 are independent LA-2A captures held out of the low-taper fit.
    constexpr std::array<float, peakReductions.size()> compressOnsets{{
        -1.2589f, -2.9289f, -3.6686f, -5.6591f, -10.3813f, -16.5440f, -21.0063f, -25.3599f,
        -33.4137f, -39.7785f, -43.9102f, -44.9450f}};
    constexpr std::array<float, peakReductions.size()> limitOnsets{{
        -1.4594f, -3.1458f, -3.8990f, -5.9036f, -10.6432f, -16.7974f, -21.2592f, -25.6219f,
        -33.6797f, -40.0406f, -44.1802f, -45.2174f}};
    for (const bool limit : {false, true})
    {
        const auto& expected = limit ? limitOnsets : compressOnsets;
        for (size_t row = 0; row < peakReductions.size(); ++row)
        {
            float lo = expected[row] - 1.0f;
            float hi = expected[row] + 1.0f;
            const float lowGr = measureOptoStaticGr(lo, peakReductions[row], limit);
            const float highGr = measureOptoStaticGr(hi, peakReductions[row], limit);
            std::printf("opto onset bracket: limit=%d PR=%.3f lowGR=%.4f highGR=%.4f dB\n",
                        limit ? 1 : 0, peakReductions[row] * 0.01f, lowGr, highGr);
            require(lowGr < 1.0f && highGr > 1.0f, "Opto measured 1 dB onset is bracketed");
            for (int iteration = 0; iteration < 7; ++iteration)
            {
                const float mid = 0.5f * (lo + hi);
                if (measureOptoStaticGr(mid, peakReductions[row], limit) < 1.0f) lo = mid;
                else hi = mid;
            }
            const float measured = 0.5f * (lo + hi);
            const float delta = measured - expected[row];
            std::printf("opto onset: limit=%d PR=%.3f target=%.4f measured=%.4f delta=%+.4f dB\n",
                        limit ? 1 : 0, peakReductions[row] * 0.01f,
                        expected[row], measured, delta);
            require(std::abs(delta) < 0.14f, "Opto 1 dB onset matches measured reference");
        }
    }
}

void testOptoThresholdOnlyCurveCollapse()
{
    // At a common overshoot, Peak Reduction may move only the threshold: it
    // must not alter the sidechain curve.  This is the corrected meaning of
    // the ratio being consistent across Peak Reduction settings.
    constexpr float kOvershoot = 8.0f;
    // 2026-10-14 fixture gate (patch 55b): the reference reads a different common-overshoot GR at each Peak Reduction
    // under this test's 0.5 s render and stimuli, so each row has its own fresh constant (the old shared 6.1696).
    constexpr std::array<float, 3> kExpectedGr{{5.9449f, 6.0384f, 6.0034f}};
    constexpr std::array<float, 3> peakReductions{{40.0f, 70.0f, 100.0f}};
    constexpr std::array<float, 3> compressThresholds{{-17.0206f, -33.8121f, -45.4059f}};
    constexpr float compressOffset = (1.0f - 0.9207f) / ((1.9474f - 0.9207f) * 0.5f);
    std::array<float, 3> measured{};
    for (size_t row = 0; row < measured.size(); ++row)
    {
        measured[row] = measureOptoStaticGr(compressThresholds[row] - compressOffset + kOvershoot,
                                            peakReductions[row], false);
        std::printf("opto curve collapse: PR=%.1f overshoot=%.1f target=%.4f measured=%.4f dB\n",
                    peakReductions[row] * 0.01f, kOvershoot, kExpectedGr[row], measured[row]);
        require(std::abs(measured[row] - kExpectedGr[row]) < 0.05f,
                "Opto Compress common-overshoot GR matches measured curve");
    }
    const auto spread = std::minmax_element(measured.begin(), measured.end());
    // 2026-10-14 fixture gate (patch 55b): the reference itself spreads these three rows by 0.093560 dB (its replayed
    // output read by this test's own arithmetic: 5.944860 / 6.038420 / 6.003395 dB); the plugin matches that spread.
    constexpr float kReferenceSpreadDb = 0.093560f;
    require(std::abs((*spread.second - *spread.first) - kReferenceSpreadDb) < 0.01f,
            "Opto Peak Reduction spreads the common-overshoot GR as the reference does");

    // The corrected curve is intentionally not a fixed-ratio straight line.
    const float kneeGr = measureOptoStaticGr(-45.4059f - compressOffset + 4.0f, 100.0f, false);
    const float middleGr = measureOptoStaticGr(-45.4059f - compressOffset + 16.0f, 100.0f, false);
    const float highGr = measureOptoStaticGr(-45.4059f - compressOffset + 40.0f, 100.0f, false);
    std::printf("opto curved ratio: overshoot 4/16/40 measured GR %.4f / %.4f / %.4f dB\n",
                kneeGr, middleGr, highGr);
    // 2026-10-14 fixture gate (patch 55b): stale constants re-read at this test's 0.5 s render (old: the settled reference).
    require(std::abs(kneeGr - 3.0273f) < 0.10f
                && std::abs(middleGr - 12.5404f) < 0.10f
                && std::abs(highGr - 31.0678f) < 0.10f,
            "Opto Compress follows the measured non-constant-ratio arc");
}

void testOptoLimitTopBrickWall()
{
    constexpr float compressOffset = (1.0f - 0.9207f) / ((1.9474f - 0.9207f) * 0.5f);
    constexpr float limitOffset = (1.0f - 0.9379f) / ((1.9978f - 0.9379f) * 0.5f);
    constexpr float kOvershoot = 40.0f;
    const float compress = measureOptoStaticGr(-45.4059f - compressOffset + kOvershoot, 100.0f, false);
    const float limit = measureOptoStaticGr(-45.6471f - limitOffset + kOvershoot, 100.0f, true);
    std::printf("opto top law: overshoot %.1f Compress %.4f dB Limit %.4f dB separation %.4f dB\n",
                kOvershoot, compress, limit, limit - compress);
    require(std::abs(limit - 38.950854526f) < 0.10f,
            "Opto Limit reaches the measured near-brick-wall GR at high overshoot");
    // 2026-10-14 fixture gate (patch 55b): stale constants re-read at this test's 0.5 s render (old: the settled reference).
    require(std::abs((limit - compress) - 7.8830f) < 0.10f,
            "Opto Limit diverges from Compress by the measured amount at high overshoot");
}

void testOptoOverloadCompression()
{
    // Fresh licensed reference-AU renders captured 2026-08-21 at 48 kHz,
    // Compress, PR=0.7, Gain=0.321868896. Each reduction is the same-Gain
    // PR=0 control output minus the active output, so ceiling gain cancels.
    struct Row { float inputDbfs, referenceReduction; };
    constexpr std::array<Row, 2> rows{{
        {6.0f, 25.391453f},
        {12.0f, 24.107744f}
    }};
    float squaredError = 0.0f;
    float worstError = 0.0f;
    for (const auto& row : rows)
    {
        const float measured = measureOptoStaticGr(
            row.inputDbfs, 70.0f, false, 1000.0f, 32.1868896f);
        const float delta = measured - row.referenceReduction;
        std::printf("opto overload: input %+.1f dBFS reference %.6f dB "
                    "measured %.6f dB delta %+.6f dB\n",
                    row.inputDbfs, row.referenceReduction, measured, delta);
        squaredError += delta * delta;
        worstError = std::max(worstError, std::abs(delta));
    }
    const float rmsError = std::sqrt(squaredError / rows.size());
    std::printf("opto overload summary: RMS %.6f dB worst %.6f dB\n",
                rmsError, worstError);
    require(rmsError < 0.50f && worstError < 0.70f,
            "Opto Compress matches measured +6/+12 dBFS overload reduction");
}

void testOptoOverloadOrderingAndMonotonicity()
{
    constexpr std::array<float, 22> levelsDbfs{{
        -3.0f, -2.0f, -1.0f, 0.0f, 1.0f, 2.0f, 3.0f, 4.0f,
        5.0f, 6.0f, 7.0f, 8.0f, 9.0f, 10.0f, 11.0f, 12.0f,
        13.0f, 14.0f, 15.0f, 16.0f, 17.0f, 18.0f
    }};
    float previousCompressOutputDb = 0.0f;
    float worstCompressOverLimit = 0.0f;
    float worstOutputDrop = 0.0f;
    for (size_t row = 0; row < levelsDbfs.size(); ++row)
    {
        const float baselineOutputDb = duskaudio::gainToDecibels(
            renderOptoStatic(levelsDbfs[row], 0.0f, false,
                             1000.0f, 32.1868896f).rms);
        const float compressOutputDb = duskaudio::gainToDecibels(
            renderOptoStatic(levelsDbfs[row], 100.0f, false,
                             1000.0f, 32.1868896f).rms);
        const float limitOutputDb = duskaudio::gainToDecibels(
            renderOptoStatic(levelsDbfs[row], 100.0f, true,
                             1000.0f, 32.1868896f).rms);
        const float compress = baselineOutputDb - compressOutputDb;
        const float limit = baselineOutputDb - limitOutputDb;
        worstCompressOverLimit = std::max(
            worstCompressOverLimit, compress - limit);
        if (row > 0)
            worstOutputDrop = std::max(
                worstOutputDrop, previousCompressOutputDb - compressOutputDb);
        previousCompressOutputDb = compressOutputDb;
        std::printf("opto overload invariant: input %+.1f dBFS Compress %.6f dB "
                    "Limit %.6f dB separation %+.6f dB active output %.6f dBFS\n",
                    levelsDbfs[row], compress, limit, limit - compress,
                    compressOutputDb);
    }
    std::printf("opto overload invariant summary: Compress-over-Limit %.6f dB; "
                "worst active-output drop %.6f dB\n",
                worstCompressOverLimit, worstOutputDrop);
    require(worstCompressOverLimit < 0.05f,
            "Opto Limit remains at least as strong as Compress above the measured range");
    require(worstOutputDrop < 0.01f,
            "Opto Compress overload output remains monotonic with rising input");
}

void testOptoSampleRateParity()
{
    struct Row { double sampleRate; float referenceReduction; };
    // 2026-10-14 fixture gate (patch 55b): stale constants re-read at this test's 0.5 s render (old: the settled reference).
    constexpr std::array<Row, 2> rows{{
        {44100.0, 7.607395f},
        {96000.0, 7.606611f}
    }};
    std::array<float, rows.size()> deltas{};
    for (size_t row = 0; row < rows.size(); ++row)
    {
        const float measured = measureOptoStaticGr(
            -24.0f, 70.0f, false, 1000.0f, 32.1868896f,
            rows[row].sampleRate);
        deltas[row] = measured - rows[row].referenceReduction;
        std::printf("opto sample rate: %.1f kHz reference %.6f dB measured "
                    "%.6f dB delta %+.6f dB\n",
                    rows[row].sampleRate / 1000.0,
                    rows[row].referenceReduction, measured, deltas[row]);
        requireParity(std::abs(deltas[row]) < 0.30f,
                "Opto static reduction matches the reference across sample rates");
    }
    const float residualSpread = std::abs(deltas[1] - deltas[0]);
    std::printf("opto sample rate summary: residual spread %.6f dB\n",
                residualSpread);
    require(residualSpread < 0.01f,
            "Opto reference residual is invariant from 44.1 to 96 kHz");
}

void prepareOptoDynamicsDsp(MultiCompDSP& dsp, float peakReduction,
                            int oversamplingSetting = kOversampling2xSetting)
{
    dsp.setMode(static_cast<int>(duskaudio::MultiCompMode::Opto));
    dsp.setMix(100.0f);
    dsp.setParameter(MultiCompDSP::Parameter::SidechainHP, 0.0f);
    dsp.setParameter(MultiCompDSP::Parameter::TruePeakEnable, 0.0f);
    dsp.setParameter(MultiCompDSP::Parameter::AutoMakeup, 0.0f);
    dsp.setParameter(MultiCompDSP::Parameter::Distortion, 0.0f);
    dsp.setParameter(MultiCompDSP::Parameter::GlobalLookahead, 0.0f);
    dsp.setParameter(MultiCompDSP::Parameter::NoiseEnable, 0.0f);
    dsp.setParameter(MultiCompDSP::Parameter::OptoPeakReduction, peakReduction);
    dsp.setParameter(MultiCompDSP::Parameter::OptoGain, duskaudio::optoGainDbToKnob(0.0f));
    dsp.setParameter(MultiCompDSP::Parameter::OptoLimit, 0.0f);
    dsp.setOversampling(oversamplingSetting);
    dsp.prepare(48000.0, 256);
}

// PEAK REDUCTION starts to act without a step: a hot low tone, where the cell reduces most, with the knob moved by a
// quarter at a time from where the reference leaves the signal alone.
void testOptoPeakReductionHasNoStep()
{
    static constexpr int block = 256, read = 38400, count = 48000;
    constexpr double hz = 100.0;
    const auto level = [&](float peakReduction) {
        MultiCompDSP dsp;
        prepareOptoDynamicsDsp(dsp, peakReduction);
        double power = 0.0;
        for (int pos = 0; pos < count; pos += block)
        {
            float input[block], output[block];
            for (int i = 0; i < block; ++i)
                input[i] = static_cast<float>(std::sin(2.0 * kPi * hz * (pos + i) / 48000.0));
            const float* in[]{input};
            float* out[]{output};
            dsp.processBlock(in, out, 1, block);
            for (int i = 0; i < block; ++i)
                if (pos + i >= read) power += static_cast<double>(output[i]) * output[i];
        }
        return 10.0 * std::log10(2.0 * power / (count - read));
    };
    const double untouched = level(0.0f), at10 = level(10.0f);
    double previous = at10, step = 0.0;
    float where = 10.0f;
    for (float peakReduction = 10.25f; peakReduction <= 20.0f; peakReduction += 0.25f)
    {
        const double now = level(peakReduction);
        if (!(std::abs(now - previous) <= step)) { step = std::abs(now - previous); where = peakReduction; }
        previous = now;
    }
    std::printf("opto low PEAK REDUCTION, 100 Hz at 0 dBFS: 10 moves the level by %.4f dB, 20 by %.2f; a quarter turns it "
                "by %.2f dB at most (at %.2f)\n", at10 - untouched, previous - untouched, step, static_cast<double>(where));
    require(std::abs(at10 - untouched) < 0.001, "Opto leaves the signal alone at Peak Reduction 10");
    require(step < 1.0, "Opto's Peak Reduction has no step where it starts to act");
}

void testOptoLightReductionHarmonics()
{
    // A 1 kHz tone from rest, read over 100 ms around 0.4 s at the Gain knob's 25: the reference's third harmonic
    // at light reduction, where the cell's own curvature makes it and the gain ripple hardly adds to it.
    struct Row { float peakReduction; bool limit; float inputDbfs; double thirdDbc; };
    constexpr Row rows[]{
        {20.0f, false, 0.0f, -30.05}, {25.0f, false, -6.0f, -40.40}, {25.0f, false, 0.0f, -36.78},
        {30.0f, false, -12.0f, -50.75}, {30.0f, false, -6.0f, -44.35}, {30.0f, false, 0.0f, -43.09},
        {35.0f, false, -6.0f, -49.97}, {20.0f, true, 0.0f, -30.53}, {25.0f, true, -6.0f, -40.69},
        {25.0f, true, 0.0f, -37.83}, {30.0f, true, -6.0f, -44.97}, {30.0f, true, 0.0f, -44.69},
        {35.0f, true, -6.0f, -50.95}};
    static constexpr int block = 256, readStart = 16800, readLength = 4800;
    const auto render = [&](float peakReduction, bool limit, float inputDbfs)
    {
        MultiCompDSP dsp;
        prepareOptoDynamicsDsp(dsp, peakReduction);
        dsp.setParameter(MultiCompDSP::Parameter::OptoGain, 25.0f);
        dsp.setParameter(MultiCompDSP::Parameter::OptoLimit, limit ? 1.0f : 0.0f);
        const double amplitude = std::pow(10.0, inputDbfs / 20.0);
        std::array<double, 2> sine{}, cosine{};
        const int first = readStart + dsp.getLatencySamples();
        for (int pos = 0; pos < first + readLength; pos += block)
        {
            float input[block], output[block];
            for (int i = 0; i < block; ++i)
                input[i] = static_cast<float>(amplitude * std::sin(2.0 * kPi * 1000.0 * (pos + i) / 48000.0));
            const float* in[]{input};
            float* out[]{output};
            dsp.processBlock(in, out, 1, block);
            for (int i = 0; i < block; ++i)
            {
                const int t = pos + i - first;
                if (t < 0 || t >= readLength) continue;
                const double window = 0.5 - 0.5 * std::cos(2.0 * kPi * (t + 0.5) / readLength);
                for (size_t h = 0; h < 2; ++h)
                {
                    const double phase = 2.0 * kPi * 1000.0 * (h == 0 ? 1.0 : 3.0) * t / 48000.0;
                    sine[h] += window * output[i] * std::sin(phase);
                    cosine[h] += window * output[i] * std::cos(phase);
                }
            }
        }
        const double fundamental = std::hypot(sine[0], cosine[0]);
        return std::array<double, 2>{20.0 * std::log10(fundamental * 4.0 / readLength) - inputDbfs,
                                     20.0 * std::log10(std::hypot(sine[1], cosine[1]) / fundamental)};
    };
    for (const auto& row : rows)
    {
        const double third = render(row.peakReduction, row.limit, row.inputDbfs)[1];
        std::printf("opto light reduction: limit=%d PR=%.0f input %.0f dBFS third harmonic %.2f dBc reference %.2f\n",
                    row.limit ? 1 : 0, row.peakReduction, row.inputDbfs, third, row.thirdDbc);
        require(std::abs(third - row.thirdDbc) < 1.0,
                "Opto's third harmonic at light reduction follows the reference within 1 dB");
    }
    // The reference starts to compress a full-scale tone at Peak Reduction 15 and leaves it alone at 10.
    for (const bool limit : {false, true})
    {
        const double loss = render(0.0f, limit, 0.0f)[0] - render(15.0f, limit, 0.0f)[0];
        const double reference = limit ? 0.868 : 0.723;
        std::printf("opto light reduction: limit=%d PR=15 full-scale reduction %.3f dB reference %.3f\n",
                    limit ? 1 : 0, loss, reference);
        require(std::abs(loss - reference) < 0.25, "Opto starts to compress at Peak Reduction 15 as the reference does");
    }
}

constexpr int kOptoPedestalEventTraceStartMs = -5;
constexpr int kOptoPedestalEventTraceStopMs = 400;
constexpr size_t kOptoPedestalEventTracePoints
    = kOptoPedestalEventTraceStopMs - kOptoPedestalEventTraceStartMs;

struct OptoPedestalEventReference
{
    float pedestalDbfs;
    float eventDbfs;
    float peakReduction;
    float pedestalGrDb;
    float liftAtPlus2MsDb;
    float earlyTauMs;
};

// The sixteen uncontaminated rows from pedestal_event.json.  The five
// -90 dBFS operational-silence rows are rendered below only as the pedestal-GR
// baseline; their carrier-start extraction is not a reference target.
constexpr std::array<OptoPedestalEventReference, 16>
kOptoPedestalEventReference{{
    {-33.0f, -12.0f, 0.70f,  1.395682f, 11.061453f, 18.907986f},
    {-33.0f,  -6.0f, 0.70f,  1.395682f, 13.670871f, 21.704937f},
    {-33.0f,   0.0f, 0.70f,  1.395682f, 15.463770f, 24.083064f},
    {-27.0f, -12.0f, 0.70f,  5.459101f,  7.603374f, 16.555105f},
    {-27.0f,  -6.0f, 0.70f,  5.459101f, 10.438680f, 20.405661f},
    {-27.0f,   0.0f, 0.70f,  5.459101f, 12.360860f, 23.212061f},
    {-21.0f, -12.0f, 0.70f, 10.181594f,  3.766819f, 11.084493f},
    {-21.0f,  -6.0f, 0.70f, 10.181594f,  6.737326f, 16.608847f},
    {-21.0f,   0.0f, 0.70f, 10.181594f,  8.837106f, 20.544415f},
    {-15.0f, -12.0f, 0.70f, 15.055978f,  0.788700f,  6.713385f},
    {-15.0f,  -6.0f, 0.70f, 15.055978f,  3.194736f, 10.462360f},
    {-15.0f,   0.0f, 0.70f, 15.055978f,  5.474565f, 15.479484f},
    {-27.0f,  -6.0f, 0.40f, -0.002905f,  5.563935f, 14.045118f},
    {-15.0f,  -6.0f, 0.40f,  2.030112f,  3.841599f, 12.031171f},
    {-27.0f,  -6.0f, 1.00f, 14.696565f,  6.657798f, 18.844623f},
    {-15.0f,  -6.0f, 1.00f, 24.321150f,  1.979050f, 11.279049f},
}};

struct OptoPedestalEventMeasurement
{
    float pedestalOutputRms = 0.0f;
    float pedestalGrDb = 0.0f;
    float liftAtPlus2MsDb = 0.0f;
    float earlyTauMs = std::numeric_limits<float>::quiet_NaN();
    float preEventMaximumAbsDb = 0.0f;
    float postEventMaximumDb = 0.0f;
    float meterPostEventMaximumDb = 0.0f;
    int postEventMaximumOffsetMs = 0;
    int meterPostEventMaximumOffsetMs = 0;
    int signalStartSample = 0;
    int alignedStartSample = 0;
    float meterEarlyTauMs = std::numeric_limits<float>::quiet_NaN();
    std::array<float, kOptoPedestalEventTracePoints> traceDb{};
    std::array<float, kOptoPedestalEventTracePoints> meterTraceDb{};
};

float optoPedestalEventCycleRms(const std::vector<float>& signal, int begin)
{
    constexpr int kCycleSamples = 48;
    requireStructure(begin >= 0 && begin + kCycleSamples <= static_cast<int>(signal.size()),
                     "Opto pedestal-event cycle is inside the rendered signal");
    double mean = 0.0;
    for (int sample = 0; sample < kCycleSamples; ++sample)
        mean += signal[static_cast<size_t>(begin + sample)];
    mean /= kCycleSamples;
    double power = 0.0;
    for (int sample = 0; sample < kCycleSamples; ++sample)
    {
        const double centred
            = signal[static_cast<size_t>(begin + sample)] - mean;
        power += centred * centred;
    }
    const float value = static_cast<float>(std::sqrt(power / kCycleSamples));
    requireStructure(value > 1.0e-30f,
                     "Opto pedestal-event cycle has non-zero DC-removed RMS");
    return value;
}

int locateOptoPedestalEventCarrierStart(const std::vector<float>& control)
{
    constexpr int kCycleSamples = 48;
    float peak = 0.0f;
    for (const float sample : control) peak = std::max(peak, std::abs(sample));
    const float threshold = peak * 0.10f;
    int crossing = -1;
    for (size_t sample = 0; sample < control.size(); ++sample)
        if (std::abs(control[sample]) > threshold)
        {
            crossing = static_cast<int>(sample);
            break;
        }
    requireStructure(crossing >= 0,
                     "Opto pedestal-event control render has a detectable carrier");
    const int low = std::max(0, crossing - 2 * kCycleSamples);
    for (int sample = crossing - 1; sample >= low; --sample)
        if (control[static_cast<size_t>(sample)] <= 0.0f
            && control[static_cast<size_t>(sample + 1)] > 0.0f)
            return sample;
    return crossing;
}

float optoPedestalEventLocalTauMs(
    const std::array<float, kOptoPedestalEventTracePoints>& trace,
    int startMs, int stopMs)
{
    double sumTime = 0.0;
    double sumLog = 0.0;
    double sumTimeSquared = 0.0;
    double sumTimeLog = 0.0;
    int count = 0;
    for (int offsetMs = startMs; offsetMs < stopMs; ++offsetMs)
    {
        const float value = trace[static_cast<size_t>(
            offsetMs - kOptoPedestalEventTraceStartMs)];
        if (value <= 1.0e-6f) continue;
        const double logValue = std::log(static_cast<double>(value));
        sumTime += offsetMs;
        sumLog += logValue;
        sumTimeSquared += static_cast<double>(offsetMs) * offsetMs;
        sumTimeLog += static_cast<double>(offsetMs) * logValue;
        ++count;
    }
    if (count < 2) return std::numeric_limits<float>::quiet_NaN();
    const double denominator = count * sumTimeSquared - sumTime * sumTime;
    const double slope = (count * sumTimeLog - sumTime * sumLog) / denominator;
    return slope < -1.0e-12
        ? static_cast<float>(-1.0 / slope)
        : std::numeric_limits<float>::quiet_NaN();
}

OptoPedestalEventMeasurement measureOptoPedestalEventCell(
    float pedestalDbfs, float eventDbfs, float peakReduction, int durationMs = 2)
{
    constexpr int kSampleRate = 48000;
    constexpr int kBlockSize = kSampleRate / 1000;
    constexpr int kStimulusSamples = 9 * kSampleRate / 2;
    constexpr int kEventStart = 4 * kSampleRate;
    const int kEventSamples = durationMs * kSampleRate / 1000;
    constexpr int kCycleSamples = kSampleRate / 1000;
    constexpr double kTwoPi = 6.283185307179586476925286766559;
    static_assert(kBlockSize == kCycleSamples);
    static_assert(kEventStart % kCycleSamples == 0);
    static_assert(kOptoPedestalEventTracePoints == 405);
    static_assert(kEventStart
            + kOptoPedestalEventTraceStopMs * kCycleSamples
            + kCycleSamples
        <= kStimulusSamples);

    const float pedestalAmplitude = duskaudio::decibelsToGain(pedestalDbfs);
    const float eventAmplitude = duskaudio::decibelsToGain(eventDbfs);
    std::vector<float> withEventInput(static_cast<size_t>(kStimulusSamples));
    std::vector<float> withoutEventInput(static_cast<size_t>(kStimulusSamples));
    for (int sample = 0; sample < kStimulusSamples; ++sample)
    {
        const float carrier = static_cast<float>(std::sin(
            kTwoPi * 1000.0 * static_cast<double>(sample) / kSampleRate));
        withoutEventInput[static_cast<size_t>(sample)]
            = pedestalAmplitude * carrier;
        const float amplitude = sample >= kEventStart
                && sample < kEventStart + kEventSamples
            ? eventAmplitude : pedestalAmplitude;
        withEventInput[static_cast<size_t>(sample)] = amplitude * carrier;
    }
    constexpr int kQuarterCycleSamples = kCycleSamples / 4;
    require(withEventInput[static_cast<size_t>(kEventStart - 1)]
                == withoutEventInput[static_cast<size_t>(kEventStart - 1)]
            && withEventInput[static_cast<size_t>(
                    kEventStart + kEventSamples)]
                == withoutEventInput[static_cast<size_t>(
                    kEventStart + kEventSamples)]
            && std::abs(withEventInput[static_cast<size_t>(
                    kEventStart + kQuarterCycleSamples)] - eventAmplitude)
                < 1.0e-6f
            && std::abs(withoutEventInput[static_cast<size_t>(
                    kEventStart + kQuarterCycleSamples)] - pedestalAmplitude)
                < 1.0e-6f,
            "Opto pedestal-event stimulus has a phase-continuous amplitude event");

    MultiCompDSP withEvent;
    MultiCompDSP withoutEvent;
    prepareOptoDynamicsDsp(withEvent, peakReduction * 100.0f);
    prepareOptoDynamicsDsp(withoutEvent, peakReduction * 100.0f);
    withEvent.setParameter(
        MultiCompDSP::Parameter::OptoGain, 32.1868896f);
    withoutEvent.setParameter(
        MultiCompDSP::Parameter::OptoGain, 32.1868896f);

    std::vector<float> withEventOutput(static_cast<size_t>(kStimulusSamples));
    std::vector<float> withoutEventOutput(static_cast<size_t>(kStimulusSamples));
    std::array<float, kBlockSize> withInputBlock{};
    std::array<float, kBlockSize> withoutInputBlock{};
    std::array<float, kBlockSize> withOutputLeft{}, withOutputRight{};
    std::array<float, kBlockSize> withoutOutputLeft{}, withoutOutputRight{};
    OptoPedestalEventMeasurement measurement;
    int meterFramesCaptured = 0;
    for (int blockStart = 0; blockStart < kStimulusSamples;
         blockStart += kBlockSize)
    {
        const int count = std::min(kBlockSize, kStimulusSamples - blockStart);
        std::copy_n(withEventInput.data() + blockStart, count,
                    withInputBlock.data());
        std::copy_n(withoutEventInput.data() + blockStart, count,
                    withoutInputBlock.data());
        const float* withInputs[] = {
            withInputBlock.data(), withInputBlock.data()};
        const float* withoutInputs[] = {
            withoutInputBlock.data(), withoutInputBlock.data()};
        float* withOutputs[] = {withOutputLeft.data(), withOutputRight.data()};
        float* withoutOutputs[] = {
            withoutOutputLeft.data(), withoutOutputRight.data()};
        withEvent.processBlock(withInputs, withOutputs, 2, count);
        withoutEvent.processBlock(withoutInputs, withoutOutputs, 2, count);
        std::copy_n(withOutputLeft.data(), count,
                    withEventOutput.data() + blockStart);
        std::copy_n(withoutOutputLeft.data(), count,
                    withoutEventOutput.data() + blockStart);
        const int meterOffsetMs = (blockStart - kEventStart) / kCycleSamples;
        if (blockStart >= kEventStart
                + kOptoPedestalEventTraceStartMs * kCycleSamples
            && blockStart < kEventStart
                + kOptoPedestalEventTraceStopMs * kCycleSamples)
            measurement.meterTraceDb[static_cast<size_t>(
                meterOffsetMs - kOptoPedestalEventTraceStartMs)]
                    = withoutEvent.getGainReduction()
                        - withEvent.getGainReduction();
        if (blockStart >= kEventStart
                + kOptoPedestalEventTraceStartMs * kCycleSamples
            && blockStart < kEventStart
                + kOptoPedestalEventTraceStopMs * kCycleSamples)
            ++meterFramesCaptured;
    }
    require(meterFramesCaptured
                == static_cast<int>(kOptoPedestalEventTracePoints),
            "Opto pedestal-event meter covers every one-millisecond trace frame");

    measurement.signalStartSample
        = locateOptoPedestalEventCarrierStart(withoutEventOutput);
    // The windows follow the path's reported delay, not the located carrier start. Through the oversampled path
    // the anti-alias FIR's pre-ringing runs ahead of the carrier (+-2e-5 .. 1e-4 from sample 19 at 2x and 4x), so
    // the locator's "<= 0 then > 0" pair falls at 72 -> 73 while the carrier's zero sample is 73 (the reported
    // latency; 1x and the replayed reference both locate 73). One sample early, the first window after a 2 ms
    // event held the event's last output sample, 33 dB over the pedestal, and read the lift 3.3 dB under the
    // cell's own gain (2026-10-15, -33 / 0 dBFS, PR .7: 11.45 against 14.74; the window two samples later 14.75).
    measurement.alignedStartSample = withoutEvent.getLatencySamples();
    const int eventOutputStart = measurement.alignedStartSample + kEventStart;
    for (int offsetMs = kOptoPedestalEventTraceStartMs;
         offsetMs < kOptoPedestalEventTraceStopMs; ++offsetMs)
    {
        const int outputBegin = eventOutputStart + offsetMs * kCycleSamples;
        const int inputBegin = kEventStart + offsetMs * kCycleSamples;
        const float withOutputRms
            = optoPedestalEventCycleRms(withEventOutput, outputBegin);
        const float withoutOutputRms
            = optoPedestalEventCycleRms(withoutEventOutput, outputBegin);
        const float withInputRms
            = optoPedestalEventCycleRms(withEventInput, inputBegin);
        const float withoutInputRms
            = optoPedestalEventCycleRms(withoutEventInput, inputBegin);
        const float inputCorrectionDb = duskaudio::gainToDecibels(
            withInputRms / withoutInputRms);
        const float outputRatioDb = duskaudio::gainToDecibels(
            withOutputRms / withoutOutputRms);
        measurement.traceDb[static_cast<size_t>(
            offsetMs - kOptoPedestalEventTraceStartMs)]
                = inputCorrectionDb - outputRatioDb;
    }

    double pedestalPower = 0.0;
    for (int offsetMs = kOptoPedestalEventTraceStartMs; offsetMs < 0;
         ++offsetMs)
    {
        const float cycle = optoPedestalEventCycleRms(
            withoutEventOutput, eventOutputStart + offsetMs * kCycleSamples);
        pedestalPower += static_cast<double>(cycle) * cycle;
    }
    measurement.pedestalOutputRms = static_cast<float>(
        std::sqrt(pedestalPower / -kOptoPedestalEventTraceStartMs));
    for (int offsetMs = kOptoPedestalEventTraceStartMs; offsetMs < 0;
         ++offsetMs)
        measurement.preEventMaximumAbsDb = std::max(
            measurement.preEventMaximumAbsDb,
            std::abs(measurement.traceDb[static_cast<size_t>(
                offsetMs - kOptoPedestalEventTraceStartMs)]));
    measurement.liftAtPlus2MsDb = measurement.traceDb[static_cast<size_t>(
        2 - kOptoPedestalEventTraceStartMs)];
    measurement.postEventMaximumDb = measurement.liftAtPlus2MsDb;
    measurement.postEventMaximumOffsetMs = 2;
    for (int offsetMs = 3; offsetMs < kOptoPedestalEventTraceStopMs; ++offsetMs)
    {
        const float value = measurement.traceDb[static_cast<size_t>(
            offsetMs - kOptoPedestalEventTraceStartMs)];
        if (value > measurement.postEventMaximumDb)
        {
            measurement.postEventMaximumDb = value;
            measurement.postEventMaximumOffsetMs = offsetMs;
        }
    }
    measurement.earlyTauMs
        = optoPedestalEventLocalTauMs(measurement.traceDb, 2, 10);
    measurement.meterPostEventMaximumDb
        = measurement.meterTraceDb[static_cast<size_t>(
            2 - kOptoPedestalEventTraceStartMs)];
    measurement.meterPostEventMaximumOffsetMs = 2;
    for (int offsetMs = 3; offsetMs < kOptoPedestalEventTraceStopMs; ++offsetMs)
    {
        const float value = measurement.meterTraceDb[static_cast<size_t>(
            offsetMs - kOptoPedestalEventTraceStartMs)];
        if (value > measurement.meterPostEventMaximumDb)
        {
            measurement.meterPostEventMaximumDb = value;
            measurement.meterPostEventMaximumOffsetMs = offsetMs;
        }
    }
    measurement.meterEarlyTauMs = optoPedestalEventLocalTauMs(
        measurement.meterTraceDb, 2, 10);
    return measurement;
}

struct OptoPedestalEventGrid
{
    std::array<OptoPedestalEventMeasurement,
               kOptoPedestalEventReference.size()> cells{};
};

const OptoPedestalEventGrid& measureOptoPedestalEventGrid()
{
    static const OptoPedestalEventGrid measured = [] {
        OptoPedestalEventGrid result;
        for (size_t row = 0; row < kOptoPedestalEventReference.size(); ++row)
        {
            const auto& reference = kOptoPedestalEventReference[row];
            result.cells[row] = measureOptoPedestalEventCell(
                reference.pedestalDbfs, reference.eventDbfs,
                reference.peakReduction);
            const auto silence = measureOptoPedestalEventCell(
                -90.0f, reference.eventDbfs, reference.peakReduction);
            const float inputDeltaDb = reference.pedestalDbfs + 90.0f;
            const float outputDeltaDb = duskaudio::gainToDecibels(
                result.cells[row].pedestalOutputRms
                    / silence.pedestalOutputRms);
            result.cells[row].pedestalGrDb = inputDeltaDb - outputDeltaDb;
        }
        return result;
    }();
    return measured;
}

float optoPedestalEventSlope(float eventDbfs)
{
    const auto& grid = measureOptoPedestalEventGrid();
    double sumX = 0.0;
    double sumY = 0.0;
    double sumXX = 0.0;
    double sumXY = 0.0;
    int count = 0;
    for (size_t row = 0; row < kOptoPedestalEventReference.size(); ++row)
    {
        const auto& reference = kOptoPedestalEventReference[row];
        if (reference.peakReduction != 0.70f
            || reference.eventDbfs != eventDbfs)
            continue;
        const double x = grid.cells[row].pedestalGrDb;
        const double y = grid.cells[row].liftAtPlus2MsDb;
        sumX += x;
        sumY += y;
        sumXX += x * x;
        sumXY += x * y;
        ++count;
    }
    return static_cast<float>((count * sumXY - sumX * sumY)
        / (count * sumXX - sumX * sumX));
}

void reportOptoPedestalEventGrid()
{
    const auto& grid = measureOptoPedestalEventGrid();
    // These are the measured reference laws from
    // measurements/mechanism_findings_2026-08-24.md. They become assertions
    // again when a real, always-active mechanism lands.
    std::puts("opto pedestal-event measured reference laws: report-only until "
              "an always-active mechanism lands "
              "(measurements/mechanism_findings_2026-08-24.md)");
    std::puts("opto pedestal-event grid: ped/event/PR | pedestal GR ref/mine/delta | "
              "lift@+2ms ref/mine/delta | tau2-10 ref/mine/delta | mine peak offset/rise");
    size_t outputNoRiseCells = 0;
    size_t populationNoRiseCells = 0;
    size_t finiteTauCells = 0;
    for (size_t row = 0; row < kOptoPedestalEventReference.size(); ++row)
    {
        const auto& reference = kOptoPedestalEventReference[row];
        const auto& mine = grid.cells[row];
        std::printf("opto pedestal-event: %+.0f/%+.0f/%.2f | "
                    "%.6f/%.6f/%+.6f | %.6f/%.6f/%+.6f | "
                    "%.6f/%.6f/%+.6f | %+dms/%+.6f dB pre %.6f dB start %d aligned %d\n",
                    reference.pedestalDbfs, reference.eventDbfs,
                    reference.peakReduction,
                    reference.pedestalGrDb, mine.pedestalGrDb,
                    mine.pedestalGrDb - reference.pedestalGrDb,
                    reference.liftAtPlus2MsDb, mine.liftAtPlus2MsDb,
                    mine.liftAtPlus2MsDb - reference.liftAtPlus2MsDb,
                    reference.earlyTauMs, mine.earlyTauMs,
                    mine.earlyTauMs - reference.earlyTauMs,
                    mine.postEventMaximumOffsetMs,
                    mine.postEventMaximumDb - mine.liftAtPlus2MsDb,
                    mine.preEventMaximumAbsDb, mine.signalStartSample,
                    mine.alignedStartSample);
        std::printf("  output incremental GR +0/+1/+2/+3ms "
                    "%.6f/%.6f/%.6f/%.6f dB; meter +2/+3/+10ms "
                    "%.6f/%.6f/%.6f dB tau %.6fms peak %+dms rise %+.6f dB\n",
                    mine.traceDb[static_cast<size_t>(
                        0 - kOptoPedestalEventTraceStartMs)],
                    mine.traceDb[static_cast<size_t>(
                        1 - kOptoPedestalEventTraceStartMs)],
                    mine.traceDb[static_cast<size_t>(
                        2 - kOptoPedestalEventTraceStartMs)],
                    mine.traceDb[static_cast<size_t>(
                        3 - kOptoPedestalEventTraceStartMs)],
                    mine.meterTraceDb[static_cast<size_t>(
                        2 - kOptoPedestalEventTraceStartMs)],
                    mine.meterTraceDb[static_cast<size_t>(
                        3 - kOptoPedestalEventTraceStartMs)],
                    mine.meterTraceDb[static_cast<size_t>(
                        10 - kOptoPedestalEventTraceStartMs)],
                    mine.meterEarlyTauMs,
                    mine.meterPostEventMaximumOffsetMs,
                    mine.meterPostEventMaximumDb
                        - mine.meterTraceDb[static_cast<size_t>(
                            2 - kOptoPedestalEventTraceStartMs)]);
        if (mine.postEventMaximumDb <= mine.liftAtPlus2MsDb + 0.10f)
            ++outputNoRiseCells;
        if (mine.meterPostEventMaximumDb
            <= mine.meterTraceDb[static_cast<size_t>(
                2 - kOptoPedestalEventTraceStartMs)] + 0.10f)
            ++populationNoRiseCells;
        if (std::isfinite(mine.earlyTauMs)) ++finiteTauCells;
    }
    std::printf("opto pedestal-event slopes at PR 0.70: E -12/-6/0 "
                "%.6f / %.6f / %.6f dB/dB\n",
                optoPedestalEventSlope(-12.0f),
                optoPedestalEventSlope(-6.0f),
                optoPedestalEventSlope(0.0f));
    bool tauShrinksWithState = true;
    bool tauGrowsWithEvent = true;
    for (size_t event = 0; event < 3; ++event)
        for (size_t pedestal = 1; pedestal < 4; ++pedestal)
            tauShrinksWithState = tauShrinksWithState
                && grid.cells[pedestal * 3 + event].earlyTauMs
                    < grid.cells[(pedestal - 1) * 3 + event].earlyTauMs;
    for (size_t pedestal = 0; pedestal < 4; ++pedestal)
        for (size_t event = 1; event < 3; ++event)
            tauGrowsWithEvent = tauGrowsWithEvent
                && grid.cells[pedestal * 3 + event].earlyTauMs
                    > grid.cells[pedestal * 3 + event - 1].earlyTauMs;
    std::printf("opto pedestal-event report-only law summary: output no-rise "
                "%zu/%zu cells; population no-rise %zu/%zu cells; finite "
                "tau %zu/%zu cells; tau shrinks with state %s; tau grows "
                "with event %s\n",
                outputNoRiseCells, grid.cells.size(), populationNoRiseCells,
                grid.cells.size(), finiteTauCells, grid.cells.size(),
                tauShrinksWithState ? "yes" : "no",
                tauGrowsWithEvent ? "yes" : "no");
}

void testOptoPedestalEventHarnessInvariants()
{
    const auto& grid = measureOptoPedestalEventGrid();
    for (size_t row = 0; row < grid.cells.size(); ++row)
    {
        const auto& cell = grid.cells[row];
        // 127-tap wide oversampler: the located carrier start moved 26 -> 66
        // with the 27 -> 67 sample anti-alias latency (same cycle phase), and
        // 66 -> 72 with Opto's +6 sample output-stage oversampling (73 total).
        require(cell.signalStartSample == 72,
                "Opto in-process pedestal-event extraction stays cycle-aligned");
        require(cell.preEventMaximumAbsDb < 0.10f,
                "Opto in-process pedestal-event render stays below the clean-cell contamination limit");
    }
}

// A sustained exposure fills the slow store. Read one aligned 1 kHz
// cycle 400 ms after the drive returns to the quiet pedestal.
void testOptoLongRelease()
{
    constexpr int period = 48;
    constexpr int start = 100 * period;
    constexpr int stop = start + 2000 * period;
    constexpr double radians = 2.0 * 3.14159265358979323846 / period;
    MultiCompDSP dsp;
    prepareOptoDynamicsDsp(dsp, 100.0f);
    dsp.setParameter(MultiCompDSP::Parameter::OptoGain, 10.0f);
    dsp.setParameter(MultiCompDSP::Parameter::OptoLimit, 1.0f);
    const int first = stop + 400 * period + dsp.getLatencySamples();
    const double loud = std::pow(10.0, -2.0 / 20.0);
    const double quiet = std::pow(10.0, -48.0 / 20.0);
    double sine = 0.0, cosine = 0.0;
    for (int offset = 0; offset < first + period; offset += 128)
    {
        float input[128], output[128];
        const int count = std::min(128, first + period - offset);
        for (int i = 0; i < count; ++i)
        {
            const int t = offset + i;
            const double level = t >= start && t < stop ? loud : quiet;
            input[i] = static_cast<float>(level * std::sin(radians * t));
        }
        const float* in[]{input};
        float* out[]{output};
        dsp.processBlock(in, out, 1, count);
        for (int i = std::max(0, first - offset); i < count; ++i)
        {
            const double angle = radians * (offset + i - first);
            sine += output[i] * std::sin(angle);
            cosine += output[i] * std::cos(angle);
        }
    }
    const double db = 20.0 * std::log10(2.0 * std::hypot(sine, cosine) / period);
    const double error = db - (-73.989946);
    std::printf("Opto long release at 400 ms %.5f dBFS error %+.5f dB\n", db, error);
    requireParity(std::abs(error) < 1.0, "Opto long release tracks the quiet pedestal");
}

void testOptoRecoveryParity()
{
    testOptoLongRelease();
    const auto& grid = measureOptoPedestalEventGrid();
    constexpr std::array<int, 10> earlyOffsets{{3, 4, 5, 7, 10, 15, 20, 30, 50, 79}};
    for (size_t row = 0; row < optoReference::recovery.size(); ++row)
    {
        const auto& reference = optoReference::recovery[row];
        const auto measured = row < grid.cells.size() ? grid.cells[row]
            : measureOptoPedestalEventCell(reference.pedestalDbfs,
                reference.eventDbfs, reference.peakReduction, reference.durationMs);
        double earlySquared = 0.0, sparseSquared = 0.0;
        float earlyMaximum = 0.0f, lateMaximum = 0.0f;
        float earlyMaximumSigned = 0.0f;
        int earlyMaximumMs = 0;
        // Leave one full carrier cycle after the event for the oversampling
        // FIR edge. Score EVERY subsequent cycle through 399 ms, not just
        // a fitted local time constant or a handful of selected crossings.
        const int firstCleanMs = reference.durationMs + 1;
        for (int ms = firstCleanMs; ms < 400; ++ms)
        {
            const size_t index = static_cast<size_t>(ms + 5);
            const float error = measured.traceDb[index] - reference.traceDb[index];
            if (ms < 80)
            {
                earlySquared += static_cast<double>(error) * error;
                if (std::abs(error) > earlyMaximum)
                {
                    earlyMaximum = std::abs(error);
                    earlyMaximumSigned = error;
                    earlyMaximumMs = ms;
                }
            }
            else lateMaximum = std::max(lateMaximum, std::abs(error));
        }
        for (const int ms : earlyOffsets)
        {
            const size_t index = static_cast<size_t>(ms + 5);
            const double error = measured.traceDb[index] - reference.traceDb[index];
            sparseSquared += error * error;
        }
        const double earlyRms = std::sqrt(earlySquared / (80 - firstCleanMs));
        const double sparseRms = std::sqrt(sparseSquared / earlyOffsets.size());
        std::printf("opto recovery %zu %s PR %.2f ped %.0f event %.0f %d ms: "
                    "full early RMS %.6f max %.6f (%+.6f at %d ms), "
                    "late max %.6f, sparse RMS %.6f\n",
                    row, reference.heldOut ? "holdout" : "calibration",
                    reference.peakReduction, reference.pedestalDbfs,
                    reference.eventDbfs, reference.durationMs,
                    earlyRms, earlyMaximum, earlyMaximumSigned, earlyMaximumMs,
                    lateMaximum, sparseRms);
        require(earlyRms < 0.75 && earlyMaximum < 1.0f && lateMaximum < 1.0f,
                "Opto complete post-event recovery stays within measured parity limits");
        if (reference.durationMs == 2)
            require(sparseRms < 0.50,
                    "Opto two-millisecond calibration offsets retain their tighter RMS limit");
    }
}

float measureOptoSettledReduction(const optoReference::Steady& row)
{
    constexpr int sampleRate = 48000, blockSize = 256;
    constexpr int stimulusSamples = 8 * sampleRate;
    constexpr double twoPi = 6.283185307179586476925286766559;
    std::array<double, 2> powers{};
    for (int active = 0; active < 2; ++active)
    {
        MultiCompDSP dsp;
        prepareOptoDynamicsDsp(dsp, active ? row.peakReduction : 0.0f,
                               kOversampling2xSetting);
        dsp.setParameter(MultiCompDSP::Parameter::OptoGain, row.gain);
        dsp.setParameter(MultiCompDSP::Parameter::OptoLimit, row.limit ? 1.0f : 0.0f);
        const int latency = dsp.getLatencySamples();
        const int begin = 6 * sampleRate + latency;
        const int end = 15 * sampleRate / 2 + latency;
        std::array<float, blockSize> input{}, output{};
        for (int offset = 0; offset < stimulusSamples + latency; offset += blockSize)
        {
            const int count = std::min(blockSize, stimulusSamples + latency - offset);
            for (int i = 0; i < count; ++i)
                input[static_cast<size_t>(i)] = offset + i < stimulusSamples
                    ? static_cast<float>(std::pow(10.0, row.inputDbfs / 20.0)
                        * std::sin(twoPi * row.frequencyHz * (offset + i) / sampleRate))
                    : 0.0f;
            const float* inputs[]{input.data()};
            float* outputs[]{output.data()};
            dsp.processBlock(inputs, outputs, 1, count);
            for (int i = std::max(0, begin - offset); i < std::min(count, end - offset); ++i)
            {
                const double value = output[static_cast<size_t>(i)];
                powers[static_cast<size_t>(active)] += value * value;
            }
        }
    }
    return static_cast<float>(10.0 * std::log10(powers[0] / powers[1]));
}

void testOptoSettledFrequencyParity()
{
    float worst = 0.0f;
    for (const auto& row : optoReference::steady)
    {
        const float measured = measureOptoSettledReduction(row);
        const float error = measured - row.reductionDb;
        worst = std::max(worst, std::abs(error));
        std::printf("opto settled frequency %s %.2f Hz input %.0f PR %.0f: "
                    "reference %.6f measured %.6f error %+.6f\n",
                    row.limit ? "Limit" : "Compress",
                    row.frequencyHz, row.inputDbfs, row.peakReduction,
                    row.reductionDb, measured, error);
        require(std::isfinite(measured) && std::abs(error) < 0.50f,
                "Opto settled level/frequency surface matches the reference");
    }
    std::printf("opto settled frequency: %zu cells worst %.6f dB\n",
                optoReference::steady.size(), worst);
}

void testOptoSoftKneeParity()
{
    float worst = 0.0f;
    for (const auto& row : optoReference::knee)
    {
        const float measured = measureOptoSettledReduction(row);
        const float error = measured - row.reductionDb;
        worst = std::max(worst, std::abs(error));
        std::printf("opto soft knee input %.0f: reference %.6f measured %.6f error %+.6f\n",
                    row.inputDbfs, row.reductionDb, measured, error);
        require(std::isfinite(measured) && std::abs(error) < 0.10f,
                "Opto soft knee preserves measured below-table compression onset");
    }
    std::printf("opto soft knee: worst %.6f dB\n", worst);
}

// The bend of a lit cell takes at most 1 / 1.59454 of its input either way, whatever the level and the reduction: past
// that the output would change sign inside a half wave. It is below 0 only between .043 and .073 dB of reduction.
void testOptoBendStaysBounded()
{
    double most = 0.0;
    for (const float knob : {15.0f, 50.0f, 70.0f})
        for (int k = 0; k <= 4000; ++k)
        {
            const float gain = std::pow(10.0f, -0.0005f * static_cast<float>(k) / 20.0f * (k < 1000 ? 1.0f : 20.0f));
            for (double input = 0.01; input < 300.0; input *= 1.07)
            {
                const double taken = duskaudio::OptoInputElement::bend(duskaudio::OptoInputElement::bendDepthAt(knob), input, gain) / input;
                most = std::max(most, std::isfinite(taken) ? std::abs(taken) : 1.0e9);
            }
        }
    std::printf("Opto bend: takes at most %.4f of its input\n", most);
    require(most <= 0.6272, "the bend of a lit Opto cell stays inside its bound at every level and reduction");
}

// Turning Peak Reduction sounds the same whatever the host's block size is: one pass in blocks of 512, one in 17.
void testOptoKnobMovesAlikeInEveryBlockSize()
{
    constexpr int step = 8704, total = 6 * step;   // a multiple of both sizes
    constexpr float positions[] = {30.0f, 95.0f, 40.0f, 70.0f, 55.0f, 100.0f};
    const auto render = [&](int block) {
        MultiCompDSP dsp;
        dsp.setMode(static_cast<int>(duskaudio::MultiCompMode::Opto));
        dsp.setParameter(MultiCompDSP::Parameter::OptoPeakReduction, positions[0]);
        dsp.prepare(48000.0, 512);
        std::vector<float> in(static_cast<size_t>(total)), out(in.size());
        for (int n = 0; n < total; ++n)
            in[static_cast<size_t>(n)] = static_cast<float>(0.2 * std::sin(2.0 * kPi * 300.0 * n / 48000.0) + 0.2 * std::sin(2.0 * kPi * 9000.0 * n / 48000.0));
        for (int n = 0; n < total; n += block)
        {
            if (n % step == 0) dsp.setParameter(MultiCompDSP::Parameter::OptoPeakReduction, positions[n / step]);
            const float* inputs[] = {in.data() + n};
            float* outputs[] = {out.data() + n};
            dsp.processBlock(inputs, outputs, 1, block);
        }
        return out;
    };
    const std::vector<float> large = render(512), small = render(17);
    double apart = 0.0;
    for (size_t n = 0; n < large.size(); ++n) apart = std::max(apart, std::abs(static_cast<double>(large[n]) - small[n]));
    std::printf("Opto knob in blocks of 512 and 17: %.3g apart at most\n", apart);
    require(apart <= 1.0e-6, "a turned Peak Reduction moves alike in every block size");
}

void testOptoLinkedOnset()
{
    // One side of a linked pair receives a partial 1 kHz cycle at 96 kHz.
    duskaudio::OptoLoop loop;
    loop.setRate(96000.0);
    loop.setLinkWeight(1.0f);
    const auto run = [&](float peak)
    {
        std::array<float, 512> gain{};
        float mismatch = 0.0f;
        for (size_t i = 0; i < gain.size(); ++i)
        {
            const float key = i < 88 ? peak * std::sin(2.0f * kPi * static_cast<float>(i) / 96.0f) : 0.0f;
            const auto pair = loop.processPair({{key, 0.0f}}, false, 87.0f);
            gain[i] = pair[0];
            mismatch = std::max(mismatch, std::abs(pair[0] - pair[1]));
        }
        const float minimum = *std::min_element(gain.begin(), gain.end());
        std::printf("Opto linked onset peak %.2f minimum gain %.6f linked difference %.9g\n", peak, minimum, mismatch);
        require(minimum < 0.5f && mismatch < 1.0e-6f, "a one-sided onset drives both linked Opto channels equally");
        return gain;
    };
    loop.reset();
    const auto fresh = run(0.66f);
    loop.reset();
    run(-0.66f);
    loop.reset();
    require(run(0.66f) == fresh, "Opto reset clears the first swing before the next burst");
}

void testOptoResetClearsSpectralAndEventState()
{
    testOptoLinkedOnset();
    testOptoBendStaysBounded();
    testOptoKnobMovesAlikeInEveryBlockSize();
    float worst = 0.0f, activePeak = 0.0f;
    for (const bool limit : {false, true})
    for (const double rate : {44100.0, 48000.0, 96000.0})
    {
        MultiCompDSP reused, fresh;
        for (auto* dsp : {&reused, &fresh})
        {
            prepareOptoDynamicsDsp(*dsp, 100.0f, kOversampling2xSetting);
            dsp->setParameter(MultiCompDSP::Parameter::OptoLimit, limit ? 1.0f : 0.0f);
            dsp->prepare(rate, 256);
        }
        std::array<float, 256> input{}, a{}, b{};
        const float* inputs[]{input.data(), input.data()};
        std::array<float, 256> ar{}, br{};
        float* reusedOutputs[]{a.data(), ar.data()};
        float* freshOutputs[]{b.data(), br.data()};
        for (int block = 0; block < 400; ++block)
        {
            for (int i = 0; i < 256; ++i)
            {
                const double t = (block * 256 + i) / rate;
                input[static_cast<size_t>(i)] = static_cast<float>(
                    0.4 * std::sin(6.283185307179586 * 50.0 * t)
                    + 0.4 * std::sin(6.283185307179586 * 12000.0 * t));
            }
            reused.processBlock(inputs, reusedOutputs, 2, 256);
        }
        // Settle onto a quiet pedestal, then charge the tagged transient
        // population. Broadband alone does not exercise that reservoir.
        const int pedestalSamples = static_cast<int>(4.0 * rate);
        const int eventSamples = static_cast<int>(std::lround(0.005 * rate));
        for (int offset = 0; offset < pedestalSamples + eventSamples; offset += 256)
        {
            const int count = std::min(256, pedestalSamples + eventSamples - offset);
            for (int i = 0; i < count; ++i)
            {
                const float amplitude = offset + i < pedestalSamples
                    ? 0.044668359f : 0.501187234f;
                input[static_cast<size_t>(i)] = amplitude * static_cast<float>(
                    std::sin(6.283185307179586 * 1000.0 * (offset + i) / rate));
            }
            reused.processBlock(inputs, reusedOutputs, 2, count);
        }
        reused.reset();
        fresh.reset();
        for (int block = 0; block < 32; ++block)
        {
            for (int i = 0; i < 256; ++i)
                input[static_cast<size_t>(i)] = 0.1f * std::sin(
                    static_cast<float>(6.283185307179586 * 110.0
                        * (block * 256 + i) / rate));
            reused.processBlock(inputs, reusedOutputs, 2, 256);
            fresh.processBlock(inputs, freshOutputs, 2, 256);
            for (size_t i = 0; i < a.size(); ++i)
            {
                activePeak = std::max(activePeak, std::abs(b[i]));
                worst = std::max({worst, std::abs(a[i] - b[i]),
                                  std::abs(ar[i] - br[i])});
            }
        }
    }
    std::printf("opto reset: residual %.9g, fresh peak %.9g\n", worst, activePeak);
    require(worst == 0.0f && activePeak > 0.01f,
            "Opto reset clears spectral and event history on both active channels");
}

// Loud tones under full Peak Reduction from their first sample, 60 ms each and 2.4 s apart. The side chain's clip holds
// the reduction back for about 10 ms when the first half wave is the one the input element leaves alone. The reduction
// is read over 1 ms on the linked other channel, whose carrier at a quarter of the rate has the same size at every
// sample. The figures are the reference's at 48 kHz, 4, 7, 10, 15 and 25 ms into each tone; other rates follow the
// plug-in's own reading at 48 kHz.
void testOptoLoudOnsetFromEitherHalfWave()
{
    struct Onset { double sign, levelDb; std::array<double, 5> reduction; };
    static constexpr std::array<Onset, 5> kOnsets{{
        {-1.0, -0.25, {{13.0, 16.8, 21.6, 26.8, 31.0}}},
        {-1.0, -2.0, {{13.9, 18.2, 22.5, 26.9, 30.4}}},
        {-1.0, -4.0, {{14.5, 19.0, 22.8, 26.4, 29.4}}},
        {-1.0, -8.0, {{16.4, 20.4, 23.0, 25.4, 27.1}}},
        {1.0, -0.25, {{23.6, 26.6, 28.4, 30.3, 32.4}}}}};
    static constexpr std::array<double, 5> kMilliseconds{{4.0, 7.0, 10.0, 15.0, 25.0}};
    using Readings = std::array<std::array<double, 5>, 5>;
    const auto reductions = [](double rate) {
        const auto samples = [rate](double milliseconds) { return static_cast<int>(std::lround(milliseconds * rate / 1000.0)); };
        MultiCompDSP dsp;
        prepareOptoDynamicsDsp(dsp, 100.0f);
        dsp.setParameter(MultiCompDSP::Parameter::StereoLink, 100.0f);
        dsp.prepare(rate, 256);
        const int lead = samples(200.0), each = samples(2460.0), total = lead + each * static_cast<int>(kOnsets.size());
        std::vector<float> tone(static_cast<size_t>(total)), carrier(tone.size()), toneOut(tone.size()), carrierOut(tone.size());
        for (size_t k = 0; k < kOnsets.size(); ++k)
            for (int n = 0; n < samples(60.0); ++n)
                tone[static_cast<size_t>(lead + each * static_cast<int>(k) + n)] = static_cast<float>(
                    kOnsets[k].sign * std::pow(10.0, kOnsets[k].levelDb / 20.0) * std::sin(2.0 * std::acos(-1.0) * 1000.0 * n / rate));
        for (size_t n = 0; n < carrier.size(); ++n) carrier[n] = n % 4 == 0 || n % 4 == 3 ? 0.001f : -0.001f;
        for (int n = 0; n < total; n += 256)
        {
            const float* inputs[] = {tone.data() + n, carrier.data() + n};
            float* outputs[] = {toneOut.data() + n, carrierOut.data() + n};
            dsp.processBlock(inputs, outputs, 2, std::min(256, total - n));
        }
        const auto power = [&](int from) {
            double sum = 0.0;
            for (int n = from; n < from + samples(1.0); ++n)
                sum += static_cast<double>(carrierOut[static_cast<size_t>(n)]) * carrierOut[static_cast<size_t>(n)];
            return sum;
        };
        const int first = lead + dsp.getLatencySamples();
        const double rest = power(first - samples(20.0));
        Readings result{};
        for (size_t k = 0; k < kOnsets.size(); ++k)
            for (size_t m = 0; m < kMilliseconds.size(); ++m)
                result[k][m] = 10.0 * std::log10(rest / power(first + each * static_cast<int>(k) + samples(kMilliseconds[m])));
        return result;
    };
    const Readings base = reductions(48000.0);
    double off = 0.0;
    for (size_t k = 0; k < kOnsets.size(); ++k)
    {
        std::printf("Opto onset, first half wave %s, %.2f dBFS:", kOnsets[k].sign < 0.0 ? "down" : "up", kOnsets[k].levelDb);
        for (size_t m = 0; m < kMilliseconds.size(); ++m)
        {
            const double error = base[k][m] - kOnsets[k].reduction[m];
            off = std::max(off, std::isfinite(error) ? std::abs(error) : 1.0e9);
            std::printf(" %.2f (%+.2f)", base[k][m], error);
        }
        std::printf(" dB\n");
    }
    require(off <= 1.0, "Opto takes a loud tone down as the reference does from either half wave");
    for (const double rate : {44100.0, 88200.0, 96000.0, 176400.0, 192000.0})
    {
        const Readings now = reductions(rate);
        double apart = 0.0;
        for (size_t k = 0; k < kOnsets.size(); ++k)
            for (size_t m = 0; m < kMilliseconds.size(); ++m)
                apart = std::max(apart, std::isfinite(now[k][m]) ? std::abs(now[k][m] - base[k][m]) : 1.0e9);
        std::printf("Opto onsets at %.1f kHz: at most %.3f dB from 48 kHz\n", rate / 1000.0, apart);
        require(apart <= 0.5, "an Opto onset sounds the same at every host rate");
    }
}

struct OptoHarmonicMeasurement
{
    float fundamentalDbfs = -120.0f;
    std::array<float, 6> harmonicsDbc{{
        -120.0f, -120.0f, -120.0f, -120.0f, -120.0f, -120.0f}};
    float evenMinusOddDb = 0.0f;
    float meterDb = 0.0f;
};

OptoHarmonicMeasurement measureOptoHarmonics(float inputDbfs, float peakReduction,
                                            bool limit = false, bool cleanSine = false)
{
    // Identical to the reference extraction: settled 1 kHz tone, least-squares
    // sinusoid amplitudes over seconds 4.0-5.5, reported relative to H1.
    constexpr int kSampleRate = 48000;
    constexpr int kBlockSize = 256;
    constexpr int kMeasureStart = 4 * kSampleRate;
    constexpr int kMeasureSamples = 3 * kSampleRate / 2;
    constexpr int kTotalSamples = kMeasureStart + kMeasureSamples;
    MultiCompDSP dsp;
    prepareOptoDynamicsDsp(dsp, peakReduction);
    dsp.setParameter(MultiCompDSP::Parameter::OptoGain, 25.0f);
    dsp.setParameter(MultiCompDSP::Parameter::OptoLimit, limit ? 1.0f : 0.0f);
    const double radians = 2.0 * std::acos(-1.0) * 1000.0 / kSampleRate;
    std::array<float, kBlockSize> input{};
    std::array<float, kBlockSize> output{};
    const float* inputs[] = {input.data()};
    float* outputs[] = {output.data()};
    const float amplitude = duskaudio::decibelsToGain(inputDbfs);
    std::array<double, 7> sineProjection{};
    std::array<double, 7> cosineProjection{};
    for (int blockStart = 0; blockStart < kTotalSamples; blockStart += kBlockSize)
    {
        const int count = std::min(kBlockSize, kTotalSamples - blockStart);
        for (int i = 0; i < count; ++i)
        {
            const float phase = 2.0f * kPi * 1000.0f
                * static_cast<float>(blockStart + i) / kSampleRate;
            input[static_cast<size_t>(i)] = cleanSine
                ? static_cast<float>(amplitude * std::sin(radians * (blockStart + i)))
                : amplitude * std::sin(phase);
        }
        dsp.processBlock(inputs, outputs, 1, count);
        for (int i = 0; i < count; ++i)
        {
            const int sample = blockStart + i;
            if (sample < kMeasureStart) continue;
            const double phase = cleanSine ? radians * sample : 2.0 * static_cast<double>(kPi) * 1000.0
                * static_cast<double>(sample) / kSampleRate;
            for (size_t harmonic = 1; harmonic <= 7; ++harmonic)
            {
                const double value = output[static_cast<size_t>(i)];
                sineProjection[harmonic - 1] += value
                    * std::sin(static_cast<double>(harmonic) * phase);
                cosineProjection[harmonic - 1] += value
                    * std::cos(static_cast<double>(harmonic) * phase);
            }
        }
    }
    std::array<float, 7> amplitudes{};
    for (size_t harmonic = 0; harmonic < amplitudes.size(); ++harmonic)
        amplitudes[harmonic] = 2.0f / kMeasureSamples * static_cast<float>(std::hypot(
            sineProjection[harmonic], cosineProjection[harmonic]));
    OptoHarmonicMeasurement measurement;
    measurement.fundamentalDbfs = duskaudio::gainToDecibels(amplitudes[0]);
    for (size_t harmonic = 0; harmonic < measurement.harmonicsDbc.size(); ++harmonic)
        measurement.harmonicsDbc[harmonic] = duskaudio::gainToDecibels(
            amplitudes[harmonic + 1] / std::max(amplitudes[0], 1.0e-12f));
    const float evenPower = amplitudes[1] * amplitudes[1]
        + amplitudes[3] * amplitudes[3] + amplitudes[5] * amplitudes[5];
    const float oddPower = amplitudes[2] * amplitudes[2]
        + amplitudes[4] * amplitudes[4] + amplitudes[6] * amplitudes[6];
    measurement.evenMinusOddDb = 10.0f * std::log10(
        std::max(evenPower, 1.0e-24f) / std::max(oddPower, 1.0e-24f));
    measurement.meterDb = dsp.getGainReduction();
    return measurement;
}

void testOptoHarmonicContent()
{
    struct Row
    {
        float inputDbfs;
        float peakReduction;
        float referenceFundamentalDbfs;
        std::array<float, 6> reference;
        float referenceEvenMinusOdd;
    };
    // 2026-10-14 fixture gate (patch 55b): stale constants re-read with this test's float-phase sine (old: a clean-sine capture).
    constexpr std::array<Row, 6> rows{{
        {-24.0f,  0.0f, -22.99892f, {{-69.53820f, -89.68581f, -115.39033f, -108.73138f, -121.45203f, -111.40918f}}, 20.06523f},
        {-24.0f, 70.0f, -30.77718f, {{-52.98058f, -54.21202f,  -58.73903f,  -63.13352f,  -71.82320f,  -82.03535f}},  1.76912f},
        {-12.0f,  0.0f, -10.99418f, {{-57.83925f, -78.29352f, -106.04318f,  -89.36450f, -117.19230f,  -96.93230f}}, 20.08315f},
        {-12.0f, 70.0f, -28.47669f, {{-50.14808f, -55.22562f,  -66.67916f,  -65.69077f,  -79.89648f,  -74.24577f}},  4.74979f},
        { -4.0f,  0.0f,  -2.99454f, {{-50.46509f, -73.13351f,  -84.26101f,  -75.21429f, -101.31319f,  -94.80117f}}, 20.57638f},
        { -4.0f, 70.0f, -26.71377f, {{-55.28648f, -55.97967f,  -70.44998f,  -70.71733f,  -78.73829f,  -82.01460f}},  0.68515f}
    }};
    std::array<OptoHarmonicMeasurement, rows.size()> measured{};
    float worstFundamentalError = 0.0f;
    float worstHarmonicError = 0.0f;
    float worstCompressedHarmonicError = 0.0f;
    float worstEvenOddError = 0.0f;
    for (size_t row = 0; row < rows.size(); ++row)
    {
        measured[row] = measureOptoHarmonics(
            rows[row].inputDbfs, rows[row].peakReduction);
        for (size_t harmonic = 0; harmonic < rows[row].reference.size(); ++harmonic)
        {
            if (rows[row].referenceFundamentalDbfs
                    + rows[row].reference[harmonic] <= -100.0f)
                continue;
            const float error = std::abs(
                measured[row].harmonicsDbc[harmonic] - rows[row].reference[harmonic]);
            worstHarmonicError = std::max(worstHarmonicError, error);
            if (rows[row].peakReduction > 0.0f)
                worstCompressedHarmonicError = std::max(
                    worstCompressedHarmonicError, error);
        }
        worstEvenOddError = std::max(worstEvenOddError, std::abs(
            measured[row].evenMinusOddDb - rows[row].referenceEvenMinusOdd));
        std::printf("opto harmonics: input %.0f dBFS PR %.1f meter %.6f dB "
                    "H2/H3/H4/H5/H6/H7 ref %.2f/%.2f/%.2f/%.2f/%.2f/%.2f "
                    "measured %.6f/%.6f/%.6f/%.6f/%.6f/%.6f dBc "
                    "even-odd ref %.2f measured %.6f dB\n",
                    rows[row].inputDbfs, rows[row].peakReduction * 0.01f,
                    measured[row].meterDb,
                    rows[row].reference[0], rows[row].reference[1],
                    rows[row].reference[2], rows[row].reference[3],
                    rows[row].reference[4], rows[row].reference[5],
                    measured[row].harmonicsDbc[0], measured[row].harmonicsDbc[1],
                    measured[row].harmonicsDbc[2], measured[row].harmonicsDbc[3],
                    measured[row].harmonicsDbc[4], measured[row].harmonicsDbc[5],
                    rows[row].referenceEvenMinusOdd,
                    measured[row].evenMinusOddDb);
    }
    bool evenOddRegimesHold = true;
    for (size_t level = 0; level < rows.size(); level += 2)
    {
        const float fundamentalReduction = measured[level].fundamentalDbfs
            - measured[level + 1].fundamentalDbfs;
        const float error = fundamentalReduction + measured[level + 1].meterDb;
        worstFundamentalError = std::max(worstFundamentalError, std::abs(error));
        std::printf("opto harmonic fundamental: input %.0f dBFS reduction %.6f dB "
                    "meter %.6f dB error %+.6f dB\n",
                    rows[level].inputDbfs, fundamentalReduction,
                    measured[level + 1].meterDb, error);
        evenOddRegimesHold = evenOddRegimesHold
            && measured[level].evenMinusOddDb > measured[level + 1].evenMinusOddDb
            && measured[level + 1].evenMinusOddDb >= -0.5f
            && measured[level + 1].evenMinusOddDb <= 6.0f;
    }
    std::printf("opto harmonics summary: worst fundamental %.6f dB; "
                "worst all/compressed harmonic %.6f/%.6f dB; "
                "worst even-odd %.6f dB\n",
                worstFundamentalError, worstHarmonicError,
                worstCompressedHarmonicError, worstEvenOddError);
    require(worstFundamentalError < 0.03f,
            "Opto audio reduction follows the cell meter within 0.03 dB");
    // These are actual-AU rows from the frozen 2026-09-28 map at Gain 0.25.
    // The production acceptance bar is 2 dB for every H2-H7 component above
    // -100 dBFS; this core guard uses that same per-harmonic bound.
    requireParity(worstHarmonicError < 2.0f
                && worstCompressedHarmonicError < 2.0f
                && worstEvenOddError < 1.5f
                && evenOddRegimesHold,
            "Opto H2-H5 and even-to-odd balance match all six measured points");

    const auto shallow = measureOptoHarmonics(-14.0f, 50.0f, false, true);
    const float shallowThird = shallow.harmonicsDbc[1] + 58.02146f;
    std::printf("Opto shallow reduction H3 error %+.5f dB\n", shallowThird);
    requireParity(std::abs(shallowThird) < 1.0f,
                  "Opto shallow reduction preserves third harmonic");

    // Separate clean-sine renders at Gain 25, measured from 4 to 5.5 s.
    // Only compare partials above the reference floor of -100 dBFS.
    struct Partial
    {
        float drive, reduction;
        bool limit;
        int harmonic;
        float referenceDbc;
    };
    constexpr Partial partials[] = {
        {-22, 50, false, 3, -57.80538f}, {-22, 50, true, 3, -57.92191f},
        {-22, 70, false, 5, -68.45176f}, {-22, 70, true, 5, -68.18464f},
        { -6, 60, false, 5, -67.20898f}, { -6, 60, true, 5, -67.44466f},
        {-14, 85, true, 3, -53.28348f},
    };
    for (const auto& row : partials)
    {
        const auto tone = measureOptoHarmonics(row.drive, row.reduction, row.limit, true);
        const float error = tone.harmonicsDbc[static_cast<size_t>(row.harmonic - 2)] - row.referenceDbc;
        std::printf("Opto partial %.0f dBFS PR %.0f limit %d H%d error %+.5f dB\n",
                    row.drive, row.reduction, row.limit, row.harmonic, error);
        requireParity(std::abs(error) < 1.0f, "Opto partial stays within 1 dB of its measured level");
    }

    // Separate clean-sine captures at -6 dBFS. At PR 90 in Limit the
    // third harmonic falls below -100 dBFS, so compare the aggregate only.
    for (bool limit : {false, true})
    {
        const auto hot = measureOptoHarmonics(-6.0f, 80.0f, limit, true);
        const auto deep = measureOptoHarmonics(-6.0f, 90.0f, limit, true);
        const float third = hot.harmonicsDbc[1] - (limit ? -58.03404f : -56.30490f);
        const float balance = deep.evenMinusOddDb - (limit ? 10.07733f : 14.12544f);
        std::printf("Opto deep reduction limit %d H3 error %+.5f dB balance error %+.5f dB\n",
                    limit, third, balance);
        requireParity(std::abs(third) < 1.0f && std::abs(balance) < 1.0f,
                      "Opto deep reduction preserves third harmonic and even-to-odd balance");
    }
}

struct OptoCrestResult
{
    float crestDb = 0.0f;
    float reductionDb = 0.0f;
};

enum class OptoCrestStimulus { Sine, Burst, Noise };

OptoCrestResult measureOptoCrestResponse(OptoCrestStimulus stimulus)
{
    constexpr int kSampleRate = 48000;
    constexpr int kBlockSize = 256;
    constexpr int kWarmupSamples = kSampleRate;
    constexpr int kMeasureSamples = 5 * kSampleRate;
    constexpr int kTotalSamples = kWarmupSamples + kMeasureSamples;
    constexpr float kTargetRms = 0.1f;
    std::vector<float> signal(static_cast<size_t>(kTotalSamples));

    uint32_t randomState = 0x6d2b79f5u;
    bool haveSpare = false;
    float spare = 0.0f;
    auto uniform = [&]() {
        randomState ^= randomState << 13;
        randomState ^= randomState >> 17;
        randomState ^= randomState << 5;
        return (static_cast<float>(randomState) + 0.5f) / 4294967296.0f;
    };
    auto gaussian = [&]() {
        if (haveSpare)
        {
            haveSpare = false;
            return spare;
        }
        const float radius = std::sqrt(-2.0f * std::log(std::max(uniform(), 1.0e-12f)));
        const float angle = 2.0f * kPi * uniform();
        spare = radius * std::sin(angle);
        haveSpare = true;
        return radius * std::cos(angle);
    };
    for (int sample = 0; sample < kTotalSamples; ++sample)
    {
        const float sine = std::sin(2.0f * kPi * 1000.0f
                                    * static_cast<float>(sample) / kSampleRate);
        if (stimulus == OptoCrestStimulus::Sine)
            signal[static_cast<size_t>(sample)] = sine;
        else if (stimulus == OptoCrestStimulus::Burst)
            signal[static_cast<size_t>(sample)] = sample % (kSampleRate / 20)
                    < (kSampleRate / 200) ? sine : 0.0f;
        else
            signal[static_cast<size_t>(sample)] = gaussian();
    }
    double inputPower = 0.0;
    for (int sample = kWarmupSamples; sample < kTotalSamples; ++sample)
        inputPower += static_cast<double>(signal[static_cast<size_t>(sample)])
            * signal[static_cast<size_t>(sample)];
    const float inputRms = static_cast<float>(std::sqrt(inputPower / kMeasureSamples));
    const float normalisation = kTargetRms / std::max(inputRms, 1.0e-12f);
    float peak = 0.0f;
    for (auto& value : signal)
    {
        value *= normalisation;
        peak = std::max(peak, std::abs(value));
    }

    MultiCompDSP control;
    MultiCompDSP active;
    prepareOptoDynamicsDsp(control, 0.0f);
    prepareOptoDynamicsDsp(active, 70.0f);
    std::array<float, kBlockSize> controlOutput{};
    std::array<float, kBlockSize> activeOutput{};
    double controlPower = 0.0;
    double activePower = 0.0;
    for (int blockStart = 0; blockStart < kTotalSamples; blockStart += kBlockSize)
    {
        const int count = std::min(kBlockSize, kTotalSamples - blockStart);
        const float* inputs[] = {signal.data() + blockStart};
        float* controlOutputs[] = {controlOutput.data()};
        float* activeOutputs[] = {activeOutput.data()};
        control.processBlock(inputs, controlOutputs, 1, count);
        active.processBlock(inputs, activeOutputs, 1, count);
        for (int i = 0; i < count; ++i)
            if (blockStart + i >= kWarmupSamples)
            {
                controlPower += static_cast<double>(controlOutput[static_cast<size_t>(i)])
                    * controlOutput[static_cast<size_t>(i)];
                activePower += static_cast<double>(activeOutput[static_cast<size_t>(i)])
                    * activeOutput[static_cast<size_t>(i)];
            }
    }
    return {duskaudio::gainToDecibels(peak / kTargetRms),
            10.0f * std::log10(static_cast<float>(controlPower / activePower))};
}

void reportOptoCrestResponse()
{
    const auto sine = measureOptoCrestResponse(OptoCrestStimulus::Sine);
    const auto burst = measureOptoCrestResponse(OptoCrestStimulus::Burst);
    const auto noise = measureOptoCrestResponse(OptoCrestStimulus::Noise);
    std::printf("opto crest response: sine crest %.6f GR %.6f dB\n",
                sine.crestDb, sine.reductionDb);
    std::printf("opto crest response: burst crest %.6f GR %.6f excess %+.6f dB\n",
                burst.crestDb, burst.reductionDb, burst.reductionDb - sine.reductionDb);
    std::printf("opto crest response: noise crest %.6f GR %.6f excess %+.6f dB\n",
                noise.crestDb, noise.reductionDb, noise.reductionDb - sine.reductionDb);
}

OptoCrestResult measureOptoCrestSweepPoint(int burstSamples, float* rightReductionDb = nullptr)
{
    // Identical to the reference extraction: constant -24 dBFS RMS, 1 kHz
    // bursts every 50 ms, settled over seconds 5.0-7.5. The result reads the
    // left channel; `rightReductionDb`, when given, receives the right's.
    constexpr int kSampleRate = 48000;
    constexpr int kBlockSize = 256;
    constexpr int kPeriodSamples = 50 * kSampleRate / 1000;
    constexpr int kMeasureStart = 5 * kSampleRate;
    constexpr int kMeasureSamples = 5 * kSampleRate / 2;
    constexpr int kTotalSamples = kMeasureStart + kMeasureSamples;
    constexpr float kTargetRms = 0.0630957344f;
    std::vector<float> signal(static_cast<size_t>(kTotalSamples));
    for (int sample = 0; sample < kTotalSamples; ++sample)
        if (sample % kPeriodSamples < burstSamples)
            signal[static_cast<size_t>(sample)] = std::sin(
                2.0f * kPi * 1000.0f * static_cast<float>(sample) / kSampleRate);

    double inputPower = 0.0;
    for (int sample = kMeasureStart; sample < kTotalSamples; ++sample)
        inputPower += static_cast<double>(signal[static_cast<size_t>(sample)])
            * signal[static_cast<size_t>(sample)];
    const float inputRms = static_cast<float>(
        std::sqrt(inputPower / kMeasureSamples));
    const float normalisation = kTargetRms / std::max(inputRms, 1.0e-12f);
    float peak = 0.0f;
    for (auto& value : signal)
    {
        value *= normalisation;
        peak = std::max(peak, std::abs(value));
    }

    MultiCompDSP control;
    MultiCompDSP active;
    prepareOptoDynamicsDsp(control, 0.0f);
    prepareOptoDynamicsDsp(active, 70.0f);
    control.setParameter(MultiCompDSP::Parameter::OptoGain, 32.1869f);
    active.setParameter(MultiCompDSP::Parameter::OptoGain, 32.1869f);
    std::array<float, kBlockSize> controlLeft{}, controlRight{};
    std::array<float, kBlockSize> activeLeft{}, activeRight{};
    double controlPower = 0.0;
    double activePower = 0.0;
    double controlPowerRight = 0.0;
    double activePowerRight = 0.0;
    for (int blockStart = 0; blockStart < kTotalSamples; blockStart += kBlockSize)
    {
        const int count = std::min(kBlockSize, kTotalSamples - blockStart);
        const float* inputs[] = {signal.data() + blockStart,
                                 signal.data() + blockStart};
        float* controlOutputs[] = {controlLeft.data(), controlRight.data()};
        float* activeOutputs[] = {activeLeft.data(), activeRight.data()};
        control.processBlock(inputs, controlOutputs, 2, count);
        active.processBlock(inputs, activeOutputs, 2, count);
        for (int i = 0; i < count; ++i)
        {
            const int sample = blockStart + i;
            if (sample < kMeasureStart) continue;
            controlPower += static_cast<double>(controlLeft[static_cast<size_t>(i)])
                * controlLeft[static_cast<size_t>(i)];
            activePower += static_cast<double>(activeLeft[static_cast<size_t>(i)])
                * activeLeft[static_cast<size_t>(i)];
            controlPowerRight += static_cast<double>(controlRight[static_cast<size_t>(i)])
                * controlRight[static_cast<size_t>(i)];
            activePowerRight += static_cast<double>(activeRight[static_cast<size_t>(i)])
                * activeRight[static_cast<size_t>(i)];
        }
    }
    if (rightReductionDb != nullptr)
        *rightReductionDb = 10.0f * std::log10(static_cast<float>(controlPowerRight / activePowerRight));
    return {duskaudio::gainToDecibels(peak / kTargetRms),
            10.0f * std::log10(static_cast<float>(controlPower / activePower))};
}

void testOptoCrestSweep()
{
    constexpr std::array<int, 4> burstSamples{{2400, 144, 48, 17}};
    constexpr std::array<float, 4> referenceCrestDb{{3.0103f, 15.2288f,
                                                      20.0000f, 23.7901f}};
    constexpr std::array<float, 4> referenceGrDb{{10.192f, 14.070f,
                                                   11.328f, 8.520f}};
    constexpr size_t kHeldOutRow = 2;
    // Both channels carry the identical signal, so the linked pair must reduce them alike (2026-11-03: the right
    // channel is read too). kLinkSymmetryDb is the file's dual-mono identity bound
    // (testOptoInternalStereoLinkUsesSignedMaximum); main 92e1e201 reads R - L = 0 exactly on all four rows.
    constexpr float kLinkSymmetryDb = 1.0e-4f;
    float worstSymmetryDb = 0.0f;
    std::array<OptoCrestResult, burstSamples.size()> measured{};
    float fittedSquaredError = 0.0f;
    float fittedWorstError = 0.0f;
    float heldOutError = 0.0f;
    bool finiteAndCorrectCrest = true;
    for (size_t row = 0; row < burstSamples.size(); ++row)
    {
        float rightReductionDb = 0.0f;
        measured[row] = measureOptoCrestSweepPoint(burstSamples[row], &rightReductionDb);
        const float delta = measured[row].reductionDb - referenceGrDb[row];
        std::printf("opto crest sweep: crest %.6f dB reference %.3f dB "
                    "measured %.6f dB delta %+.6f dB%s\n",
                    measured[row].crestDb, referenceGrDb[row],
                    measured[row].reductionDb, delta,
                    row == kHeldOutRow ? " (held out)" : "");
        const float symmetryDb = rightReductionDb - measured[row].reductionDb;
        std::printf("opto crest sweep right channel: crest %.6f dB R GR %.6f dB R-L %+.9f dB (symmetry bound %.1e)\n",
                    measured[row].crestDb, rightReductionDb, symmetryDb, static_cast<double>(kLinkSymmetryDb));
        worstSymmetryDb = std::max(worstSymmetryDb,
                                   std::isfinite(symmetryDb) ? std::abs(symmetryDb)
                                                             : std::numeric_limits<float>::infinity());
        finiteAndCorrectCrest = finiteAndCorrectCrest
            && std::isfinite(measured[row].reductionDb)
            && std::abs(measured[row].crestDb - referenceCrestDb[row]) < 0.02f;
        if (row == kHeldOutRow)
            heldOutError = delta;
        else
        {
            fittedSquaredError += delta * delta;
            fittedWorstError = std::max(fittedWorstError, std::abs(delta));
        }
    }
    const float fittedRmsError = std::sqrt(fittedSquaredError / 3.0f);
    const bool nonMonotonicShape = measured[1].reductionDb > measured[0].reductionDb
        && measured[2].reductionDb < measured[1].reductionDb
        && measured[3].reductionDb < measured[2].reductionDb;
    std::printf("opto crest sweep summary: fitted 3.0/15.2/23.8 dB crest "
                "RMS %.6f dB worst %.6f dB; held-out 20.0 dB crest "
                "delta %+.6f dB\n",
                fittedRmsError, fittedWorstError, heldOutError);
    // With the fixed panel cap the fitted RMS was 0.905 dB. With capacity
    // varying with trap occupancy it is 0.685 dB, with -0.869 dB on the
    // held-out row. Keep the separate burst-rate and isolated-onset checks.
    require(finiteAndCorrectCrest && nonMonotonicShape
                && fittedRmsError < 0.85f && fittedWorstError < 1.40f
                && std::abs(heldOutError) < 1.10f,
            "Opto linked-stereo crest sweep preserves its measured shape and bounded residual");
    require(worstSymmetryDb < kLinkSymmetryDb,
            "Opto linked-stereo crest sweep reduces both channels of an identical signal alike");
}

constexpr std::array<int, 7> kOptoShortEventTraceOffsets{{
    0, 48, 96, 192, 384, 768, 1536}};

std::array<float, kOptoShortEventTraceOffsets.size()>
measureOptoShortEventTrace(int eventSamples, float peakDbfs,
                           float preEventFloorDbfs = -200.0f,
                           int repeatGapSamples = 0,
                           float repeatGapFloorDbfs = -200.0f,
                           int oversamplingSetting = kOversampling2xSetting,
                           float firstLobeSign = 0.0f,
                           bool reverseSecondLobe = false)
{
    // One event from reset, immediately followed by a -48 dBFS probe. The
    // matched PR=0 control removes Gain/output-stage response; one complete
    // 1 kHz cycle at probe start measures retained cell charge without
    // averaging it into the subsequent release.
    // Static storage lets MSVC use these inside the captureless lambda below.
    static constexpr int kSampleRate = 48000;
    constexpr int kBlockSize = 256;
    constexpr int kEventStart = kSampleRate / 10;
    static constexpr int kProbeSamples = kSampleRate / 1000;
    const int secondEventStart = repeatGapSamples > 0
        ? kEventStart + eventSamples + repeatGapSamples : kEventStart;
    const int eventEnd = secondEventStart + eventSamples;
    MultiCompDSP control;
    MultiCompDSP active;
    prepareOptoDynamicsDsp(control, 0.0f, oversamplingSetting);
    prepareOptoDynamicsDsp(active, 70.0f, oversamplingSetting);
    control.setParameter(MultiCompDSP::Parameter::OptoGain, 23.754f);
    active.setParameter(MultiCompDSP::Parameter::OptoGain, 23.754f);
    const bool polarityProbe = firstLobeSign != 0.0f;
    if (polarityProbe)
    {
        constexpr float gain = 23.7548828125f;
        control.setParameter(MultiCompDSP::Parameter::OptoGain, gain);
        active.setParameter(MultiCompDSP::Parameter::OptoGain, gain);
        active.setParameter(MultiCompDSP::Parameter::OptoPeakReduction, 70.001220703125f);
        control.setHostLatencyPadding(true);
        active.setHostLatencyPadding(true);
    }
    const int latency = polarityProbe ? control.getHostLatencySamples() : control.getLatencySamples();
    const int tailSamples = latency + kOptoShortEventTraceOffsets.back()
        + kProbeSamples;
    const int totalSamples = eventEnd + tailSamples;
    const float eventAmplitude = duskaudio::decibelsToGain(peakDbfs);
    const float probeAmplitude = duskaudio::decibelsToGain(-48.0f);
    const float preEventAmplitude = preEventFloorDbfs > -190.0f
        ? duskaudio::decibelsToGain(preEventFloorDbfs) : 0.0f;
    const float repeatGapAmplitude = repeatGapFloorDbfs > -190.0f
        ? duskaudio::decibelsToGain(repeatGapFloorDbfs) : 0.0f;
    std::vector<float> input(static_cast<size_t>(totalSamples));
    for (int sample = 0; sample < totalSamples; ++sample)
    {
        const float amplitude = sample < kEventStart ? preEventAmplitude
            : sample < kEventStart + eventSamples ? eventAmplitude
            : sample < secondEventStart ? repeatGapAmplitude
            : sample < eventEnd ? eventAmplitude : probeAmplitude;
        input[static_cast<size_t>(sample)] = amplitude * std::sin(
            2.0f * kPi * 1000.0f * static_cast<float>(sample) / kSampleRate);
    }
    if (polarityProbe)
    {
        const int lobeSamples = eventSamples / 2;
        for (int i = 0; i < lobeSamples; ++i)
        {
            const double lobe = std::sin(3.14159265358979323846 * i / lobeSamples);
            const float wave = firstLobeSign * static_cast<float>(eventAmplitude * lobe * lobe);
            input[static_cast<size_t>(kEventStart + i)] = wave;
            input[static_cast<size_t>(kEventStart + lobeSamples + i)] = reverseSecondLobe ? -wave : wave;
        }
    }

    std::vector<float> controlOutput(static_cast<size_t>(totalSamples));
    std::vector<float> activeOutput(static_cast<size_t>(totalSamples));
    std::array<float, kBlockSize> controlBlock{};
    std::array<float, kBlockSize> activeBlock{};
    std::array<float, kBlockSize> rightBlock{};
    for (int blockStart = 0; blockStart < totalSamples; blockStart += kBlockSize)
    {
        const int count = std::min(kBlockSize, totalSamples - blockStart);
        const float* inputs[] = {input.data() + blockStart, input.data() + blockStart};
        float* controlOutputs[] = {controlBlock.data(), rightBlock.data()};
        float* activeOutputs[] = {activeBlock.data(), rightBlock.data()};
        const int channels = polarityProbe ? 2 : 1;
        control.processBlock(inputs, controlOutputs, channels, count);
        active.processBlock(inputs, activeOutputs, channels, count);
        std::copy_n(controlBlock.data(), count, controlOutput.data() + blockStart);
        std::copy_n(activeBlock.data(), count, activeOutput.data() + blockStart);
    }

    const int probeStart = eventEnd + latency;
    const auto fundamentalAmplitude = [](const std::vector<float>& output,
                                         int start) {
        double sine = 0.0;
        double cosine = 0.0;
        for (int i = 0; i < kProbeSamples; ++i)
        {
            const double phase = 2.0 * static_cast<double>(kPi) * 1000.0
                * static_cast<double>(start + i) / kSampleRate;
            sine += output[static_cast<size_t>(start + i)] * std::sin(phase);
            cosine += output[static_cast<size_t>(start + i)] * std::cos(phase);
        }
        return 2.0 / kProbeSamples * std::hypot(sine, cosine);
    };
    std::array<float, kOptoShortEventTraceOffsets.size()> trace{};
    for (size_t i = 0; i < trace.size(); ++i)
    {
        const int start = probeStart + kOptoShortEventTraceOffsets[i];
        trace[i] = 20.0f * std::log10(static_cast<float>(
            fundamentalAmplitude(controlOutput, start)
            / fundamentalAmplitude(activeOutput, start)));
    }
    return trace;
}

bool reportOptoAdjacentLobePolarity()
{
    // Average the two first-lobe signs. The second hot lobe is the only
    // part of the stimulus whose polarity changes within each pair.
    // UADx LA-2A, Dec 10 capture, Compress, PR 70, offsets 0/1/2 ms.
    constexpr std::array<double, 3> reference{{1.793, 0.436, 0.019}};
    std::array<double, reference.size()> contrast{};
    for (float sign : {1.0f, -1.0f})
    {
        const auto same = measureOptoShortEventTrace(48, -0.25f, -200.0f, 0, -200.0f,
            kOversampling2xSetting, sign, false);
        const auto opposite = measureOptoShortEventTrace(48, -0.25f, -200.0f, 0, -200.0f,
            kOversampling2xSetting, sign, true);
        for (size_t i = 0; i < contrast.size(); ++i)
            contrast[i] += 0.5 * (opposite[i] - same[i]);
    }
    for (size_t i = 0; i < contrast.size(); ++i)
    {
        const double error = reference[i] - contrast[i];
        std::printf("Opto adjacent-lobe polarity (report only): +%zu ms UADx %+.3f dB "
                    "MC-2 %+.3f dB residual %+.3f dB\n", i, reference[i], contrast[i], error);
    }
    const bool withinTarget = std::abs(reference[0] - contrast[0]) <= 0.5
        && std::abs(reference[1] - contrast[1]) < 1.0
        && std::abs(reference[2] - contrast[2]) < 1.0;
    std::printf("Opto adjacent-lobe polarity (report only): %s (0.5 dB at event end, 1 dB in recovery)\n",
                withinTarget ? "PASS" : "FAIL");
    return withinTarget;
}

void testOptoNoiseFloorDoesNotPrechargeEvent()
{
    const float silent = measureOptoShortEventTrace(48, -4.0f)[0];
    const float floored = measureOptoShortEventTrace(48, -4.0f, -90.0f)[0];
    const float delta = floored - silent;
    std::printf("opto pre-event floor: silence %.6f dB -90 dBFS %.6f dB "
                "delta %+.6f dB\n", silent, floored, delta);
    require(std::abs(delta) < 0.10f,
            "Opto sub-audible input floor does not precharge a later event");
}

void testOptoEventChargeHasNoAbsoluteFloorCliff()
{
    constexpr std::array<std::array<float, 2>, 3> bedPairs{{
        {{-45.0f, -43.0f}}, {{-63.0f, -61.0f}}, {{-79.0f, -77.0f}}
    }};
    float worstDelta = 0.0f;
    for (const auto& pair : bedPairs)
    {
        const float lower = measureOptoShortEventTrace(
            48, -4.0f, pair[0])[0];
        const float upper = measureOptoShortEventTrace(
            48, -4.0f, pair[1])[0];
        const float delta = upper - lower;
        worstDelta = std::max(worstDelta, std::abs(delta));
        std::printf("opto event floor boundary: %.0f dBFS bed %.6f dB %.0f "
                    "dBFS bed %.6f dB delta %+.6f dB\n",
                    pair[0], lower, pair[1], upper, delta);
    }
    require(worstDelta < 0.50f,
            "Opto event charge has no cliff at the detector support floor");
}

void testOptoNoiseFloorDoesNotPrechargeRepeatedEvent()
{
    constexpr int kGapSamples = 50 * 48000 / 1000;
    const float silent = measureOptoShortEventTrace(
        48, -4.0f, -200.0f, kGapSamples, -200.0f)[0];
    const float floored = measureOptoShortEventTrace(
        48, -4.0f, -200.0f, kGapSamples, -90.0f)[0];
    const float delta = floored - silent;
    std::printf("opto inter-event floor: silence %.6f dB -90 dBFS %.6f dB "
                "delta %+.6f dB\n", silent, floored, delta);
    require(std::abs(delta) < 0.10f,
            "Opto sub-audible gap does not precharge a repeated event");
}

enum class OptoFloorCondition { Silence, DecayingTail, Hum };

float measureOptoEventChargeAfterFloor(OptoFloorCondition condition,
                                       float humPhase = 0.0f)
{
    constexpr int kSampleRate = 48000;
    constexpr int kInitialEventSamples = kSampleRate / 10;
    constexpr int kGapSamples = 2 * kSampleRate;
    constexpr int kTailSamples = kSampleRate / 10;
    constexpr int kTestEventSamples = kSampleRate / 1000;
    duskaudio::MultiCompModes modes;
    duskaudio::MultiCompParameterState parameters;
    parameters.optoPeakReduction.store(70.0f, std::memory_order_relaxed);
    parameters.optoGain.store(
        duskaudio::kOptoGainUnityKnob, std::memory_order_relaxed);
    parameters.noiseEnable.store(false, std::memory_order_relaxed);
    modes.prepare(kSampleRate, 1, 1);
    for (int sample = 0; sample < kInitialEventSamples; ++sample)
    {
        const float input = duskaudio::decibelsToGain(-6.0f) * std::sin(
            2.0f * kPi * 1000.0f * static_cast<float>(sample) / kSampleRate);
        modes.process(duskaudio::MultiCompMode::Opto,
                      input, 0, input, parameters);
    }
    for (int sample = 0; sample < kGapSamples; ++sample)
    {
        float input = 0.0f;
        if (condition == OptoFloorCondition::DecayingTail)
        {
            const float levelDb = sample < kTailSamples
                ? -40.0f - 50.0f * static_cast<float>(sample)
                    / static_cast<float>(kTailSamples)
                : -90.0f;
            input = duskaudio::decibelsToGain(levelDb) * std::sin(
                2.0f * kPi * 1000.0f * static_cast<float>(sample)
                    / kSampleRate);
        }
        else if (condition == OptoFloorCondition::Hum)
            input = duskaudio::decibelsToGain(-50.0f) * std::sin(
                2.0f * kPi * 60.0f * static_cast<float>(sample) / kSampleRate
                    + humPhase);
        modes.process(duskaudio::MultiCompMode::Opto,
                      input, 0, input, parameters);
    }
    const float reductionBefore
        = -modes.gainReduction(duskaudio::MultiCompMode::Opto, 0);
    for (int sample = 0; sample < kTestEventSamples; ++sample)
    {
        const float input = duskaudio::decibelsToGain(-4.0f) * std::sin(
            2.0f * kPi * 1000.0f * static_cast<float>(sample) / kSampleRate);
        modes.process(duskaudio::MultiCompMode::Opto,
                      input, 0, input, parameters);
    }
    return -modes.gainReduction(duskaudio::MultiCompMode::Opto, 0)
        - reductionBefore;
}

void testOptoFloorHistoryDoesNotChangeEventCharge()
{
    const float silent = measureOptoEventChargeAfterFloor(
        OptoFloorCondition::Silence);
    const float decaying = measureOptoEventChargeAfterFloor(
        OptoFloorCondition::DecayingTail);
    float minimumHum = std::numeric_limits<float>::infinity();
    float maximumHum = -std::numeric_limits<float>::infinity();
    for (int phase = 0; phase < 16; ++phase)
    {
        const float charge = measureOptoEventChargeAfterFloor(
            OptoFloorCondition::Hum,
            2.0f * kPi * static_cast<float>(phase) / 16.0f);
        minimumHum = std::min(minimumHum, charge);
        maximumHum = std::max(maximumHum, charge);
    }
    std::printf("opto floor history: silence %.6f dB decaying-tail %.6f dB "
                "delta %+.6f dB; 60 Hz phase range %.6f..%.6f dB "
                "spread %.6f dB\n",
                silent, decaying, decaying - silent,
                minimumHum, maximumHum, maximumHum - minimumHum);
    require(std::abs(decaying - silent) < 0.50f
                && maximumHum - minimumHum < 0.50f,
            "Opto floor history and hum phase do not change event charge");
}

void testOptoTrueSilenceRetainsExposureForRelease()
{
    constexpr int kSampleRate = 48000;
    constexpr int kExposureSamples = kSampleRate / 10;
    constexpr int kReleaseSamples = kSampleRate / 100;
    duskaudio::MultiCompModes modes;
    duskaudio::MultiCompParameterState parameters;
    parameters.optoPeakReduction.store(70.0f, std::memory_order_relaxed);
    parameters.optoGain.store(duskaudio::kOptoGainUnityKnob, std::memory_order_relaxed);
    parameters.noiseEnable.store(false, std::memory_order_relaxed);
    modes.prepare(kSampleRate, 1, 1);
    for (int sample = 0; sample < kExposureSamples; ++sample)
    {
        const float input = duskaudio::decibelsToGain(-6.0f) * std::sin(
            2.0f * kPi * 1000.0f * static_cast<float>(sample) / kSampleRate);
        modes.process(duskaudio::MultiCompMode::Opto, input, 0, input, parameters);
    }
    const float initialReduction = -modes.gainReduction(duskaudio::MultiCompMode::Opto, 0);
    for (int sample = 0; sample < kReleaseSamples; ++sample)
        modes.process(duskaudio::MultiCompMode::Opto, 0.0f, 0, 0.0f, parameters);
    const float retainedReduction = -modes.gainReduction(duskaudio::MultiCompMode::Opto, 0);
    const float retainedFraction = retainedReduction
        / std::max(initialReduction, 1.0e-6f);
    std::printf("opto true-silence release: initial %.6f dB retained@10ms "
                "%.6f dB fraction %.6f\n",
                initialReduction, retainedReduction, retainedFraction);
    require(initialReduction > 10.0f && retainedFraction > 0.85f,
            "Opto exact-silence release retains the preceding event exposure");
}

void testOptoShortEventCharge()
{
    constexpr std::array<int, 4> durations{{17, 48, 144, 480}};
    constexpr std::array<float, 4> peaksDbfs{{-12.0f, -8.0f, -4.0f, -0.25f}};
    constexpr std::array<std::array<float, 4>, 4> reference{{
        {{6.92236f, 8.13157f, 8.82621f, 8.69921f}},
        {{9.55162f, 10.59441f, 11.62389f, 12.72483f}},
        {{13.34629f, 15.57380f, 17.44177f, 18.84350f}},
        {{15.07678f, 17.90595f, 20.62950f, 23.07068f}}
    }};
    // These checkerboard points are excluded from the fitted summary so a
    // charge-law change must generalise across both duration and amplitude.
    constexpr std::array<std::array<bool, 4>, 4> heldOut{{
        {{false, false, false, true}},
        {{false, true, false, false}},
        {{false, false, true, false}},
        {{true, false, false, false}}
    }};
    float fittedSquaredError = 0.0f;
    float fittedWorstError = 0.0f;
    float heldOutSquaredError = 0.0f;
    float heldOutWorstError = 0.0f;
    int fittedCount = 0;
    int heldOutCount = 0;
    for (size_t duration = 0; duration < durations.size(); ++duration)
        for (size_t peak = 0; peak < peaksDbfs.size(); ++peak)
        {
            const float measured = measureOptoShortEventTrace(
                durations[duration], peaksDbfs[peak])[0];
            const float delta = measured - reference[duration][peak];
            std::printf("opto short-event charge: %.3f ms peak %.2f dBFS "
                        "reference %.5f dB measured %.6f dB delta %+.6f dB%s\n",
                        1000.0f * durations[duration] / 48000.0f,
                        peaksDbfs[peak], reference[duration][peak], measured,
                        delta, heldOut[duration][peak] ? " (held out)" : "");
            if (heldOut[duration][peak])
            {
                heldOutSquaredError += delta * delta;
                heldOutWorstError = std::max(heldOutWorstError, std::abs(delta));
                ++heldOutCount;
            }
            else
            {
                fittedSquaredError += delta * delta;
                fittedWorstError = std::max(fittedWorstError, std::abs(delta));
                ++fittedCount;
            }
        }
    const float fittedRms = std::sqrt(fittedSquaredError / fittedCount);
    const float heldOutRms = std::sqrt(heldOutSquaredError / heldOutCount);
    std::printf("opto short-event charge summary: fitted RMS %.6f dB worst %.6f dB; "
                "held-out RMS %.6f dB worst %.6f dB\n",
                fittedRms, fittedWorstError, heldOutRms, heldOutWorstError);
    require(fittedRms < 0.42f && fittedWorstError < 0.75f
                && heldOutRms < 0.50f && heldOutWorstError < 0.75f,
            "Opto nonlinear charge law matches isolated duration/amplitude grid");
}

void testOptoHalfCycleRecovery()
{
    // UADx LA-2A AU, 48 kHz mono Compress, PR 70. Follow one bright
    // half-cycle with a -48 dBFS probe, relative to a PR 0 control.
    // The peak reduction arrives after the first probe cycle. Checking
    // only the event end misses the delayed charge.
    constexpr std::array<double, kOptoShortEventTraceOffsets.size()> reference{{
        9.17857, 10.92863, 10.81747, 9.98768, 8.03054, 5.24591, 2.78338
    }};
    const auto measured = measureOptoShortEventTrace(24, -0.25f);
    for (size_t i = 0; i < measured.size(); ++i)
    {
        const double error = measured[i] - reference[i];
        std::printf("Opto half-cycle recovery: +%d samples reference %.5f measured %.5f error %+.5f dB\n",
                    kOptoShortEventTraceOffsets[i], reference[i], measured[i], error);
        require(std::abs(error) < 1.0, "Opto half-cycle recovery stays within 1 dB of the reference");
    }
}

void testOptoHighDrivePolarity()
{
    // Mono, 48 kHz, Compress, Gain 10. One cycle per measurement, relative
    // to the same input at PR 0 to cancel the output stage and probe level.
    constexpr int start = 4800;
    constexpr int period = 48;
    static constexpr int block = 128;
    const double probe = std::pow(10.0, -48.0 / 20.0);
    const auto render = [&](float pr, int polarity, int burst, int probeSign, double peakDbfs, int oversampling)
    {
        const double amplitude = std::pow(10.0, peakDbfs / 20.0);
        MultiCompDSP dsp;
        prepareOptoDynamicsDsp(dsp, pr, oversampling);
        dsp.setParameter(MultiCompDSP::Parameter::OptoGain, 10.0f);
        const int first = start + burst + dsp.getLatencySamples();
        std::vector<float> output(static_cast<size_t>(first + 33 * period));
        for (int pos = 0; pos < static_cast<int>(output.size()); pos += block)
        {
            float input[block]{};
            const int count = std::min(block, static_cast<int>(output.size()) - pos);
            for (int i = 0; i < count; ++i)
            {
                const int t = pos + i - start;
                if (t < 0) continue;
                const double level = burst && t >= burst ? probeSign * probe : polarity * amplitude;
                input[i] = static_cast<float>(level * std::sin(2.0 * kPi * t / period));
            }
            const float* in[]{input};
            float* out[]{output.data() + pos};
            dsp.processBlock(in, out, 1, count);
        }
        output.erase(output.begin(), output.begin() + first);
        return output;
    };
    double worst = 0.0;
    const auto check = [&](int polarity, int burst, const auto& offsets, const auto& reference,
                           float pr = 100.0f, double peakDbfs = -0.25, int oversampling = kOversampling2xSetting)
    {
        const auto measure = [&](float reduction)
        {
            auto y = render(reduction, polarity, burst, 1, peakDbfs, oversampling);
            if (burst)
            {
                // Invert only the quiet tail to cancel ringing from the burst.
                const auto opposite = render(reduction, polarity, burst, -1, peakDbfs, oversampling);
                for (size_t i = 0; i < y.size(); ++i)
                    y[i] = (y[i] - opposite[i]) * 0.5f;
            }
            return y;
        };
        const auto control = measure(0.0f);
        const auto active = measure(pr);
        for (size_t j = 0; j < std::size(offsets); ++j)
        {
            const auto fundamental = [&](const auto& y)
            {
                double sine = 0.0, cosine = 0.0;
                for (int i = 0; i < period; ++i)
                {
                    const double sample = y[static_cast<size_t>(offsets[j] * period + i)];
                    const double phase = 2.0 * kPi * i / period;
                    sine += sample * std::sin(phase);
                    cosine += sample * std::cos(phase);
                }
                return std::hypot(sine, cosine);
            };
            const double gr = 20.0 * std::log10(fundamental(control) / fundamental(active));
            const double error = gr - reference[j];
            std::printf("Opto high drive PR %g sign %d burst %d at %d ms GR %.4f error %+.4f dB peak %.2f dBFS %dx\n",
                        pr, polarity, burst, offsets[j], gr, error, peakDbfs, 1 << oversampling);
            worst = std::isfinite(error) ? std::max(worst, std::abs(error)) : std::numeric_limits<double>::infinity();
        }
    };
    constexpr int attack[]{0, 1, 2, 3, 4, 7, 10, 15};
    constexpr double negative[]{9.91, 13.30, 14.03, 14.36, 15.10, 18.31, 22.55, 27.36};
    constexpr double positive[]{13.39, 18.74, 21.44, 23.16, 24.45, 27.07, 28.75, 30.54};
    check(-1, 0, attack, negative);
    check(1, 0, attack, positive);
    constexpr int recovery[]{0, 1, 2, 4, 8, 16, 32};
    constexpr double after32[]{13.36, 13.93, 13.46, 12.29, 10.14, 6.97, 4.01};
    constexpr double after36[]{12.98, 12.27, 11.65, 10.51, 8.53, 5.69, 3.17};
    check(1, 32, recovery, after32);
    check(1, 36, recovery, after36);
    check(1, 36, recovery, after36, 100.0f, -0.25, kOversamplingOffSetting);
    // At intermediate settings a partial second swing leaves a strong
    // residual. Check both polarities and a longer, nearly balanced burst.
    constexpr double pr70Positive[]{10.0945, 11.3018, 11.0178, 10.0474, 8.0912, 5.3131, 2.8479};
    constexpr double pr70After36[]{12.9244, 13.1063, 12.6090, 11.4480, 9.3738, 6.3575, 3.5436};
    constexpr double pr70After38[]{13.3649, 13.1897, 12.6312, 11.4563, 9.3874, 6.3794, 3.5700};
    constexpr double pr80Negative[]{10.5446, 11.9432, 12.1034, 11.2648, 9.1963, 6.1678, 3.3687};
    constexpr double pr80Balanced[]{13.7323, 14.6582, 14.2207, 13.0858, 10.8835, 7.5956, 4.3644};
    check(1, 30, recovery, pr70Positive, 70.0f);
    check(1, 36, recovery, pr70After36, 70.0f);
    check(1, 38, recovery, pr70After38, 70.0f);
    check(-1, 32, recovery, pr80Negative, 80.0f);
    check(1, 36, recovery, pr80Balanced, 80.0f);
    // Independent differential captures as the second and third lobes
    // enter the detector. Keep the seven recovery windows separate.
    check(1, 24, recovery, std::array{9.6460, 11.1059, 11.4245, 10.6909, 8.6734, 5.7433, 3.0896}, 80.0f);
    check(1, 34, recovery, std::array{12.8379, 14.0274, 13.7191, 12.6696, 10.4888, 7.2512, 4.1118}, 80.0f);
    check(1, 40, recovery, std::array{14.7737, 14.7207, 14.1605, 12.9405, 10.7605, 7.5204, 4.3422}, 80.0f);
    check(1, 42, recovery, std::array{14.9633, 15.4650, 14.9696, 13.7787, 11.5436, 8.1827, 4.7978}, 100.0f);
    check(1, 48, recovery, std::array{14.7191, 15.4863, 15.0870, 13.9723, 11.7256, 8.3360, 4.9024}, 100.0f);
    check(1, 56, recovery, std::array{15.7809, 16.2565, 15.7266, 14.5134, 12.2452, 8.8058, 5.2589}, 100.0f);
    check(1, 72, recovery, std::array{16.2114, 15.5345, 14.8752, 13.6324, 11.4466, 8.1695, 4.9463}, 100.0f);
    check(1, 44, recovery, std::array{13.4492, 12.8193, 12.2001, 11.0369, 9.0169, 6.1004, 3.4095}, 90.0f);
    check(-1, 40, recovery, std::array{12.7278, 13.5814, 13.5700, 12.6138, 10.4480, 7.2189, 4.0910}, 92.0f);
    check(-1, 56, recovery, std::array{13.2152, 13.8261, 13.7296, 12.7399, 10.5693, 7.3362, 4.1875}, 92.0f);
    check(-1, 38, recovery, std::array{10.4965, 11.3442, 11.6991, 11.1089, 9.0870, 6.0797, 3.3214});
    check(-1, 56, recovery, std::array{10.9333, 11.4758, 11.7589, 11.0743, 9.0559, 6.0742, 3.3292});
    check(-1, 72, recovery, std::array{11.1669, 11.6321, 11.9121, 11.6278, 9.6468, 6.5626, 3.8983});
    check(1, 144, recovery, std::array{20.9767, 20.7309, 20.1450, 18.9178, 16.6481, 13.0882, 8.8608});
    check(1, 72, recovery, std::array{15.9200, 15.2491, 14.5920, 13.3596, 11.1887, 7.9457, 4.7205}, 100.0f, -4.0);
    // Negative first swing, then a partial reversal, a full reversal and
    // a third swing. Repeat at lower peaks to separate duration from energy.
    check(-1, 34, recovery, std::array{11.1332, 12.3761, 12.6546, 11.9111, 9.8019, 6.6572, 3.6911}, 88.0f);
    check(-1, 44, recovery, std::array{14.4504, 15.1598, 14.7478, 13.6424, 11.4124, 8.0596, 4.6999}, 90.0f);
    check(-1, 72, recovery, std::array{15.7168, 15.9873, 15.7241, 14.6457, 12.3875, 8.9526, 5.3910}, 85.0f);
    check(-1, 44, recovery, std::array{14.9662, 15.4183, 14.8919, 13.7045, 11.4725, 8.1228, 4.7574}, 87.0f, -1.5);
    check(-1, 40, recovery, std::array{13.4580, 14.2288, 13.8244, 12.7307, 10.5549, 7.3252, 4.1816}, 90.0f, -4.0);
    check(-1, 48, recovery, std::array{13.3577, 13.6000, 13.1344, 11.9852, 9.8714, 6.7735, 3.8258}, 91.0f, -4.0);
    check(-1, 40, recovery, std::array{12.4353, 13.2911, 12.9920, 11.9779, 9.8542, 6.7371, 3.7781}, 92.0f, -4.0);
    check(-1, 56, recovery, std::array{10.7946, 11.4226, 11.3992, 10.5647, 8.5753, 5.7058, 3.1092}, 100.0f, -4.0);
    // Vary the number of swings and the peak independently across the recovery transition.
    check(-1, 35, recovery, std::array{11.1965, 12.3787, 12.2070, 11.2723, 9.2036, 6.1891, 3.4010}, 90.0f, -6.00);
    check(-1, 72, recovery, std::array{13.9550, 14.3140, 14.1358, 13.1347, 10.9548, 7.6956, 4.4816}, 91.0f, -4.00);
    check(-1, 96, recovery, std::array{15.4582, 15.0139, 14.4405, 13.2263, 11.0687, 7.8515, 4.6498}, 92.0f, -4.00);
    check(-1, 120, recovery, std::array{15.9728, 16.0382, 15.5987, 14.4907, 12.2790, 8.9236, 5.4451}, 92.0f, -4.00);
    check(-1, 48, recovery, std::array{12.2395, 12.7345, 12.3239, 11.2392, 9.1853, 6.2080, 3.4461}, 92.5f, -4.00);
    check(-1, 34, recovery, std::array{10.1250, 11.3077, 11.5677, 10.8376, 8.8121, 5.8603, 3.1801}, 93.0f, -4.00);
    check(-1, 72, recovery, std::array{15.4479, 15.7231, 15.4654, 14.3957, 12.1517, 8.7405, 5.2356}, 87.0f, -1.50);
    // Check both sides of the refill transition, including a nearly balanced second cycle.
    check(1, 40, recovery, std::array{14.8351, 14.7955, 14.2375, 13.0143, 10.8312, 7.5798, 4.3828}, 82.0f, -0.25);
    check(1, 34, recovery, std::array{13.2391, 14.4223, 14.1960, 13.1563, 10.9412, 7.6294, 4.3686}, 85.0f, -0.25);
    check(1, 96, recovery, std::array{18.1597, 17.5174, 16.8575, 15.5865, 13.3353, 9.8856, 6.1851}, 88.0f, -0.25);
    check(-1, 35, recovery, std::array{12.1921, 13.4077, 13.2786, 12.3036, 10.1496, 6.9634, 3.9104}, 83.0f, -1.50);
    check(-1, 37, recovery, std::array{12.9105, 13.5087, 13.0562, 11.9145, 9.7994, 6.6987, 3.7618}, 83.0f, -6.00);
    check(-1, 32, recovery, std::array{9.9665, 11.2043, 11.6457, 11.2638, 9.2453, 6.1855, 3.4358}, 92.0f, -0.25);
    check(-1, 80, recovery, std::array{11.2885, 11.6492, 11.9262, 11.4670, 9.4597, 6.4184, 3.6666}, 94.0f, -0.25);
    // When both stores refill after a partial fourth swing, check the delayed response.
    check(-1, 84, recovery, std::array{13.1170, 13.4819, 13.2579, 12.2762, 10.1638, 7.0370, 4.0343}, 93.0f, -3.00);
    check(-1, 84, recovery, std::array{12.0657, 12.4088, 12.1922, 11.2646, 9.2287, 6.2713, 3.5236}, 94.0f, -5.00);
    require(worst < 1.0, "Opto high-drive attack and recovery follow the reference within 1 dB");
}

void testOptoShortEventRelease()
{
    struct Row
    {
        int durationSamples;
        float peakDbfs;
        std::array<float, kOptoShortEventTraceOffsets.size()> reference;
    };
    // Checkerboard rows span both axes of the charge grid. Scoring change from
    // the first probe cycle isolates recovery shape from initial charge error.
    constexpr std::array<Row, 4> rows{{
        {17, -8.0f, {{8.131574f, 8.069341f, 7.722107f, 6.827592f,
                       5.295952f, 3.266975f, 1.656423f}}},
        {48, -4.0f, {{11.623894f, 11.018592f, 10.439475f, 9.360288f,
                       7.511415f, 4.922399f, 2.667509f}}},
        {144, -12.0f, {{13.346288f, 12.721900f, 12.122308f, 11.001453f,
                         9.058014f, 6.256186f, 3.648758f}}},
        {480, -0.25f, {{23.070678f, 22.489624f, 21.939834f, 20.905922f,
                         19.062774f, 16.080678f, 12.110521f}}}
    }};
    float squaredError = 0.0f;
    float worstError = 0.0f;
    int count = 0;
    for (const auto& row : rows)
    {
        const auto measured = measureOptoShortEventTrace(
            row.durationSamples, row.peakDbfs);
        std::printf("opto short-event release: %.3f ms peak %.2f dBFS decay",
                    1000.0f * row.durationSamples / 48000.0f, row.peakDbfs);
        for (size_t i = 1; i < measured.size(); ++i)
        {
            const float referenceDecay = row.reference[i] - row.reference[0];
            const float measuredDecay = measured[i] - measured[0];
            const float delta = measuredDecay - referenceDecay;
            std::printf(" %dms:%+.3f", kOptoShortEventTraceOffsets[i] * 1000 / 48000,
                        delta);
            squaredError += delta * delta;
            worstError = std::max(worstError, std::abs(delta));
            ++count;
        }
        std::printf(" dB\n");
    }
    const float rmsError = std::sqrt(squaredError / count);
    std::printf("opto short-event release summary: RMS %.6f dB worst %.6f dB\n",
                rmsError, worstError);
    // Exact TFU1+G2+G3 measures 0.560685 dB RMS / 1.656391 dB worst.
    // Keep a narrow guard above that landed base; the harmonic candidate is
    // 0.521573 / 1.680069 dB and therefore improves the aggregate score.
    require(rmsError < 0.75f && worstError < 1.70f,
            "Opto short-event recovery follows the measured exposure-dependent shape");
}

float measureOptoBroadbandStaticLaw(const std::vector<float>& unitRmsNoise,
                                    float inputDbfs)
{
    constexpr int kSampleRate = 48000;
    constexpr int kBlockSize = 256;
    constexpr int kMeasureStart = 4 * kSampleRate;
    constexpr int kMeasureSamples = 7 * kSampleRate / 2;
    const float amplitude = duskaudio::decibelsToGain(inputDbfs);
    MultiCompDSP control;
    MultiCompDSP active;
    prepareOptoDynamicsDsp(control, 0.0f);
    prepareOptoDynamicsDsp(active, 70.0f);
    // The reference session stored the normalised Gain setting as 0.321869.
    control.setParameter(MultiCompDSP::Parameter::OptoGain, 32.1869f);
    active.setParameter(MultiCompDSP::Parameter::OptoGain, 32.1869f);
    std::array<float, kBlockSize> input{};
    std::array<float, kBlockSize> controlOutput{};
    std::array<float, kBlockSize> activeOutput{};
    double controlPower = 0.0;
    double activePower = 0.0;
    const int totalSamples = static_cast<int>(unitRmsNoise.size());
    for (int blockStart = 0; blockStart < totalSamples; blockStart += kBlockSize)
    {
        const int count = std::min(kBlockSize, totalSamples - blockStart);
        for (int i = 0; i < count; ++i)
            input[static_cast<size_t>(i)]
                = amplitude * unitRmsNoise[static_cast<size_t>(blockStart + i)];
        const float* inputs[] = {input.data()};
        float* controlOutputs[] = {controlOutput.data()};
        float* activeOutputs[] = {activeOutput.data()};
        control.processBlock(inputs, controlOutputs, 1, count);
        active.processBlock(inputs, activeOutputs, 1, count);
        for (int i = 0; i < count; ++i)
        {
            const int sample = blockStart + i;
            if (sample < kMeasureStart
                || sample >= kMeasureStart + kMeasureSamples)
                continue;
            controlPower += static_cast<double>(controlOutput[static_cast<size_t>(i)])
                * controlOutput[static_cast<size_t>(i)];
            activePower += static_cast<double>(activeOutput[static_cast<size_t>(i)])
                * activeOutput[static_cast<size_t>(i)];
        }
    }
    require(controlPower > 1.0e-12 && activePower > 1.0e-12,
            "Opto broadband-law comparison produces measurable output");
    return 10.0f * std::log10(static_cast<float>(controlPower / activePower));
}

void testOptoBroadbandStaticLaw()
{
    constexpr int kSampleRate = 48000;
    constexpr int kMeasureStart = 4 * kSampleRate;
    constexpr int kMeasureSamples = 7 * kSampleRate / 2;
    constexpr int kTotalSamples = 8 * kSampleRate;
    std::vector<float> noise(static_cast<size_t>(kTotalSamples));
    uint32_t randomState = 0x6d2b79f5u;
    bool haveSpare = false;
    float spare = 0.0f;
    auto uniform = [&]() {
        randomState ^= randomState << 13;
        randomState ^= randomState >> 17;
        randomState ^= randomState << 5;
        return (static_cast<float>(randomState) + 0.5f) / 4294967296.0f;
    };
    auto gaussian = [&]() {
        if (haveSpare)
        {
            haveSpare = false;
            return spare;
        }
        const float radius = std::sqrt(
            -2.0f * std::log(std::max(uniform(), 1.0e-12f)));
        const float angle = 2.0f * kPi * uniform();
        spare = radius * std::sin(angle);
        haveSpare = true;
        return radius * std::cos(angle);
    };
    for (auto& sample : noise) sample = gaussian();
    double measuredPower = 0.0;
    for (int sample = kMeasureStart;
         sample < kMeasureStart + kMeasureSamples; ++sample)
        measuredPower += static_cast<double>(noise[static_cast<size_t>(sample)])
            * noise[static_cast<size_t>(sample)];
    const float normalisation = 1.0f / static_cast<float>(
        std::sqrt(measuredPower / kMeasureSamples));
    for (auto& sample : noise) sample *= normalisation;

    constexpr std::array<float, 5> levelsDbfs{{-36.0f, -30.0f, -24.0f,
                                                -18.0f, -12.0f}};
    constexpr std::array<float, 5> referenceGrDb{{3.209f, 7.459f, 12.026f,
                                                   16.626f, 21.073f}};
    constexpr size_t kHeldOutRow = 2;
    float fittedSquaredError = 0.0f;
    float fittedWorstError = 0.0f;
    float heldOutError = 0.0f;
    for (size_t row = 0; row < levelsDbfs.size(); ++row)
    {
        const float measured = measureOptoBroadbandStaticLaw(
            noise, levelsDbfs[row]);
        const float delta = measured - referenceGrDb[row];
        std::printf("opto broadband law: input %.0f dBFS reference %.3f dB "
                    "measured %.6f dB delta %+.6f dB%s\n",
                    levelsDbfs[row], referenceGrDb[row], measured, delta,
                    row == kHeldOutRow ? " (held out)" : "");
        if (row == kHeldOutRow)
            heldOutError = delta;
        else
        {
            fittedSquaredError += delta * delta;
            fittedWorstError = std::max(fittedWorstError, std::abs(delta));
        }
    }
    const float fittedRmsError = std::sqrt(fittedSquaredError / 4.0f);
    std::printf("opto broadband law summary: fitted -36/-30/-18/-12 dBFS "
                "RMS %.6f dB worst %.6f dB; held-out -24 dBFS delta %+.6f dB\n",
                fittedRmsError, fittedWorstError, heldOutError);
    require(fittedRmsError < 0.25f && fittedWorstError < 0.35f,
            "Opto broadband law matches the four fitted levels");
    require(std::abs(heldOutError) < 0.25f,
            "Opto broadband law generalises to the held-out level");
}

float measureOptoBurstRate(int rateHz)
{
    // Identical to the reference extraction: 10 ms, -6 dBFS 1 kHz bursts,
    // rendered for 8 s and scored by plain RMS over seconds 6.0-7.5.
    constexpr int kSampleRate = 48000;
    constexpr int kBlockSize = 256;
    constexpr int kBurstSamples = 10 * kSampleRate / 1000;
    constexpr int kMeasureStart = 6 * kSampleRate;
    constexpr int kMeasureSamples = 3 * kSampleRate / 2;
    constexpr int kTotalSamples = 8 * kSampleRate;
    const int periodSamples = kSampleRate / rateHz;
    const float amplitude = duskaudio::decibelsToGain(-6.0f);
    MultiCompDSP control;
    MultiCompDSP active;
    prepareOptoDynamicsDsp(control, 0.0f);
    prepareOptoDynamicsDsp(active, 70.0f);
    // The reference session stored the normalised Gain setting as 0.321869.
    control.setParameter(MultiCompDSP::Parameter::OptoGain, 32.1869f);
    active.setParameter(MultiCompDSP::Parameter::OptoGain, 32.1869f);
    std::array<float, kBlockSize> input{};
    std::array<float, kBlockSize> controlOutput{};
    std::array<float, kBlockSize> activeOutput{};
    double controlPower = 0.0;
    double activePower = 0.0;
    for (int blockStart = 0; blockStart < kTotalSamples; blockStart += kBlockSize)
    {
        const int count = std::min(kBlockSize, kTotalSamples - blockStart);
        for (int i = 0; i < count; ++i)
        {
            const int sample = blockStart + i;
            input[static_cast<size_t>(i)] = sample % periodSamples < kBurstSamples
                ? amplitude * std::sin(2.0f * kPi * 1000.0f
                    * static_cast<float>(sample) / kSampleRate)
                : 0.0f;
        }
        const float* inputs[] = {input.data()};
        float* controlOutputs[] = {controlOutput.data()};
        float* activeOutputs[] = {activeOutput.data()};
        control.processBlock(inputs, controlOutputs, 1, count);
        active.processBlock(inputs, activeOutputs, 1, count);
        for (int i = 0; i < count; ++i)
        {
            const int sample = blockStart + i;
            if (sample < kMeasureStart
                || sample >= kMeasureStart + kMeasureSamples)
                continue;
            controlPower += static_cast<double>(controlOutput[static_cast<size_t>(i)])
                * controlOutput[static_cast<size_t>(i)];
            activePower += static_cast<double>(activeOutput[static_cast<size_t>(i)])
                * activeOutput[static_cast<size_t>(i)];
        }
    }
    return 10.0f * std::log10(static_cast<float>(controlPower / activePower));
}

void testOptoBurstRateSweep()
{
    constexpr std::array<int, 5> ratesHz{{2, 5, 10, 20, 40}};
    constexpr std::array<float, 5> reference{{
        15.296f, 16.206f, 17.421f, 18.915f, 20.384f}};
    constexpr size_t kHeldOutRow = 2;
    float fittedSquaredError = 0.0f;
    float fittedWorstError = 0.0f;
    float heldOutError = 0.0f;
    for (size_t row = 0; row < ratesHz.size(); ++row)
    {
        const float measured = measureOptoBurstRate(ratesHz[row]);
        const float delta = measured - reference[row];
        std::printf("opto burst rate: %d Hz reference %.3f dB "
                    "measured %.6f dB delta %+.6f dB\n",
                    ratesHz[row], reference[row], measured, delta);
        if (row == kHeldOutRow)
            heldOutError = delta;
        else
        {
            fittedSquaredError += delta * delta;
            fittedWorstError = std::max(fittedWorstError, std::abs(delta));
        }
    }
    const float fittedRmsError = std::sqrt(fittedSquaredError / 4.0f);
    std::printf("opto burst rate summary: fitted 2/5/20/40 Hz RMS %.6f dB "
                "worst %.6f dB; held-out 10 Hz delta %+.6f dB\n",
                fittedRmsError, fittedWorstError, heldOutError);
    // Before capacity-limited charging the fitted set was 1.715 dB RMS with
    // a 2.988 dB worst point, and the held-out 10 Hz error was -0.365 dB.
    require(fittedRmsError < 0.60f && fittedWorstError < 0.80f,
            "Opto charging law matches the four fitted burst-rate points");
    require(std::abs(heldOutError) < 0.25f,
            "Opto charging law generalises to the held-out 10 Hz burst rate");
}

float measureOptoReferenceOutputMemory(int gapMs)
{
    constexpr int kSampleRate = 48000;
    constexpr int kBlockSize = 256;
    constexpr int kBurstSamples = 300 * kSampleRate / 1000;
    constexpr int kProbeSamples = 300 * kSampleRate / 1000;
    constexpr int kMeasureSamples = 4 * kSampleRate / 1000;
    const int gapSamples = gapMs * kSampleRate / 1000;
    MultiCompDSP control;
    MultiCompDSP active;
    prepareOptoDynamicsDsp(control, 0.0f);
    prepareOptoDynamicsDsp(active, 70.0f);
    const int latency = control.getLatencySamples();
    require(active.getLatencySamples() == latency,
            "Opto output-memory control and active paths have equal latency");
    const int probeStart = kBurstSamples + gapSamples;
    const int measuredProbeStart = probeStart + latency;
    const int totalSamples = probeStart + kProbeSamples + latency;
    std::array<float, kBlockSize> input{};
    std::array<float, kBlockSize> controlOutput{};
    std::array<float, kBlockSize> activeOutput{};
    double controlPower = 0.0;
    double activePower = 0.0;
    for (int blockStart = 0; blockStart < totalSamples;)
    {
        int count = std::min(kBlockSize, totalSamples - blockStart);
        if (blockStart < kBurstSamples && blockStart + count > kBurstSamples)
            count = kBurstSamples - blockStart;
        else if (blockStart < probeStart && blockStart + count > probeStart)
            count = probeStart - blockStart;
        else if (blockStart < probeStart + kMeasureSamples
                 && blockStart + count > probeStart + kMeasureSamples)
            count = probeStart + kMeasureSamples - blockStart;
        for (int i = 0; i < count; ++i)
        {
            const int sample = blockStart + i;
            float amplitude = 0.0f;
            if (sample < kBurstSamples)
                amplitude = duskaudio::decibelsToGain(-6.0f);
            else if (sample >= probeStart
                     && sample < probeStart + kProbeSamples)
                amplitude = duskaudio::decibelsToGain(-40.0f);
            input[static_cast<size_t>(i)] = amplitude * std::sin(
                2.0f * kPi * 1000.0f * static_cast<float>(sample) / kSampleRate);
        }
        const float* inputs[] = {input.data()};
        float* controlOutputs[] = {controlOutput.data()};
        float* activeOutputs[] = {activeOutput.data()};
        control.processBlock(inputs, controlOutputs, 1, count);
        active.processBlock(inputs, activeOutputs, 1, count);
        for (int i = 0; i < count; ++i)
        {
            const int probeSample = blockStart + i - measuredProbeStart;
            if (probeSample >= 0 && probeSample < kMeasureSamples)
            {
                controlPower += static_cast<double>(controlOutput[static_cast<size_t>(i)])
                    * controlOutput[static_cast<size_t>(i)];
                activePower += static_cast<double>(activeOutput[static_cast<size_t>(i)])
                    * activeOutput[static_cast<size_t>(i)];
            }
        }
        blockStart += count;
    }
    // Match the live-reference extraction: this is an end-to-end output-memory
    // gate, so its first-4-ms RMS deliberately includes the colour path's
    // level-step transient.  Removing the mean only from our side made the
    // former gate asymmetric.  Probe-level comparisons use a separate,
    // symmetric AC-carrier measurement because the transient dominates quiet
    // probes; this fixed -40 dBFS comparison remains a valid output-parity gate.
    return 10.0f * std::log10(static_cast<float>(controlPower / activePower));
}

void testOptoReferenceOutputMemory()
{
    const float burstStaticReduction = measureOptoStaticGr(-6.0f, 70.0f, false);
    std::printf("opto output memory: burst static-law reduction %.6f dB\n",
                burstStaticReduction);
    constexpr std::array<int, 16> gapsMs{{
        1, 2, 3, 5, 8, 10, 15, 25, 30, 40, 60, 120, 250, 500, 1000, 2000}};
    // 2026-10-14 fixture gate (patch 55b): stale constants re-read with this test's own code and timing.
    constexpr std::array<float, 16> reference{{
        21.640f, 21.436f, 21.233f, 20.835f, 20.255f, 19.879f, 18.974f, 17.316f,
        16.559f, 15.183f, 12.921f, 8.728f, 4.882f, 2.629f, 1.405f, 0.580f}};
    float squaredError = 0.0f;
    float worstError = 0.0f;
    for (size_t row = 0; row < gapsMs.size(); ++row)
    {
        const float measured = measureOptoReferenceOutputMemory(gapsMs[row]);
        const float delta = measured - reference[row];
        std::printf("opto output memory: gap %d ms reference %.3f dB "
                    "measured %.6f dB delta %+.6f dB\n",
                    gapsMs[row], reference[row], measured, delta);
        squaredError += delta * delta;
        worstError = std::max(worstError, std::abs(delta));
    }
    const float rmsError = std::sqrt(squaredError / static_cast<float>(gapsMs.size()));
    std::printf("opto output memory summary: RMS %.6f dB worst %.6f dB\n",
                rmsError, worstError);
    // Reference and implementation both use the same plain-RMS extraction.
    require(rmsError < 0.125f && worstError < 0.26f,
            "Opto end-to-end output memory matches the sixteen-point reference curve");
}

std::vector<float> makeOptoDenseProgramme()
{
    constexpr int kSampleRate = 48000;
    constexpr int kSeconds = 8;
    constexpr int kSampleCount = kSeconds * kSampleRate;
    std::vector<double> programme(static_cast<size_t>(kSampleCount), 0.0);
    constexpr std::array<std::array<double, 3>, 4> chords{{
        {{110.0, 164.81, 220.0}}, {{130.81, 196.0, 261.63}},
        {{98.0, 146.83, 196.0}}, {{82.41, 123.47, 164.81}}
    }};
    for (size_t bar = 0; bar < chords.size(); ++bar)
    {
        const int start = static_cast<int>(bar) * 2 * kSampleRate;
        const int stop = std::min(kSampleCount, start + 2 * kSampleRate);
        for (int sample = start; sample < stop; ++sample)
        {
            const double time = static_cast<double>(sample - start) / kSampleRate;
            const double envelope = std::min(time / 0.03, 1.0)
                * std::min((2.0 - time) / 0.15, 1.0);
            for (size_t harmonic = 0; harmonic < chords[bar].size(); ++harmonic)
                programme[static_cast<size_t>(sample)] += 0.16
                    / static_cast<double>(harmonic + 1) * envelope
                    * std::sin(2.0 * static_cast<double>(kPi)
                        * chords[bar][harmonic] * time);
        }
    }
    const auto uniformNoise = [](uint32_t& state) {
        state ^= state << 13;
        state ^= state >> 17;
        state ^= state << 5;
        return static_cast<double>(state) / 4294967295.0 * 2.0 - 1.0;
    };
    uint32_t hitState = 0x9e3779b9u;
    for (int beat = 0; beat < kSeconds * 4; ++beat)
    {
        const int start = beat * kSampleRate / 4;
        const int length = std::min(
            static_cast<int>(0.18 * kSampleRate), kSampleCount - start);
        for (int sample = 0; sample < length; ++sample)
        {
            const double time = static_cast<double>(sample) / kSampleRate;
            const double hit = (beat / 2) % 2 == 0
                ? std::sin(2.0 * static_cast<double>(kPi)
                    * (55.0 + 45.0 * std::exp(-time / 0.02)) * time)
                    * std::exp(-time / 0.07)
                : uniformNoise(hitState) * std::exp(-time / 0.035);
            programme[static_cast<size_t>(start + sample)] += 0.30 * hit;
        }
    }
    uint32_t bedState = 0x4d433243u;
    double filteredNoise = 0.0;
    for (auto& sample : programme)
    {
        const double white = uniformNoise(bedState);
        filteredNoise = 0.985 * filteredNoise + 0.015 * white;
        sample += 0.025 * (0.65 * white + 0.35 * filteredNoise);
    }
    constexpr int kFadeSamples = 20 * kSampleRate / 1000;
    for (int sample = 0; sample < kFadeSamples; ++sample)
    {
        const double fadeIn = static_cast<double>(sample) / kFadeSamples;
        const double fadeOut = static_cast<double>(kFadeSamples - 1 - sample)
            / kFadeSamples;
        programme[static_cast<size_t>(sample)] *= fadeIn;
        programme[static_cast<size_t>(kSampleCount - kFadeSamples + sample)]
            *= fadeOut;
    }
    double peak = 0.0;
    for (const double sample : programme)
        peak = std::max(peak, std::abs(sample));
    const double scale = static_cast<double>(duskaudio::decibelsToGain(-8.0f))
        / std::max(peak, 1.0e-12);
    std::vector<float> result(static_cast<size_t>(kSampleCount));
    for (size_t sample = 0; sample < result.size(); ++sample)
        result[sample] = static_cast<float>(programme[sample] * scale);
    return result;
}

struct OptoDenseProgrammeMetrics
{
    float meanErrorDb = 0.0f;
    float rmsErrorDb = 0.0f;
    float correlation = 0.0f;
};

OptoDenseProgrammeMetrics measureOptoDenseProgramme(
    const std::vector<float>& programme, float peakReduction,
    const std::array<float, 80>& referenceEnvelope)
{
    constexpr int kBlockSize = 256;
    constexpr int kFrameSamples = 4800; // Non-overlapping 100 ms RMS frames.
    MultiCompDSP control;
    MultiCompDSP active;
    prepareOptoDynamicsDsp(control, 0.0f, kOversampling2xSetting);
    prepareOptoDynamicsDsp(active, peakReduction, kOversampling2xSetting);
    control.setParameter(MultiCompDSP::Parameter::OptoGain, 32.1868896f);
    active.setParameter(MultiCompDSP::Parameter::OptoGain, 32.1868896f);
    const int latency = control.getLatencySamples();
    require(active.getLatencySamples() == latency,
            "Opto dense-programme control and active paths have equal latency");
    require(static_cast<int>(programme.size()) == 80 * kFrameSamples,
            "Opto dense-programme frame grid covers the whole stimulus exactly");
    const int totalSamples = static_cast<int>(programme.size()) + latency;
    std::vector<float> controlOutput(static_cast<size_t>(totalSamples));
    std::vector<float> activeOutput(static_cast<size_t>(totalSamples));
    std::array<float, kBlockSize> input{};
    std::array<float, kBlockSize> controlBlock{};
    std::array<float, kBlockSize> activeBlock{};
    for (int blockStart = 0; blockStart < totalSamples; blockStart += kBlockSize)
    {
        const int count = std::min(kBlockSize, totalSamples - blockStart);
        for (int sample = 0; sample < count; ++sample)
        {
            const int sourceSample = blockStart + sample;
            input[static_cast<size_t>(sample)]
                = sourceSample < static_cast<int>(programme.size())
                    ? programme[static_cast<size_t>(sourceSample)] : 0.0f;
        }
        const float* inputs[] = {input.data()};
        float* controlOutputs[] = {controlBlock.data()};
        float* activeOutputs[] = {activeBlock.data()};
        control.processBlock(inputs, controlOutputs, 1, count);
        active.processBlock(inputs, activeOutputs, 1, count);
        std::copy_n(controlBlock.data(), count, controlOutput.data() + blockStart);
        std::copy_n(activeBlock.data(), count, activeOutput.data() + blockStart);
    }
    std::array<float, 80> measuredEnvelope{};
    for (size_t frame = 0; frame < measuredEnvelope.size(); ++frame)
    {
        const int start = latency + static_cast<int>(frame) * kFrameSamples;
        double controlPower = 0.0;
        double activePower = 0.0;
        for (int sample = 0; sample < kFrameSamples; ++sample)
        {
            const float controlSample
                = controlOutput[static_cast<size_t>(start + sample)];
            const float activeSample
                = activeOutput[static_cast<size_t>(start + sample)];
            controlPower += static_cast<double>(controlSample) * controlSample;
            activePower += static_cast<double>(activeSample) * activeSample;
        }
        measuredEnvelope[frame] = 10.0f * std::log10(static_cast<float>(
            (controlPower + 1.0e-30) / (activePower + 1.0e-30)));
    }
    double referenceMean = 0.0;
    double measuredMean = 0.0;
    double squaredError = 0.0;
    for (size_t frame = 0; frame < referenceEnvelope.size(); ++frame)
    {
        referenceMean += referenceEnvelope[frame];
        measuredMean += measuredEnvelope[frame];
        const double error = measuredEnvelope[frame] - referenceEnvelope[frame];
        squaredError += error * error;
    }
    referenceMean /= referenceEnvelope.size();
    measuredMean /= measuredEnvelope.size();
    double covariance = 0.0;
    double referenceVariance = 0.0;
    double measuredVariance = 0.0;
    for (size_t frame = 0; frame < referenceEnvelope.size(); ++frame)
    {
        const double referenceDelta = referenceEnvelope[frame] - referenceMean;
        const double measuredDelta = measuredEnvelope[frame] - measuredMean;
        covariance += referenceDelta * measuredDelta;
        referenceVariance += referenceDelta * referenceDelta;
        measuredVariance += measuredDelta * measuredDelta;
    }
    return {
        static_cast<float>(measuredMean - referenceMean),
        static_cast<float>(std::sqrt(squaredError / referenceEnvelope.size())),
        static_cast<float>(covariance / std::sqrt(
            std::max(referenceVariance * measuredVariance, 1.0e-30)))
    };
}

void testOptoDenseProgrammeParity()
{
    // Captured from the live reference AU with matched PR=0 controls, Gain at
    // 0.321868896, Compress mode.  ("2x oversampling" describes OUR DSP
    // instances below; the reference has no such control and its envelopes are
    // independent of it.)  The deterministic
    // generator above is shared with the capture recipe; 100 ms RMS frames
    // retain the envelope defect that remained with wider analysis windows.
    constexpr std::array<float, 80> referenceAt40{{
        4.678101f, 4.804975f, 5.371509f, 5.037769f, 4.704782f, 5.310720f, 4.680708f, 5.213288f,
        4.815061f, 4.546864f, 6.638811f, 5.006345f, 5.698022f, 5.596746f, 4.774736f, 5.515971f,
        4.687577f, 5.407262f, 4.788301f, 3.326948f, 5.560364f, 5.003565f, 6.150897f, 5.582094f,
        4.926047f, 5.442073f, 4.682782f, 5.308673f, 4.736460f, 4.463318f, 6.501792f, 4.911393f,
        5.883970f, 5.463069f, 4.700910f, 5.495205f, 4.649648f, 5.310791f, 4.759596f, 3.340146f,
        5.165737f, 5.139545f, 5.930709f, 5.516829f, 5.014696f, 5.661359f, 4.955315f, 5.541442f,
        5.031242f, 4.782400f, 6.543997f, 5.026670f, 5.808061f, 5.619396f, 4.779205f, 5.621126f,
        4.709073f, 5.268908f, 4.815944f, 3.333637f, 5.753230f, 5.182112f, 5.799463f, 5.638040f,
        5.147764f, 5.776921f, 5.057772f, 5.807666f, 5.181100f, 4.927483f, 5.726680f, 5.098088f,
        6.551258f, 5.563705f, 4.832070f, 5.631370f, 4.762319f, 5.514551f, 4.840456f, 3.363744f,
    }};
    constexpr std::array<float, 80> referenceAt70{{
        15.482611f, 16.851750f, 17.896457f, 17.521057f, 17.044112f, 17.847969f, 17.016222f, 17.756700f,
        17.204546f, 16.949476f, 18.842610f, 17.179530f, 18.070807f, 17.740867f, 17.025793f, 17.979406f,
        16.990076f, 17.829499f, 16.909756f, 13.463429f, 17.036409f, 17.052952f, 18.357538f, 17.647516f,
        16.994067f, 17.756139f, 16.906915f, 17.734576f, 17.068864f, 16.868262f, 18.844047f, 17.108888f,
        18.145505f, 17.647855f, 16.954388f, 17.910899f, 16.888395f, 17.730082f, 16.839019f, 13.477085f,
        16.947910f, 17.177237f, 17.862250f, 17.554443f, 17.003666f, 17.920045f, 16.988555f, 17.807569f,
        17.169406f, 16.981416f, 18.699973f, 17.180529f, 17.932969f, 17.722775f, 17.039548f, 18.029931f,
        16.981497f, 17.745234f, 16.987801f, 13.497576f, 17.138513f, 17.120387f, 17.750245f, 17.683297f,
        16.990066f, 17.952907f, 16.958054f, 17.823901f, 17.159247f, 16.979283f, 17.944300f, 17.186154f,
        18.723287f, 17.587928f, 16.948212f, 17.939089f, 16.956146f, 17.839403f, 16.925629f, 13.546612f,
    }};
    constexpr std::array<float, 80> referenceAt85{{
        20.104985f, 22.494186f, 23.913226f, 23.746440f, 23.250015f, 24.204495f, 23.295250f, 24.129026f,
        23.534977f, 23.335332f, 24.334897f, 23.455749f, 24.004013f, 23.577777f, 23.408511f, 24.338007f,
        23.388864f, 24.184784f, 23.246999f, 19.557724f, 21.689873f, 23.154776f, 24.101613f, 23.586273f,
        23.214226f, 24.130939f, 23.266835f, 24.112291f, 23.461601f, 23.320176f, 24.498404f, 23.459580f,
        24.013886f, 23.712592f, 23.374801f, 24.276987f, 23.281214f, 24.117632f, 23.167519f, 19.560860f,
        21.831556f, 22.960261f, 23.593394f, 23.494477f, 23.042502f, 24.192743f, 23.144226f, 24.056533f,
        23.429952f, 23.294971f, 24.331714f, 23.430099f, 23.711183f, 23.425275f, 23.429654f, 24.358604f,
        23.380003f, 24.160456f, 23.334399f, 19.629106f, 21.447051f, 22.866222f, 23.362534f, 23.379004f,
        22.710676f, 24.109749f, 22.891065f, 23.714838f, 23.239478f, 23.083730f, 23.663855f, 23.240345f,
        24.184290f, 23.385169f, 23.254947f, 24.208047f, 23.312112f, 24.102489f, 23.251892f, 19.708311f,
    }};

    constexpr std::array<float, 80> referenceAt100{{
        21.735970f, 23.995080f, 25.559316f, 25.621867f, 25.095696f, 26.063887f, 25.127617f, 25.983373f,
        25.446505f, 25.255980f, 26.154718f, 25.306286f, 25.741573f, 25.155472f, 25.302920f, 26.298391f,
        25.288222f, 26.075446f, 25.118816f, 21.396813f, 23.566963f, 24.884442f, 25.765422f, 25.344489f,
        25.015732f, 26.077456f, 25.198250f, 26.099997f, 25.421426f, 25.300623f, 26.195441f, 25.335950f,
        25.735408f, 25.461058f, 25.295602f, 26.219607f, 25.209053f, 26.040818f, 25.057249f, 21.393446f,
        23.623492f, 24.562633f, 25.404302f, 25.377116f, 24.760915f, 26.004137f, 24.899502f, 25.863144f,
        25.232584f, 25.103475f, 25.990417f, 25.197579f, 25.550791f, 25.016438f, 25.323736f, 26.295938f,
        25.296739f, 26.067982f, 25.205038f, 21.459274f, 23.141421f, 24.545988f, 25.092825f, 24.972450f,
        24.350842f, 25.862734f, 24.578558f, 25.445877f, 24.979513f, 24.832923f, 25.267004f, 24.924035f,
        25.924300f, 25.011722f, 25.029261f, 26.066780f, 25.183565f, 26.022492f, 25.134097f, 21.540473f,
    }};
    const auto programme = makeOptoDenseProgramme();
    const auto low = measureOptoDenseProgramme(programme, 40.0f, referenceAt40);
    const auto high = measureOptoDenseProgramme(programme, 70.0f, referenceAt70);
    const auto at85 = measureOptoDenseProgramme(programme, 85.0f, referenceAt85);
    const auto at100 = measureOptoDenseProgramme(programme, 100.0f, referenceAt100);
    std::printf("opto dense programme: PR 0.40 mean %+.6f dB RMS %.6f dB "
                "correlation %.6f; PR 0.70 mean %+.6f dB RMS %.6f dB "
                "correlation %.6f; PR 0.85 mean %+.6f dB RMS %.6f dB "
                "correlation %.6f; PR 1.00 mean %+.6f dB RMS %.6f dB "
                "correlation %.6f\n",
                low.meanErrorDb, low.rmsErrorDb, low.correlation,
                high.meanErrorDb, high.rmsErrorDb, high.correlation,
                at85.meanErrorDb, at85.rmsErrorDb, at85.correlation,
                at100.meanErrorDb, at100.rmsErrorDb, at100.correlation);
    // Score both level error and temporal shape for each measured PR row.
    // Correlation alone is invariant to a uniform offset or positive scaling.
    // The linked-stereo path has separate stereo-link and lifecycle gates.
    struct DenseProgrammeGate
    {
        const char* label;
        OptoDenseProgrammeMetrics metrics;
        float maximumAbsoluteMeanDb;
        float maximumRmsDb;
        float minimumCorrelation;
    };
    const std::array<DenseProgrammeGate, 4> gates{{
        {"PR 0.40", low,   0.35f, 0.50f, 0.90f},
        {"PR 0.70", high,  0.70f, 0.50f, 0.90f},
        {"PR 0.85", at85,  0.85f, 0.50f, 0.90f},
        {"PR 1.00", at100, 0.90f, 0.50f, 0.90f},
    }};
    for (const auto& gate : gates)
    {
        std::printf("opto dense parity gate: %s |mean| %.6f < %.2f, "
                    "RMS %.6f < %.2f, correlation %.6f > %.2f\n",
                    gate.label, std::abs(gate.metrics.meanErrorDb),
                    gate.maximumAbsoluteMeanDb, gate.metrics.rmsErrorDb,
                    gate.maximumRmsDb, gate.metrics.correlation,
                    gate.minimumCorrelation);
        require(std::abs(gate.metrics.meanErrorDb)
                    < gate.maximumAbsoluteMeanDb
                    && gate.metrics.rmsErrorDb < gate.maximumRmsDb
                    && gate.metrics.correlation > gate.minimumCorrelation,
                "Opto dense-programme row stays inside its paired parity gate");
    }
}

struct OptoAttackCrossings
{
    float finalReduction = 0.0f;
    float crossing63 = 0.0f;
    float crossing90 = 0.0f;
};

OptoAttackCrossings measureOptoAttackCrossings(float peakReduction, float levelDbfs,
                                                float exposureSeconds)
{
    constexpr int kSampleRate = 48000;
    constexpr int kBlockSize = 16;
    MultiCompDSP dsp;
    prepareOptoDynamicsDsp(dsp, peakReduction);
    std::array<float, kBlockSize> input{};
    std::array<float, kBlockSize> output{};
    const float* inputs[] = {input.data()};
    float* outputs[] = {output.data()};
    int sampleCursor = 0;
    auto processLevel = [&](float levelDbfs, int samples, std::vector<float>* trace) {
        const float amplitude = duskaudio::decibelsToGain(levelDbfs);
        for (int offset = 0; offset < samples; offset += kBlockSize)
        {
            const int count = std::min(kBlockSize, samples - offset);
            for (int i = 0; i < count; ++i)
                input[static_cast<size_t>(i)] = amplitude * std::sin(
                    2.0f * kPi * 1000.0f * static_cast<float>(sampleCursor + i)
                    / static_cast<float>(kSampleRate));
            dsp.processBlock(inputs, outputs, 1, count);
            sampleCursor += count;
            if (trace != nullptr) trace->push_back(-dsp.getGainReduction());
        }
    };
    processLevel(-60.0f, kSampleRate, nullptr);
    std::vector<float> trace;
    trace.reserve(static_cast<size_t>(
        std::ceil(exposureSeconds * kSampleRate / kBlockSize)));
    processLevel(levelDbfs, static_cast<int>(std::lround(exposureSeconds * kSampleRate)), &trace);
    if (trace.empty()) return {};
    const float finalReduction = trace.back();
    auto crossing = [&](float fraction) {
        const float target = finalReduction * fraction;
        for (size_t i = 0; i < trace.size(); ++i)
            if (trace[i] >= target)
            {
                if (i == 0) return 0.0f;
                const float before = trace[i - 1];
                const float intervalFraction = (target - before)
                    / std::max(trace[i] - before, 1.0e-12f);
                return (static_cast<float>(i) + intervalFraction)
                    * static_cast<float>(kBlockSize) / kSampleRate;
            }
        return exposureSeconds;
    };
    return {finalReduction, crossing(0.63f), crossing(0.90f)};
}

void reportOptoAttackCrossings()
{
    struct Row { float peakReduction, inputDbfs, exposure, crossing63, crossing90; };
    constexpr std::array<Row, 9> rows{{
        {30.0f, -12.0f, 1.0f, 0.0413637f, 0.3746180f},
        {30.0f,  -3.0f, 0.1f, 0.0008274f, 0.0102936f},
        {30.0f,  -3.0f, 1.0f, 0.0014469f, 0.0852716f},
        {60.0f, -24.0f, 0.1f, 0.0050627f, 0.0343388f},
        {60.0f, -24.0f, 1.0f, 0.0144265f, 0.2485969f},
        {60.0f, -12.0f, 0.1f, 0.0000301f, 0.0057341f},
        {60.0f, -12.0f, 1.0f, 0.0007197f, 0.0318673f},
        {60.0f,  -3.0f, 1.0f, 0.0008778f, 0.0148644f},
        {100.0f, -24.0f, 1.0f, 0.0009811f, 0.0159167f}
    }};
    for (const auto& row : rows)
    {
        const auto measured = measureOptoAttackCrossings(
            row.peakReduction, row.inputDbfs, row.exposure);
        std::printf("opto attack crossing: PR %.1f input %.1f exposure %.3f "
                    "target63/90 %.6f/%.6f measured %.6f/%.6f s final %.6f dB\n",
                    row.peakReduction * 0.01f, row.inputDbfs, row.exposure,
                    row.crossing63, row.crossing90,
                    measured.crossing63, measured.crossing90, measured.finalReduction);
    }
}

struct OptoOutputDynamics
{
    float finalReduction = 0.0f;
    float crossing90 = 0.0f;
    bool crossing90Found = false;
};

OptoOutputDynamics measureOptoOutputDynamics(float peakReduction,
                                              float inputDbfs,
                                              float exposureSeconds,
                                              bool limit)
{
    // Match the reference campaign's control/active output extraction. A
    // four-cycle moving-power envelope avoids comparing its rendered audio
    // metrics with the plugin's internal end-of-block meter.
    constexpr int kSampleRate = 48000;
    constexpr int kBlockSize = 64;
    constexpr int kEventStart = kSampleRate;
    constexpr int kEnvelopeSamples = 4 * kSampleRate / 1000;
    constexpr int kTailSamples = kSampleRate / 5;
    const int eventSamples = static_cast<int>(
        std::lround(exposureSeconds * kSampleRate));
    const int totalSamples = kEventStart + eventSamples + kTailSamples;
    const float baselineAmplitude = duskaudio::decibelsToGain(-40.0f);
    const float eventAmplitude = duskaudio::decibelsToGain(inputDbfs);

    MultiCompDSP control;
    MultiCompDSP active;
    prepareOptoDynamicsDsp(control, 0.0f);
    prepareOptoDynamicsDsp(active, peakReduction);
    control.setParameter(MultiCompDSP::Parameter::OptoLimit, limit ? 1.0f : 0.0f);
    active.setParameter(MultiCompDSP::Parameter::OptoLimit, limit ? 1.0f : 0.0f);
    std::vector<float> controlOutput(static_cast<size_t>(totalSamples));
    std::vector<float> activeOutput(static_cast<size_t>(totalSamples));
    std::array<float, kBlockSize> input{};
    std::array<float, kBlockSize> controlBlock{};
    std::array<float, kBlockSize> activeBlock{};
    for (int blockStart = 0; blockStart < totalSamples; blockStart += kBlockSize)
    {
        const int count = std::min(kBlockSize, totalSamples - blockStart);
        for (int i = 0; i < count; ++i)
        {
            const int sample = blockStart + i;
            const float amplitude = sample >= kEventStart
                    && sample < kEventStart + eventSamples
                ? eventAmplitude : baselineAmplitude;
            input[static_cast<size_t>(i)] = amplitude * std::sin(
                2.0f * kPi * 1000.0f * static_cast<float>(sample)
                / static_cast<float>(kSampleRate));
        }
        const float* inputs[] = {input.data()};
        float* controlOutputs[] = {controlBlock.data()};
        float* activeOutputs[] = {activeBlock.data()};
        control.processBlock(inputs, controlOutputs, 1, count);
        active.processBlock(inputs, activeOutputs, 1, count);
        std::copy_n(controlBlock.data(), count,
                    controlOutput.data() + blockStart);
        std::copy_n(activeBlock.data(), count,
                    activeOutput.data() + blockStart);
    }

    std::vector<double> controlPrefix(static_cast<size_t>(totalSamples + 1));
    std::vector<double> activePrefix(static_cast<size_t>(totalSamples + 1));
    for (int sample = 0; sample < totalSamples; ++sample)
    {
        const double controlSample = controlOutput[static_cast<size_t>(sample)];
        const double activeSample = activeOutput[static_cast<size_t>(sample)];
        controlPrefix[static_cast<size_t>(sample + 1)]
            = controlPrefix[static_cast<size_t>(sample)]
                + controlSample * controlSample;
        activePrefix[static_cast<size_t>(sample + 1)]
            = activePrefix[static_cast<size_t>(sample)]
                + activeSample * activeSample;
    }
    auto reductionAt = [&](int sample) {
        const int first = std::max(0, sample - kEnvelopeSamples / 2);
        const int last = std::min(totalSamples, first + kEnvelopeSamples);
        const double controlPower = controlPrefix[static_cast<size_t>(last)]
            - controlPrefix[static_cast<size_t>(first)];
        const double activePower = activePrefix[static_cast<size_t>(last)]
            - activePrefix[static_cast<size_t>(first)];
        return 10.0f * std::log10(static_cast<float>(
            std::max(controlPower, 1.0e-24) / std::max(activePower, 1.0e-24)));
    };
    auto medianReduction = [&](int first, int last) {
        std::vector<float> values;
        values.reserve(static_cast<size_t>(std::max(0, last - first)));
        for (int sample = first; sample < last; ++sample)
            values.push_back(reductionAt(sample));
        const auto middle = values.begin()
            + static_cast<std::ptrdiff_t>(values.size() / 2);
        std::nth_element(values.begin(), middle, values.end());
        return *middle;
    };

    const int latency = control.getLatencySamples();
    const int outputOn = kEventStart + latency;
    const int outputOff = outputOn + eventSamples;
    constexpr int kGuardSamples = 3 * kSampleRate / 1000;
    const float finalWindowSeconds = std::min(
        std::max(exposureSeconds * 0.40f, 0.004f), 0.050f);
    const int finalStart = std::max(
        outputOn + kGuardSamples,
        outputOff - static_cast<int>(std::lround(
            finalWindowSeconds * kSampleRate)));
    const int finalStop = std::max(finalStart + 1, outputOff - kGuardSamples);
    const float initialReduction = medianReduction(
        outputOn - kSampleRate / 10, outputOn - kGuardSamples);
    const float finalReduction = medianReduction(finalStart, finalStop);
    const float target = initialReduction
        + 0.90f * (finalReduction - initialReduction);
    const int attackStart = outputOn + kGuardSamples;
    const int attackStop = outputOff - kGuardSamples;
    float crossing90 = exposureSeconds;
    bool crossing90Found = false;
    for (int sample = attackStart; sample < attackStop; ++sample)
        if (reductionAt(sample) >= target)
        {
            crossing90 = static_cast<float>(sample - attackStart)
                / static_cast<float>(kSampleRate);
            crossing90Found = true;
            break;
        }
    return {finalReduction, crossing90, crossing90Found};
}

void testOptoLimitDynamics()
{
    struct Row
    {
        float peakReduction;
        float inputDbfs;
        float exposureSeconds;
        float finalReduction;
        float crossing90;
        bool heldOut;
    };
    // 2026-10-14 fixture gate (patch 55b): stale constants re-read with this test's own code (old rows: reference latency left in).
    constexpr std::array<Row, 12> rows{{
        {60.0f, -12.0f, 0.010f, 9.779569f, 0.000271f, false},
        {60.0f, -12.0f, 0.100f, 11.060040f, 0.005292f, false},
        {60.0f, -12.0f, 1.000f, 11.832684f, 0.034167f, false},
        {100.0f, -12.0f, 0.010f, 24.630692f, 0.001229f, false},
        {100.0f, -12.0f, 0.100f, 31.589275f, 0.019687f, false},
        {100.0f, -12.0f, 1.000f, 31.895535f, 0.021771f, false},
        {30.0f, -24.0f, 0.100f, 0.003595f, 0.000000f, true},
        {60.0f, -24.0f, 0.100f, 1.586796f, 0.032729f, true},
        {100.0f, -24.0f, 0.100f, 18.567860f, 0.011896f, true},
        {30.0f, -3.0f, 0.010f, 4.990586f, 0.000667f, true},
        {60.0f, -3.0f, 0.100f, 19.710287f, 0.010250f, true},
        {100.0f, -3.0f, 1.000f, 41.148148f, 0.033875f, true}
    }};
    float finalSquaredError = 0.0f;
    float finalWorstError = 0.0f;
    float crossingWorstError = 0.0f;
    float heldOutSquaredError = 0.0f;
    float heldOutWorstError = 0.0f;
    float heldOutCrossingWorstError = 0.0f;
    int fittedCount = 0;
    int heldOutCount = 0;
    bool allMeaningfulCrossingsFound = true;
    for (const auto& row : rows)
    {
        const auto measured = measureOptoOutputDynamics(
            row.peakReduction, row.inputDbfs, row.exposureSeconds, true);
        const float finalDelta = measured.finalReduction - row.finalReduction;
        const float crossingDelta = measured.crossing90 - row.crossing90;
        if (row.finalReduction > 0.1f)
            allMeaningfulCrossingsFound = allMeaningfulCrossingsFound
                && measured.crossing90Found;
        std::printf("opto Limit dynamics: PR %.1f input %.1f exposure %.3f "
                    "final ref/measured "
                    "%.6f/%.6f delta %+.6f dB; t90 ref/measured %.6f/%.6f "
                    "delta %+.6f s%s\n",
                    row.peakReduction * 0.01f, row.inputDbfs, row.exposureSeconds,
                    row.finalReduction, measured.finalReduction, finalDelta,
                    row.crossing90, measured.crossing90, crossingDelta,
                    row.heldOut ? " (held out)" : "");
        if (row.heldOut)
        {
            heldOutSquaredError += finalDelta * finalDelta;
            heldOutWorstError = std::max(heldOutWorstError, std::abs(finalDelta));
            if (row.finalReduction > 0.1f)
                heldOutCrossingWorstError = std::max(
                    heldOutCrossingWorstError, std::abs(crossingDelta));
            ++heldOutCount;
        }
        else
        {
            finalSquaredError += finalDelta * finalDelta;
            finalWorstError = std::max(finalWorstError, std::abs(finalDelta));
            crossingWorstError = std::max(crossingWorstError,
                                          std::abs(crossingDelta));
            ++fittedCount;
        }
    }
    const float finalRmsError = std::sqrt(finalSquaredError / fittedCount);
    const float heldOutRmsError = std::sqrt(heldOutSquaredError / heldOutCount);
    std::printf("opto Limit dynamics summary: final RMS %.6f dB worst %.6f dB; "
                "t90 worst %.6f s; held-out RMS %.6f dB worst %.6f dB "
                "t90 worst %.6f s\n",
                finalRmsError, finalWorstError, crossingWorstError,
                heldOutRmsError, heldOutWorstError,
                heldOutCrossingWorstError);
    require(allMeaningfulCrossingsFound
                && finalRmsError < 0.50f && finalWorstError < 0.80f
                && crossingWorstError < 0.013f
                && heldOutRmsError < 0.80f && heldOutWorstError < 1.50f
                && heldOutCrossingWorstError < 0.030f,
            "Opto Limit charge follows the measured duration and PR grid");
}

struct OptoReleaseLocalTaus
{
    float initialReduction = 0.0f;
    float earlyTau = 0.0f;
    float midTau = 0.0f;
    float lateTau = 0.0f;
};

OptoReleaseLocalTaus measureOptoReleaseLocalTaus(float peakReduction, float levelDbfs,
                                                  float exposureSeconds)
{
    constexpr int kSampleRate = 48000;
    constexpr int kBlockSize = 16;
    constexpr float kReleaseSeconds = 4.1f;
    MultiCompDSP dsp;
    prepareOptoDynamicsDsp(dsp, peakReduction);
    std::array<float, kBlockSize> input{};
    std::array<float, kBlockSize> output{};
    const float* inputs[] = {input.data()};
    float* outputs[] = {output.data()};
    int sampleCursor = 0;
    auto processLevel = [&](float levelDbfs, int samples, std::vector<float>* trace) {
        const float amplitude = duskaudio::decibelsToGain(levelDbfs);
        for (int offset = 0; offset < samples; offset += kBlockSize)
        {
            const int count = std::min(kBlockSize, samples - offset);
            for (int i = 0; i < count; ++i)
                input[static_cast<size_t>(i)] = amplitude * std::sin(
                    2.0f * kPi * 1000.0f * static_cast<float>(sampleCursor + i)
                    / static_cast<float>(kSampleRate));
            dsp.processBlock(inputs, outputs, 1, count);
            sampleCursor += count;
            if (trace != nullptr) trace->push_back(-dsp.getGainReduction());
        }
    };
    processLevel(-60.0f, kSampleRate, nullptr);
    processLevel(levelDbfs, static_cast<int>(std::lround(exposureSeconds * kSampleRate)), nullptr);
    const float initialReduction = -dsp.getGainReduction();
    std::vector<float> release;
    release.reserve(static_cast<size_t>(
        std::ceil(kReleaseSeconds * kSampleRate / kBlockSize)));
    processLevel(-60.0f, static_cast<int>(kReleaseSeconds * kSampleRate), &release);
    auto reductionAt = [&](float seconds) {
        const size_t index = std::min(release.size() - 1, static_cast<size_t>(
            std::lround(seconds * kSampleRate / kBlockSize)));
        return std::max(release[index], 1.0e-9f);
    };
    auto localTau = [&](float first, float last) {
        const float firstReduction = reductionAt(first);
        const float lastReduction = reductionAt(last);
        return (last - first) / std::log(firstReduction / lastReduction);
    };
    return {initialReduction, localTau(0.060f, 0.250f),
            localTau(0.250f, 1.000f), localTau(2.000f, 4.000f)};
}

void reportOptoReleaseLocalTaus()
{
    struct ExposureRow { float exposure, earlyTarget, midTarget, lateTarget; };
    constexpr std::array<ExposureRow, 4> rows{{
        {0.010f, 0.159f, 0.616f, 1.352f},
        {0.100f, 0.173f, 0.686f, 1.272f},
        {0.300f, 0.204f, 0.737f, 1.206f},
        {5.000f, 0.245f, 0.730f, 1.173f}
    }};
    for (const auto& row : rows)
    {
        const auto measured = measureOptoReleaseLocalTaus(60.0f, -24.0f, row.exposure);
        std::printf("opto release local tau: PR 0.6 exposure %.3f target %.3f/%.3f/%.3f "
                    "measured %.6f/%.6f/%.6f s initial %.6f dB\n",
                    row.exposure, row.earlyTarget, row.midTarget, row.lateTarget,
                    measured.earlyTau, measured.midTau, measured.lateTau,
                    measured.initialReduction);
    }
    for (const float peakReduction : {60.0f, 100.0f})
        for (const float exposure : {0.300f, 5.000f})
        {
            const auto measured = measureOptoReleaseLocalTaus(
                peakReduction, -24.0f, exposure);
            std::printf("opto release late invariance: PR %.1f exposure %.3f late %.6f s\n",
                        peakReduction * 0.01f, exposure, measured.lateTau);
        }
}

void testCrossoverFlatness()
{
    const float configurations[][3] = {{200.0f, 2000.0f, 8000.0f}, {100.0f, 1000.0f, 5000.0f}};
    for (const auto& cfg : configurations)
    {
        for (double sr : {44100.0, 48000.0, 96000.0})
        {
            for (const float frequency : {cfg[0], cfg[2],
                                           std::min(cfg[2] * 1.5f, static_cast<float>(sr * 0.45))})
            {
                DuskCrossover c1, c2, c3;
                c1.prepare(sr, cfg[0]); c2.prepare(sr, cfg[1]); c3.prepare(sr, cfg[2]);
                const int n = 16384;
                std::vector<float> sum(static_cast<size_t>(n)), original(static_cast<size_t>(n));
                for (int i = 0; i < n; ++i)
                {
                    const float x = 0.25f * std::sin(2.0f * kPi * frequency * static_cast<float>(i) / static_cast<float>(sr));
                    original[static_cast<size_t>(i)] = x;
                    float l0, h0, l1, h1, l2, h2;
                    c1.processStandard(x, l0, h0); c2.processStandard(h0, l1, h1); c3.processStandard(h1, l2, h2);
                    sum[static_cast<size_t>(i)] = l0 + l1 + l2 + h2;
                }
                const float ratio = rms(sum, 4096) / rms(original, 4096);
                require(std::abs(duskaudio::gainToDecibels(ratio)) < 0.1f, "standard LR4 magnitude reconstruction");
            }

            DuskCrossover standard;
            standard.prepare(sr, cfg[0]);
            auto branchLevel = [&, sr](float frequency, bool low) {
                standard.reset();
                std::vector<float> values(8192);
                for (int i = 0; i < 8192; ++i)
                {
                    const float x = std::sin(2.0f * kPi * frequency * static_cast<float>(i) / static_cast<float>(sr));
                    float l, h;
                    standard.processStandard(x, l, h);
                    values[static_cast<size_t>(i)] = low ? l : h;
                }
                return rms(values, 4096);
            };
            require(branchLevel(cfg[0] * 0.25f, true) > branchLevel(cfg[0] * 0.25f, false), "standard LR4 low edge magnitude");
            require(branchLevel(cfg[0] * 4.0f, false) > branchLevel(cfg[0] * 4.0f, true), "standard LR4 high edge magnitude");
        }
    }
    std::puts("LR4 standard magnitude flatness: 44.1/48/96 kHz, two 3-split configurations OK");
}

// The lowest corners at the highest host rates, where float coefficients put the poles off the corner they were
// designed for: the split summed up to 0.73 dB off flat.
void testCrossoverFlatnessAtHighRates()
{
    double worst = 0.0;
    // with the corners where the float path was worst at each rate, while it ran that low
    for (const double rate : {88200.0, 96000.0, 176400.0, 192000.0})
        for (const float corner : {20.0f, 25.0f, 30.0f, 35.79f, 40.0f, 44.64f, 60.0f, 74.32f, 78.21f, 172.81f})
            for (const double hz : {20.0, 30.0, 60.0})
            {
                DuskCrossover split;
                split.prepare(rate, corner);
                const int count = static_cast<int>(rate * 2.0), measure = static_cast<int>(rate);
                double inPower = 0.0, outPower = 0.0;
                for (int n = 0; n < count; ++n)
                {
                    const float x = static_cast<float>(0.25 * std::sin(2.0 * 3.14159265358979323846 * hz * n / rate));
                    float low, high;
                    split.processStandard(x, low, high);
                    if (n < measure) continue;
                    inPower += static_cast<double>(x) * x;
                    outPower += static_cast<double>(low + high) * (low + high);
                }
                const double error = std::abs(10.0 * std::log10(outPower / inPower));
                worst = std::isfinite(error) ? std::max(worst, error) : std::numeric_limits<double>::infinity();
            }
    std::printf("LR4 magnitude, corners of 20 to 173 Hz at 88.2 to 192 kHz: worst %.3f dB off flat\n", worst);
    require(worst < 0.06, "a low crossover sums flat at 88.2 to 192 kHz");
}

void testStaticCurves()
{
    const duskaudio::MultiCompMode modes[] = {
        duskaudio::MultiCompMode::Opto, duskaudio::MultiCompMode::FET, duskaudio::MultiCompMode::VCA,
        duskaudio::MultiCompMode::Bus, duskaudio::MultiCompMode::FetBlue, duskaudio::MultiCompMode::StudioVCA,
        duskaudio::MultiCompMode::Digital, duskaudio::MultiCompMode::Multiband};
    for (auto mode : modes)
    {
        const float quiet = renderSine(mode, 0.05f);
        const float medium = renderSine(mode, 0.25f);
        const float hot = renderSine(mode, 0.8f);
        require(std::isfinite(quiet) && std::isfinite(medium) && std::isfinite(hot), "static curve finite");
        require(quiet > 1.0e-5f && medium > 1.0e-5f && hot > 1.0e-5f,
                "static curve stimuli produce output");
        require(quiet <= medium * 1.05f && medium <= hot * 1.05f, "static curve monotonic");
    }
    const float inputDb = duskaudio::gainToDecibels(0.5f / std::sqrt(2.0f));
    const float expectedDb = inputDb - (inputDb - (-20.0f)) * (1.0f - 1.0f / 4.0f);
    const float digitalDb = duskaudio::gainToDecibels(renderSine(duskaudio::MultiCompMode::Digital, 0.5f));
    require(std::abs(digitalDb - expectedDb) < 2.0f, "digital static curve follows threshold/ratio math");
    std::puts("static curves: all eight modes finite and monotonic");
}

void configureStrongCompression(MultiCompDSP& dsp, int mode)
{
    dsp.setParameter(MultiCompDSP::Parameter::NoiseEnable, 0.0f);
    switch (static_cast<duskaudio::MultiCompMode>(mode))
    {
        case duskaudio::MultiCompMode::Opto:
            dsp.setParameter(MultiCompDSP::Parameter::OptoPeakReduction, 100.0f);
            break;
        case duskaudio::MultiCompMode::FET:
        case duskaudio::MultiCompMode::FetBlue:
            dsp.setParameter(MultiCompDSP::Parameter::FetInput, 10.0f);
            dsp.setParameter(MultiCompDSP::Parameter::FetThreshold, -30.0f);
            dsp.setParameter(MultiCompDSP::Parameter::FetAttack, 0.1f);
            dsp.setParameter(MultiCompDSP::Parameter::FetRelease, 50.0f);
            dsp.setParameter(MultiCompDSP::Parameter::FetRatio, 3.0f);
            break;
        case duskaudio::MultiCompMode::VCA:
            dsp.setParameter(MultiCompDSP::Parameter::VcaThreshold, -30.0f);
            dsp.setParameter(MultiCompDSP::Parameter::VcaRatio, 90.0f);   // knob position: ~16:1
            dsp.setParameter(MultiCompDSP::Parameter::VcaAttack, 0.1f);
            dsp.setParameter(MultiCompDSP::Parameter::VcaRelease, 50.0f);
            break;
        case duskaudio::MultiCompMode::Bus:
            dsp.setParameter(MultiCompDSP::Parameter::BusThreshold, -30.0f);
            dsp.setParameter(MultiCompDSP::Parameter::BusRatio, 2.0f);
            dsp.setParameter(MultiCompDSP::Parameter::BusAttack, 0.0f);
            dsp.setParameter(MultiCompDSP::Parameter::BusRelease, 0.0f);
            break;
        case duskaudio::MultiCompMode::StudioVCA:
            dsp.setParameter(MultiCompDSP::Parameter::StudioVcaThreshold, -30.0f);
            dsp.setParameter(MultiCompDSP::Parameter::StudioVcaRatio, 10.0f);
            dsp.setParameter(MultiCompDSP::Parameter::StudioVcaAttack, 0.3f);
            dsp.setParameter(MultiCompDSP::Parameter::StudioVcaRelease, 100.0f);
            break;
        case duskaudio::MultiCompMode::Digital:
            dsp.setParameter(MultiCompDSP::Parameter::DigitalThreshold, -30.0f);
            dsp.setParameter(MultiCompDSP::Parameter::DigitalRatio, 10.0f);
            dsp.setParameter(MultiCompDSP::Parameter::DigitalAttack, 0.1f);
            dsp.setParameter(MultiCompDSP::Parameter::DigitalRelease, 50.0f);
            break;
        case duskaudio::MultiCompMode::Multiband:
            for (int band = 0; band < duskaudio::kMultiCompBands; ++band)
            {
                dsp.setMultibandParameter(band, MultiCompDSP::MultibandParameter::Threshold, -30.0f);
                dsp.setMultibandParameter(band, MultiCompDSP::MultibandParameter::Ratio, 10.0f);
                dsp.setMultibandParameter(band, MultiCompDSP::MultibandParameter::Attack, 0.1f);
                dsp.setMultibandParameter(band, MultiCompDSP::MultibandParameter::Release, 50.0f);
            }
            break;
    }
}

// A one-sided step leaves a tail in the side chain's couplings, so the reference reduces more 170 ms after the step ends
// than right behind its edge. Measured on the reference with a constant-envelope pilot (fs / 4, -60 dBFS) in the channel
// linked to the step's: the mean gain over each window behind the edge. The reduction meter cannot show it: it also
// carries a 50 ms average of what the input element takes, which decays over the same time.
void testOptoChargesOnAfterStep()
{
    static constexpr int rest = 12000, step = 8192, tail = 9000, total = rest + step + tail;
    struct Window { int from, to; float reductionDb; };
    constexpr std::array<Window, 6> reference{{
        {0, 256, 22.55f}, {480, 528, 22.73f}, {1440, 1488, 22.89f}, {2880, 2928, 23.15f}, {4800, 4848, 23.38f},
        {7936, 8192, 23.56f}}};
    const auto pilot = [](float peakReduction)
    {
        MultiCompDSP dsp;
        dsp.prepare(48000.0, 256);
        dsp.setMode(static_cast<int>(duskaudio::MultiCompMode::Opto));
        dsp.setParameter(MultiCompDSP::Parameter::OptoPeakReduction, peakReduction);
        dsp.setParameter(MultiCompDSP::Parameter::OptoGain, 25.0f);
        dsp.setParameter(MultiCompDSP::Parameter::NoiseEnable, 0.0f);
        const int latency = dsp.getLatencySamples();
        std::vector<float> stepIn(static_cast<size_t>(total + 256)), pilotIn(stepIn.size()), a(stepIn.size()), b(stepIn.size());
        for (int i = 0; i < static_cast<int>(stepIn.size()); ++i)
        {
            stepIn[static_cast<size_t>(i)] = i >= rest && i < rest + step ? 0.8f : 0.0f;
            pilotIn[static_cast<size_t>(i)] = ((i & 3) < 2 ? 1.0e-3f : -1.0e-3f);
        }
        for (int at = 0; at + 256 <= static_cast<int>(stepIn.size()); at += 256)
        {
            const float* in[] = {stepIn.data() + at, pilotIn.data() + at};
            float* out[] = {a.data() + at, b.data() + at};
            dsp.processBlock(in, out, 2, 256);
        }
        b.erase(b.begin(), b.begin() + latency);
        return b;
    };
    const auto open = pilot(0.0f), reduced = pilot(100.0f);
    std::array<float, reference.size()> measured{};
    for (size_t k = 0; k < reference.size(); ++k)
    {
        double gain = 0.0;
        for (int i = reference[k].from; i < reference[k].to; ++i)
        {
            const size_t at = static_cast<size_t>(rest + step + i);
            gain += std::abs(static_cast<double>(reduced[at]) / open[at]);
        }
        measured[k] = static_cast<float>(-20.0 * std::log10(gain / (reference[k].to - reference[k].from)));
        std::printf("Opto after a step, %.1f ms: reference %.2f measured %.2f dB\n", reference[k].from / 48.0,
                    reference[k].reductionDb, measured[k]);
        require(std::abs(measured[k] - reference[k].reductionDb) < 0.5f,
                "Opto's gain after a one-sided step follows the reference");
    }
    require(measured.back() > measured.front() + 0.5f, "Opto keeps charging after a one-sided step ends");
}

void testEnvelopeAndReset()
{
    for (int mode = 0; mode < 8; ++mode)
    {
        MultiCompDSP dsp;
        dsp.prepare(48000.0, 256); dsp.setOversampling(0); dsp.setMode(mode);
        configureStrongCompression(dsp, mode);
        constexpr int kStepBlocks = 64;
        std::vector<float> reference(static_cast<size_t>(kStepBlocks * 256)), second(static_cast<size_t>(kStepBlocks * 256)), in(256), out(256);
        float attackReduction = 0.0f, firstReleaseReduction = 0.0f, settledReleaseReduction = 0.0f;
        for (int block = 0; block < kStepBlocks; ++block)
        {
            for (int i = 0; i < 256; ++i) in[static_cast<size_t>(i)] = block < kStepBlocks / 2 ? 0.8f : 0.0f;
            const float* ip[] = {in.data()}; float* op[] = {out.data()};
            dsp.processBlock(ip, op, 1, 256);
            std::copy(out.begin(), out.end(), reference.begin() + block * 256);
            if (block < kStepBlocks / 2)
                attackReduction = std::min(attackReduction, dsp.getGainReduction());
            if (block == kStepBlocks / 2) firstReleaseReduction = dsp.getGainReduction();
            if (block == kStepBlocks - 1) settledReleaseReduction = dsp.getGainReduction();
        }
        for (float x : reference) require(std::isfinite(x), "envelope step finite");
        require(rms(reference) > 1.0e-5f, "envelope/reset reference produces output");
        require(std::isfinite(attackReduction) && std::isfinite(firstReleaseReduction)
                    && std::isfinite(settledReleaseReduction), "envelope meter finite");
        std::printf("envelope release: mode=%d attack=%.4f first=%.4f settled=%.4f\n",
                    mode, attackReduction, firstReleaseReduction, settledReleaseReduction);
        require(attackReduction < -0.5f, "envelope stimulus establishes gain reduction");
        // OPTO keeps charging after a one-sided step instead: testOptoChargesOnAfterStep() reads its gain on the audio.
        if (mode != static_cast<int>(duskaudio::MultiCompMode::Opto))
            require(settledReleaseReduction > firstReleaseReduction + 0.05f,
                    "release returns toward unity at the configured time scale");
        dsp.reset();
        for (int block = 0; block < kStepBlocks; ++block)
        {
            for (int i = 0; i < 256; ++i) in[static_cast<size_t>(i)] = block < kStepBlocks / 2 ? 0.8f : 0.0f;
            const float* ip[] = {in.data()}; float* op[] = {out.data()};
            dsp.processBlock(ip, op, 1, 256);
            std::copy(out.begin(), out.end(), second.begin() + block * 256);
        }
        float maxDiff = 0.0f;
        for (size_t i = 0; i < reference.size(); ++i) maxDiff = std::max(maxDiff, std::abs(reference[i] - second[i]));
        require(maxDiff == 0.0f, "reset determinism");
    }
    std::puts("attack/release steps: finite; reset determinism: all eight modes OK");
}

void testMixBypassAndBlockEdges()
{
    MultiCompDSP dsp;
    dsp.prepare(48000.0, 256); dsp.setOversampling(0); dsp.setMode(6);
    std::vector<float> in(256), out(256), previous(256);
    for (int i = 0; i < 256; ++i) in[static_cast<size_t>(i)] = 0.4f * std::sin(2.0f * kPi * 440.0f * i / 48000.0f);
    const float* ip[] = {in.data()}; float* op[] = {out.data()};
    dsp.processBlock(ip, op, 1, 256);
    dsp.setMix(0.0f); dsp.processBlock(ip, op, 1, 256);
    float largestDelta = 0.0f;
    for (int i = 1; i < 256; ++i) largestDelta = std::max(largestDelta, std::abs(out[static_cast<size_t>(i)] - out[static_cast<size_t>(i - 1)]));
    require(largestDelta < 0.5f, "mix ramp bounded sample delta");
    MultiCompDSP bypassCheck;
    bypassCheck.prepare(48000.0, 256);
    bypassCheck.setOversampling(0);
    bypassCheck.setMode(static_cast<int>(duskaudio::MultiCompMode::Digital));
    // Real compression, not 1:1. With a unity ratio the active and bypassed
    // outputs are identical, so no assertion below can tell whether the
    // un-bypass actually happened.
    bypassCheck.setParameter(MultiCompDSP::Parameter::DigitalThreshold, -30.0f);
    bypassCheck.setParameter(MultiCompDSP::Parameter::DigitalRatio, 8.0f);
    std::vector<float> bypassInput(256), bypassOutput(256);
    const float* bypassIp[] = {bypassInput.data()}; float* bypassOp[] = {bypassOutput.data()};
    for (int block = 0; block < 10; ++block)
    {
        for (int i = 0; i < 256; ++i)
        {
            bypassInput[static_cast<size_t>(i)] = 0.1f + 0.0001f * static_cast<float>(block * 256 + i);
        }
        bypassCheck.processBlock(bypassIp, bypassOp, 1, 256);
    }
    bypassCheck.setBypass(true);
    for (int block = 0; block < 10; ++block)
    {
        for (int i = 0; i < 256; ++i)
        {
            bypassInput[static_cast<size_t>(i)] = 0.1f + 0.0001f * static_cast<float>(10 * 256 + block * 256 + i);
        }
        bypassCheck.processBlock(bypassIp, bypassOp, 1, 256);
        if (block == 9)
            for (int i = 0; i < 256; ++i)
            {
                const int absolute = 10 * 256 + block * 256 + i;
                const float expected = absolute >= bypassCheck.getLatencySamples() ? 0.1f + 0.0001f * static_cast<float>(absolute - bypassCheck.getLatencySamples()) : 0.0f;
                if (bypassOutput[static_cast<size_t>(i)] != expected)
                {
                    std::fprintf(stderr, "bypass mismatch i=%d out=%.9g expected=%.9g latency=%d\n", i, bypassOutput[static_cast<size_t>(i)], expected, bypassCheck.getLatencySamples());
                    require(false, "settled bypass is delayed bit-exact passthrough");
                }
            }
    }
    // Un-bypass the object that was actually bypassed. This previously cleared
    // bypass on `dsp`, which had never been bypassed, so the un-bypass path was
    // never exercised and the assertions below could not fail.
    bypassCheck.setBypass(false);
    float reentryDelta = 0.0f;
    float reentryMaxAbs = 0.0f;
    for (int block = 0; block < 4; ++block)
    {
        for (int i = 0; i < 256; ++i)
            bypassInput[static_cast<size_t>(i)] = 0.1f + 0.0001f * static_cast<float>(20 * 256 + block * 256 + i);
        bypassCheck.processBlock(bypassIp, bypassOp, 1, 256);
        for (int i = 0; i < 256; ++i)
        {
            const float sample = bypassOutput[static_cast<size_t>(i)];
            require(std::isfinite(sample), "bypass re-entry finite");
            reentryMaxAbs = std::max(reentryMaxAbs, std::abs(sample));
            if (i > 0)
                reentryDelta = std::max(reentryDelta,
                                        std::abs(sample - bypassOutput[static_cast<size_t>(i - 1)]));
        }
    }
    require(reentryDelta < 1.0f, "bypass toggle bounded sample delta");
    // The decisive assertion: with a real ratio the un-bypassed output must be
    // audibly BELOW the dry input it would pass while bypassed. Finiteness and
    // bounded deltas hold in both states, so only this one can distinguish them
    // and therefore only this one can fail if the un-bypass path breaks.
    const float dryPeakAtReentry = 0.1f + 0.0001f * static_cast<float>(20 * 256 + 4 * 256 - 1);
    require(reentryMaxAbs < dryPeakAtReentry * 0.9f, "bypass re-entry resumes compression");
    // Guard the vacuous case: an all-zero buffer would satisfy the bound above.
    require(reentryMaxAbs > 1.0e-4f, "bypass re-entry produced signal");
    std::array<float, 8> zeroFrameOutput{{101.25f, -202.5f, 303.75f, -404.0f,
                                          505.5f, -606.25f, 707.0f, -808.75f}};
    const auto zeroFrameSentinel = zeroFrameOutput;
    float* zeroFrameOp[] = {zeroFrameOutput.data()};
    dsp.processBlock(ip, zeroFrameOp, 1, 0);
    require(zeroFrameOutput == zeroFrameSentinel, "zero-frame process leaves output untouched");
    dsp.processBlock(ip, op, 1, 1);
    (void)previous;
    std::puts("mix ramp, bypass, zero-sample and single-sample blocks OK");
}

// --- global bypass toggle continuity, every mode --------------------------
//
// The owner's report: toggling the global Bypass switch while stereo audio is
// playing produced an audible artefact in every mode. Root cause, measured in
// `multi-comp-2-bypass-toggle-2026-09-18.md` (tools repo): the settled-bypass
// path returned early, so the 127-tap oversampler histories, every detector and
// feedback state, the dry-path delay, the mix/makeup ramps and the analog-noise
// LCG all froze, and the FET first-cycle helpers were cleared on top. Resuming
// spliced up-to-a-second-old state back onto live audio: 5e-4 .. 1.9e-2 peak
// error against a never-bypassed render, up to 1.35 dB of 50 ms level error,
// for as long as 2.6 s after the un-bypass crossfade.
//
// The contract asserted here is the one the fix (P0) and the owner's follow-up
// decision (P0b) established: a bypass is NOT an interruption of the signal
// path and NOT a lifecycle boundary. The whole chain keeps running while
// bypassed and merely emits the latency-aligned dry instead of its result, so
// once the 30 ms un-bypass crossfade is over the output must be the signal a
// never-bypassed render would have produced. Not close -- identical: both
// renders come from this one binary, on the same input, with nothing reset or
// re-armed in between, so anything other than a byte-for-byte match is stale
// state leaking across the toggle. The bound is therefore exact equality; there
// is no tolerance to tune.
//
// Three bit-exact assertions per mode, plus a non-vacuity gate:
//   * real gain reduction on the never-bypassed render (without it, bypassed
//     and processed audio would be the same signal and nothing below could
//     fail),
//   * everything before the first toggle matches the never-bypassed render
//     (the control: the two instances really are configured identically),
//   * the settled bypass emits the input delayed by getLatencySamples(),
//   * from un-bypass + 30 ms to the end it matches the never-bypassed render.
void makeBypassToggleStimulus(std::vector<float>& left, std::vector<float>& right,
                              int totalSamples, double sampleRate)
{
    // Four partials per channel under a slowly breathing envelope: continuous
    // programme-like content with a level that keeps moving, so the detectors
    // are never parked on a settled tone and the state that a bypass used to
    // freeze is always different from the state it resumes into. Different
    // partials and phases per channel so a stereo-link defect cannot hide.
    constexpr double twoPi = 6.283185307179586476;
    left.assign(static_cast<size_t>(totalSamples), 0.0f);
    right.assign(static_cast<size_t>(totalSamples), 0.0f);
    for (int i = 0; i < totalSamples; ++i)
    {
        const double t = static_cast<double>(i) / sampleRate;
        const double envelope = 0.55 + 0.30 * std::sin(twoPi * 0.37 * t)
                                     + 0.10 * std::sin(twoPi * 1.70 * t + 1.1);
        const double l = 0.45 * std::sin(twoPi * 110.00 * t)
                       + 0.28 * std::sin(twoPi * 277.18 * t + 0.9)
                       + 0.17 * std::sin(twoPi * 659.26 * t + 2.1)
                       + 0.10 * std::sin(twoPi * 1318.51 * t + 4.0);
        const double r = 0.42 * std::sin(twoPi * 110.00 * t + 0.6)
                       + 0.30 * std::sin(twoPi * 329.63 * t + 2.4)
                       + 0.15 * std::sin(twoPi * 554.37 * t + 0.3)
                       + 0.11 * std::sin(twoPi * 1479.98 * t + 5.2);
        left[static_cast<size_t>(i)] = static_cast<float>(0.5 * envelope * l);
        right[static_cast<size_t>(i)] = static_cast<float>(0.5 * envelope * r);
    }
}

void configureBypassToggleMode(MultiCompDSP& dsp, duskaudio::MultiCompMode mode)
{
    // The knob sets the P0 diagnostic used, chosen for 6-12 dB of real gain
    // reduction on programme material (tools repo,
    // plugins/MultiComp/tests/bypass/bypass_toggle.py).
    using Parameter = MultiCompDSP::Parameter;
    using Band = MultiCompDSP::MultibandParameter;
    switch (mode)
    {
        case duskaudio::MultiCompMode::Opto:
            dsp.setParameter(Parameter::OptoPeakReduction, 45.0f);
            break;
        case duskaudio::MultiCompMode::FET:
            dsp.setParameter(Parameter::FetInput, 0.0f);
            dsp.setParameter(Parameter::FetRatio, 1.0f);
            dsp.setParameter(Parameter::FetAttack, 0.2f);
            dsp.setParameter(Parameter::FetRelease, 400.0f);
            break;
        case duskaudio::MultiCompMode::VCA:
            dsp.setParameter(Parameter::VcaThreshold, -26.0f);
            dsp.setParameter(Parameter::VcaRatio, 62.0f);
            dsp.setParameter(Parameter::VcaAttack, 1.0f);
            dsp.setParameter(Parameter::VcaRelease, 100.0f);
            break;
        case duskaudio::MultiCompMode::Bus:
            dsp.setParameter(Parameter::BusThreshold, 0.0f);
            dsp.setParameter(Parameter::BusRatio, 1.0f);
            dsp.setParameter(Parameter::BusAttack, 2.0f);
            dsp.setParameter(Parameter::BusRelease, 1.0f);
            break;
        case duskaudio::MultiCompMode::Digital:
            dsp.setParameter(Parameter::DigitalThreshold, -28.0f);
            dsp.setParameter(Parameter::DigitalRatio, 4.0f);
            dsp.setParameter(Parameter::DigitalAttack, 10.0f);
            dsp.setParameter(Parameter::DigitalRelease, 100.0f);
            break;
        case duskaudio::MultiCompMode::Multiband:
            for (int band = 0; band < duskaudio::kMultiCompBands; ++band)
            {
                dsp.setMultibandParameter(band, Band::Threshold, -30.0f);
                dsp.setMultibandParameter(band, Band::Ratio, 4.0f);
            }
            break;
        case duskaudio::MultiCompMode::FetBlue:
        case duskaudio::MultiCompMode::StudioVCA:
            break;
    }
}

int renderBypassToggle(duskaudio::MultiCompMode mode, bool toggle,
                       const std::vector<float>& inputLeft,
                       const std::vector<float>& inputRight,
                       std::vector<float>& outputLeft,
                       std::vector<float>& outputRight,
                       std::vector<float>& gainReductionTrace,
                       int bypassOnSample, int bypassOffSample)
{
    constexpr int blockSize = 256;
    MultiCompDSP dsp;
    dsp.setMode(static_cast<int>(mode));
    dsp.setOversampling(kOversampling2xSetting);
    configureBypassToggleMode(dsp, mode);
    // Analog noise is deliberately left at its shipping default (on): its LCG
    // is one of the histories a settled bypass used to freeze, and both renders
    // advance it identically, so it costs nothing and covers one more mechanism.
    dsp.prepare(48000.0, blockSize);

    const int totalSamples = static_cast<int>(inputLeft.size());
    outputLeft.assign(inputLeft.size(), 0.0f);
    outputRight.assign(inputRight.size(), 0.0f);
    gainReductionTrace.clear();
    std::array<float, blockSize> blockLeft{}, blockRight{}, blockOutLeft{}, blockOutRight{};
    const float* inputs[] = {blockLeft.data(), blockRight.data()};
    float* outputs[] = {blockOutLeft.data(), blockOutRight.data()};
    for (int start = 0; start < totalSamples; start += blockSize)
    {
        if (toggle && start == bypassOnSample) dsp.setBypass(true);
        if (toggle && start == bypassOffSample) dsp.setBypass(false);
        const int count = std::min(blockSize, totalSamples - start);
        std::copy_n(inputLeft.begin() + start, count, blockLeft.begin());
        std::copy_n(inputRight.begin() + start, count, blockRight.begin());
        dsp.processBlock(inputs, outputs, 2, count);
        std::copy_n(blockOutLeft.begin(), count, outputLeft.begin() + start);
        std::copy_n(blockOutRight.begin(), count, outputRight.begin() + start);
        gainReductionTrace.push_back(dsp.getGainReduction());
    }
    return dsp.getLatencySamples();
}

void testBypassToggleResumesWithoutGlitch()
{
    constexpr int blockSize = 256;
    constexpr int sampleRate = 48000;
    constexpr int totalSamples = 4 * sampleRate;
    constexpr int bypassOnSample = 2 * sampleRate;
    // The first block boundary at or after 3.000 s -- 144000 is not a multiple
    // of 256, and the host can only toggle on a boundary.
    constexpr int bypassOffSample = ((3 * sampleRate + blockSize - 1) / blockSize) * blockSize;
    constexpr int crossfadeSamples = 30 * sampleRate / 1000;   // kBypassRampMs
    static_assert(bypassOnSample % blockSize == 0, "bypass ON must be block aligned");
    static_assert(bypassOffSample == 144128, "bypass OFF is the first boundary at or after 3.000 s");
    static_assert(bypassOffSample + crossfadeSamples < totalSamples,
                  "the render has to outlast the un-bypass crossfade");

    std::vector<float> inputLeft, inputRight;
    makeBypassToggleStimulus(inputLeft, inputRight, totalSamples, sampleRate);

    struct Mode { const char* name; duskaudio::MultiCompMode mode; };
    constexpr std::array<Mode, 6> modes{{
        {"OPTO", duskaudio::MultiCompMode::Opto},
        {"FET", duskaudio::MultiCompMode::FET},
        {"VCA", duskaudio::MultiCompMode::VCA},
        {"BUS", duskaudio::MultiCompMode::Bus},
        {"Digital", duskaudio::MultiCompMode::Digital},
        {"Multiband", duskaudio::MultiCompMode::Multiband},
    }};

    for (const auto& entry : modes)
    {
        std::vector<float> toggledLeft, toggledRight, neverLeft, neverRight;
        std::vector<float> toggledGr, neverGr;
        const int latency = renderBypassToggle(
            entry.mode, true, inputLeft, inputRight, toggledLeft, toggledRight,
            toggledGr, bypassOnSample, bypassOffSample);
        const int neverLatency = renderBypassToggle(
            entry.mode, false, inputLeft, inputRight, neverLeft, neverRight,
            neverGr, bypassOnSample, bypassOffSample);

        std::vector<float> sortedGr = neverGr;
        std::sort(sortedGr.begin(), sortedGr.end());
        const float medianGr = sortedGr[sortedGr.size() / 2];

        float preToggle = 0.0f, settled = 0.0f, resume = 0.0f;
        int lastAudibleResume = -1;
        for (int i = 0; i < bypassOnSample; ++i)
        {
            preToggle = std::max(preToggle,
                std::abs(toggledLeft[static_cast<size_t>(i)] - neverLeft[static_cast<size_t>(i)]));
            preToggle = std::max(preToggle,
                std::abs(toggledRight[static_cast<size_t>(i)] - neverRight[static_cast<size_t>(i)]));
        }
        for (int i = bypassOnSample + crossfadeSamples; i < bypassOffSample; ++i)
        {
            const float dryLeft = i >= latency ? inputLeft[static_cast<size_t>(i - latency)] : 0.0f;
            const float dryRight = i >= latency ? inputRight[static_cast<size_t>(i - latency)] : 0.0f;
            settled = std::max(settled, std::abs(toggledLeft[static_cast<size_t>(i)] - dryLeft));
            settled = std::max(settled, std::abs(toggledRight[static_cast<size_t>(i)] - dryRight));
        }
        for (int i = bypassOffSample + crossfadeSamples; i < totalSamples; ++i)
        {
            const float difference = std::max(
                std::abs(toggledLeft[static_cast<size_t>(i)] - neverLeft[static_cast<size_t>(i)]),
                std::abs(toggledRight[static_cast<size_t>(i)] - neverRight[static_cast<size_t>(i)]));
            resume = std::max(resume, difference);
            if (difference >= 1.0e-3f) lastAudibleResume = i;
        }
        const double audibleMs = lastAudibleResume < 0 ? 0.0
            : static_cast<double>(lastAudibleResume + 1 - (bypassOffSample + crossfadeSamples))
                  / sampleRate * 1000.0;

        std::printf("bypass toggle %-9s latency %3d GR median %7.2f dB | "
                    "pre-toggle %.6e settled-dry %.6e resume %.6e "
                    "(>1e-3 for %.1f ms)\n",
                    entry.name, latency, static_cast<double>(medianGr),
                    static_cast<double>(preToggle), static_cast<double>(settled),
                    static_cast<double>(resume), audibleMs);

        const std::string label = std::string("bypass toggle [") + entry.name + "] ";
        require(latency == neverLatency,
                (label + "reports the same latency with and without a bypass").c_str());
        // Non-vacuity first: with no gain reduction the bypassed and processed
        // paths carry the same signal and none of the assertions below could
        // tell a resumed chain from a frozen one.
        require(medianGr <= -3.0f,
                (label + "stimulus drives real gain reduction").c_str());
        require(preToggle == 0.0f,
                (label + "toggled and never-bypassed renders are identical before the toggle").c_str());
        require(settled == 0.0f,
                (label + "settled bypass is the latency-aligned input, bit for bit").c_str());
        require(resume == 0.0f,
                (label + "un-bypass resumes the never-bypassed signal, bit for bit").c_str());
    }
    std::puts("bypass toggle: all six modes resume bit-identically after the 30 ms crossfade");
}

// A session saved bypassed reopens with Bypass already on when the host activates the instance, and an offline
// bounce prepares it again the same way. Until 2026-11-05 prepare() started the bypass ramp at "processed"
// whatever the parameter said (reset() already followed it), so every such activation crossfaded out of the
// processed signal over the 30 ms ramp. The contract: an instance prepared while bypassed emits the
// latency-aligned input from its first sample, bit for bit, in every mode; so does one prepared again (a host
// deactivate / activate) after it ran processed and was then bypassed. Exact equality, as in the toggle test:
// both sides come from one binary with nothing in between.
void testBypassAtActivationEmitsAlignedDry()
{
    static constexpr int blockSize = 256;   // static: the render lambda sizes arrays with it uncaptured (MSVC C2975)
    constexpr int sampleRate = 48000;
    constexpr int totalSamples = sampleRate / 4;              // 250 ms, well past the 30 ms ramp
    constexpr int rampSamples = 30 * sampleRate / 1000;       // kBypassRampMs
    constexpr std::array<const char*, duskaudio::kMultiCompModes> kNames{{
        "OPTO", "FET BLACK", "VCA", "BUS", "FET BLUE", "Studio VCA", "Digital", "Multiband"}};
    std::vector<float> inputLeft, inputRight;
    makeBypassToggleStimulus(inputLeft, inputRight, totalSamples, sampleRate);

    const auto render = [&](MultiCompDSP& dsp, std::vector<float>& left, std::vector<float>& right) {
        left.assign(inputLeft.size(), 0.0f);
        right.assign(inputRight.size(), 0.0f);
        std::array<float, blockSize> blockLeft{}, blockRight{}, blockOutLeft{}, blockOutRight{};
        const float* inputs[] = {blockLeft.data(), blockRight.data()};
        float* outputs[] = {blockOutLeft.data(), blockOutRight.data()};
        for (int start = 0; start < totalSamples; start += blockSize)
        {
            const int count = std::min(blockSize, totalSamples - start);
            std::copy_n(inputLeft.begin() + start, count, blockLeft.begin());
            std::copy_n(inputRight.begin() + start, count, blockRight.begin());
            dsp.processBlock(inputs, outputs, 2, count);
            std::copy_n(blockOutLeft.begin(), count, left.begin() + start);
            std::copy_n(blockOutRight.begin(), count, right.begin() + start);
        }
    };
    // Largest |output - input delayed by the latency| over [from, to).
    const auto fromAlignedDry = [&](const std::vector<float>& left, const std::vector<float>& right,
                                    int latency, int from, int to) {
        float worst = 0.0f;
        for (int i = from; i < to; ++i)
        {
            const float dryLeft = i >= latency ? inputLeft[static_cast<size_t>(i - latency)] : 0.0f;
            const float dryRight = i >= latency ? inputRight[static_cast<size_t>(i - latency)] : 0.0f;
            worst = std::max(worst, std::abs(left[static_cast<size_t>(i)] - dryLeft));
            worst = std::max(worst, std::abs(right[static_cast<size_t>(i)] - dryRight));
        }
        return worst;
    };

    for (int modeIndex = 0; modeIndex < duskaudio::kMultiCompModes; ++modeIndex)
    {
        const auto mode = static_cast<duskaudio::MultiCompMode>(modeIndex);
        const std::string label = std::string("bypass at activation [")
            + kNames[static_cast<size_t>(modeIndex)] + "] ";
        const auto configure = [&](MultiCompDSP& dsp) {
            dsp.setMode(modeIndex);
            dsp.setOversampling(kOversampling2xSetting);
            configureBypassToggleMode(dsp, mode);
        };

        // Control: processed, the ramp window differs from the aligned dry, so a crossfade out of it is visible.
        std::vector<float> processedLeft, processedRight;
        MultiCompDSP processed;
        configure(processed);
        processed.prepare(sampleRate, blockSize);
        render(processed, processedLeft, processedRight);
        const float processedDifference = fromAlignedDry(processedLeft, processedRight,
                                                         processed.getLatencySamples(), 0, rampSamples);

        // A: bypassed before the first prepare.
        std::vector<float> freshLeft, freshRight;
        MultiCompDSP fresh;
        configure(fresh);
        fresh.setBypass(true);
        fresh.prepare(sampleRate, blockSize);
        render(fresh, freshLeft, freshRight);
        const float freshDifference = fromAlignedDry(freshLeft, freshRight, fresh.getLatencySamples(),
                                                     0, totalSamples);

        // B: ran processed, then bypassed, then prepared again.
        std::vector<float> againLeft, againRight;
        MultiCompDSP again;
        configure(again);
        again.prepare(sampleRate, blockSize);
        render(again, againLeft, againRight);
        again.setBypass(true);
        again.prepare(sampleRate, blockSize);
        render(again, againLeft, againRight);
        const float againDifference = fromAlignedDry(againLeft, againRight, again.getLatencySamples(),
                                                     0, totalSamples);

        std::printf("bypass at activation %-10s latency %3d | processed vs dry in the ramp %.3e | "
                    "bypassed at first prepare %.3e | re-prepared bypassed %.3e\n",
                    kNames[static_cast<size_t>(modeIndex)], fresh.getLatencySamples(),
                    static_cast<double>(processedDifference), static_cast<double>(freshDifference),
                    static_cast<double>(againDifference));
        require(processedDifference > 1.0e-3f,
                (label + "the processed render differs from the dry inside the ramp window").c_str());
        require(freshDifference == 0.0f,
                (label + "prepared while bypassed, the output is the aligned input from sample 0").c_str());
        require(againDifference == 0.0f,
                (label + "prepared again while bypassed, the output is the aligned input from sample 0").c_str());
    }
    std::puts("bypass at activation: every mode emits the aligned input from its first sample");
}

float renderNeutralSine(int oversampling, float mix, float frequency = 997.0f)
{
    MultiCompDSP dsp;
    dsp.prepare(48000.0, 256);
    dsp.setMode(static_cast<int>(duskaudio::MultiCompMode::Digital));
    dsp.setOversampling(oversampling);
    dsp.setMix(mix);
    dsp.setParameter(MultiCompDSP::Parameter::DigitalThreshold, 0.0f);
    dsp.setParameter(MultiCompDSP::Parameter::DigitalRatio, 1.0f);
    dsp.setParameter(MultiCompDSP::Parameter::DigitalLookahead, 0.0f);
    dsp.setParameter(MultiCompDSP::Parameter::NoiseEnable, 0.0f);
    std::vector<float> in(256), out(256);
    float result = 0.0f;
    for (int block = 0; block < 32; ++block)
    {
        for (int i = 0; i < 256; ++i)
            in[static_cast<size_t>(i)] = 0.25f * std::sin(2.0f * kPi * frequency * static_cast<float>(block * 256 + i) / 48000.0f);
        const float* ip[] = {in.data()}; float* op[] = {out.data()};
        dsp.processBlock(ip, op, 1, 256);
        if (block >= 28) for (float x : out) result += x * x;
    }
    return std::sqrt(result / (4.0f * 256.0f));
}

float renderLookaheadSine(float mix, float frequency, float lookaheadMs)
{
    MultiCompDSP dsp;
    dsp.prepare(48000.0, 256);
    dsp.setMode(static_cast<int>(duskaudio::MultiCompMode::Digital));
    dsp.setOversampling(0);
    dsp.setMix(100.0f);
    dsp.setParameter(MultiCompDSP::Parameter::DigitalThreshold, 0.0f);
    dsp.setParameter(MultiCompDSP::Parameter::DigitalRatio, 1.0f);
    dsp.setParameter(MultiCompDSP::Parameter::DigitalMix, mix);
    dsp.setParameter(MultiCompDSP::Parameter::DigitalLookahead, lookaheadMs);
    dsp.setParameter(MultiCompDSP::Parameter::NoiseEnable, 0.0f);
    std::vector<float> in(256), out(256);
    float result = 0.0f;
    for (int block = 0; block < 32; ++block)
    {
        for (int i = 0; i < 256; ++i)
            in[static_cast<size_t>(i)] = 0.25f * std::sin(2.0f * kPi * frequency * static_cast<float>(block * 256 + i) / 48000.0f);
        const float* ip[] = {in.data()}; float* op[] = {out.data()};
        dsp.processBlock(ip, op, 1, 256);
        if (block >= 28) for (float x : out) result += x * x;
    }
    return std::sqrt(result / (4.0f * 256.0f));
}

void testFourTimesHighFrequencyMixCoherence()
{
    const float fullWet = renderNeutralSine(2, 100.0f, 18000.0f);
    const float halfMix = renderNeutralSine(2, 50.0f, 18000.0f);
    const float lossDb = duskaudio::gainToDecibels(halfMix / std::max(fullWet, 1.0e-9f));
    std::printf("4x 18 kHz mix coherence: full-wet %.9g half-mix %.9g delta %.5f dB\n",
                fullWet, halfMix, lossDb);
    require(std::abs(lossDb) < 0.1f, "4x 18 kHz dry and wet remain phase coherent at 50% mix");
}

void testTruePeakOversampledPhaseInterpolation()
{
    duskaudio::MultiCompTruePeakDetector detector;
    detector.prepare();
    const float current = detector.processSample(0.0f, 0);
    const float next = detector.processSample(1.0f, 0);
    float minimum = next, maximum = current;
    for (int phase = 0; phase < 4; ++phase)
    {
        const float value = duskaudio::interpolateOversampledSidechain(current, next, phase, 4);
        minimum = std::min(minimum, value);
        maximum = std::max(maximum, value);
    }
    const float spread = maximum - minimum;
    std::printf("true-peak 4x detector phases: held spread 0; interpolated spread %.6f\n", spread);
    require(spread > 0.5f, "fast true-peak transient changes across oversampled detector phases");
}

// The interpolated points of a steady signal lie on it: none reads above its peak, at DC or up to 15 kHz.
void testTruePeakReadsASteadyToneAtItsPeak()
{
    using Quality = duskaudio::MultiCompTruePeakDetector::Quality;
    for (const auto quality : {Quality::Standard4x, Quality::High8x})
        for (const double hz : {0.0, 100.0, 1000.0, 3000.0, 6000.0, 10000.0, 15000.0})
        {
            duskaudio::MultiCompTruePeakDetector detector;
            detector.prepare();
            detector.setQuality(quality);
            const double step = 2.0 * 3.14159265358979323846 * hz / 48000.0, start = hz > 0.0 ? 0.31 : 1.5707963267948966;
            float peak = 0.0f;
            for (int i = 0; i < 24000; ++i)
            {
                const float reading = detector.processSample(static_cast<float>(0.5 * std::sin(step * i + start)), 0);
                if (i >= 32) peak = std::max(peak, reading);
            }
            const double error = 20.0 * std::log10(static_cast<double>(peak) / 0.5);
            std::printf("true peak %s, %5.0f Hz: %+.3f dB\n", quality == Quality::High8x ? "8X" : "4X", hz, error);
            require(std::abs(error) < 0.2, "the true-peak detector reads a steady tone at its peak");
        }
}

int detectorGainReductionOnset(int oversampling)
{
    MultiCompDSP dsp;
    dsp.setMode(static_cast<int>(duskaudio::MultiCompMode::Digital));
    dsp.setOversampling(oversampling);
    dsp.setParameter(MultiCompDSP::Parameter::ExternalSidechain, 1.0f);
    dsp.setParameter(MultiCompDSP::Parameter::DigitalThreshold, -1.0f);
    dsp.setParameter(MultiCompDSP::Parameter::DigitalRatio, 20.0f);
    dsp.setParameter(MultiCompDSP::Parameter::DigitalKnee, 0.0f);
    dsp.setParameter(MultiCompDSP::Parameter::DigitalAttack, 0.01f);
    dsp.setParameter(MultiCompDSP::Parameter::DigitalRelease, 100.0f);
    dsp.setParameter(MultiCompDSP::Parameter::DigitalLookahead, 0.0f);
    dsp.setParameter(MultiCompDSP::Parameter::DigitalAdaptive, 0.0f);
    dsp.setParameter(MultiCompDSP::Parameter::NoiseEnable, 0.0f);
    dsp.prepare(48000.0, 1);

    float input = 0.25f, sidechain = 0.0f, output = 0.0f;
    const float* inputs[] = {&input};
    const float* sidechains[] = {&sidechain};
    float* outputs[] = {&output};
    constexpr int stepSample = 8;
    for (int sample = 0; sample < 16; ++sample)
    {
        sidechain = sample >= stepSample ? 1.0f : 0.0f;
        dsp.processBlockExternal(inputs, sidechains, outputs, 1, 1);
        if (dsp.getGainReduction() < -0.0001f)
            return sample;
    }
    return -1;
}

void testOversampledDetectorHasNativeRateStepTiming()
{
    const int oneXOnset = detectorGainReductionOnset(0);
    const int fourXOnset = detectorGainReductionOnset(2);
    std::printf("sidechain step at 8: 1x GR onset %d; 4x GR onset %d\n",
                oneXOnset, fourXOnset);
    require(oneXOnset == 8 && fourXOnset == oneXOnset,
            "4x detector gain reduction starts on the same native sample as 1x");
}

// Independent classic reference: an L-entry circular history, rather than the
// production 128-entry masked ring. Preserve float accumulation order for the
// zero-ULP contract, but do not use production descriptors, taps, or FIR code.
template <size_t Length, size_t SideCount>
struct ClassicReferenceFir
{
    std::array<float, Length> history{};
    size_t next = 0;
    void push(float value)
    {
        history[next] = value;
        next = (next + 1) % Length;
    }
    float convolve(const std::array<float, SideCount>& taps) const
    {
        const auto ago = [&](size_t age) {
            return history[(next + Length - 1 - age) % Length];
        };
        float result = 0.5f * ago(Length / 2);
        for (size_t side = 0; side < SideCount; ++side)
        {
            const size_t offset = 2 * side + 1;
            result += taps[side] * (ago(Length / 2 - offset)
                                    + ago(Length / 2 + offset));
        }
        return result;
    }
};

struct ClassicOversamplerReference
{
    static constexpr std::array<float, 12> stageA{{
        0.3168690344f, -0.1018442627f, 0.0567777617f, -0.0362614803f,
        0.0242159187f, -0.0162814078f, 0.0107858313f, -0.0069217143f,
        0.0042343916f, -0.0024153268f, 0.0012438004f, -0.0006166386f}};
    static constexpr std::array<float, 4> stageB{{
        0.3048934958f, -0.0712879483f, 0.0197218961f, -0.0034083969f}};
    ClassicReferenceFir<47, 12> upA, downA;
    ClassicReferenceFir<15, 4> upB, downB;

    float process(float input, int factor)
    {
        if (factor == 1) return input;
        std::array<float, 2> outer{};
        for (int phase = 0; phase < 2; ++phase)
        {
            upA.push(phase == 0 ? input : 0.0f);
            outer[phase] = 2.0f * upA.convolve(stageA);
        }
        for (float sample : outer)
        {
            if (factor == 4)
            {
                for (int phase = 0; phase < 2; ++phase)
                {
                    upB.push(phase == 0 ? sample : 0.0f);
                    downB.push(2.0f * upB.convolve(stageB));
                }
                sample = downB.convolve(stageB);
            }
            downA.push(sample);
        }
        return downA.convolve(stageA);
    }
};

void testClassicOversamplerByteIdentity()
{
    std::array<float, 4096> input{};
    uint32_t seed = 0x47a127u;
    for (float& sample : input)
    {
        seed = seed * 1664525u + 1013904223u;
        sample = static_cast<float>(seed >> 8) / 8388608.0f - 1.0f;
    }
    // Compare every interpolated phase as well as the decimated signal.
    // Odd lengths cross the vector tails and alternate with short host blocks.
    const auto compareBlocks = [&](auto scalar) {
        using Stage = decltype(scalar);
        Stage block;
        std::array<float, Stage::blockScratch(129)> work{};
        std::array<float, 129 * 4> phases{};
        std::array<float, 129> rendered{};
        int offset = 0, differences = 0;
        float peak = 0.0f;
        for (int factor : {2, 4, 1, 4, 2})
        {
            scalar.setFactor(factor);
            block.setFactor(factor);
            for (int n : {129, 1, 7, 16, 13, 32, 3, 64})
            {
                block.upsampleBlock(input.data() + offset, n, phases.data(), work.data());
                block.downsampleBlock(phases.data(), n, rendered.data(), work.data());
                for (int i = 0; i < n; ++i)
                {
                    float reference[4]{};
                    scalar.upsampleSample(input[static_cast<size_t>(offset++)], reference);
                    const float expected = scalar.downsampleSample(reference);
                    peak = std::max(peak, std::abs(expected));
                    if (std::memcmp(reference, phases.data() + i * factor, sizeof(float) * factor)
                        || std::memcmp(&expected, rendered.data() + i, sizeof(float)))
                        ++differences;
                }
            }
        }
        std::printf("polyphase blocks: %d differences in %d frames, peak %.6f\n", differences, offset, peak);
        require(peak > 0.1f && differences == 0, "block oversampling matches every scalar phase and output");
    };
    compareBlocks(duskaudio::MultiCompOversampler{});
    compareBlocks(duskaudio::MultiCompOversamplerWide{});
    for (int factor : {1, 2, 4})
    {
        duskaudio::Oversampler actual;
        actual.setFactor(factor);
        // Re-run after reset to cover dirty FIR histories as well as startup.
        for (int pass = 0; pass < 2; ++pass)
        {
            actual.reset();
            ClassicOversamplerReference reference;
            std::array<float, 4096> expected{}, rendered{};
            size_t differingSamples = 0;
            for (size_t i = 0; i < input.size(); ++i)
            {
                expected[i] = reference.process(input[i], factor);
                rendered[i] = actual.processSample(input[i], [](float x) { return x; });
                if (std::memcmp(&expected[i], &rendered[i], sizeof(float)) != 0)
                    ++differingSamples;
            }
            const float expectedLatency = factor == 1 ? 0.0f : factor == 2 ? 23.0f : 26.5f;
            std::printf("classic FIR: factor=%d pass=%d differing_samples=%zu/4096 latency=%.1f\n",
                        factor, pass, differingSamples, actual.latency());
            require(std::memcmp(expected.data(), rendered.data(), sizeof(expected)) == 0,
                    "classic alias is byte-identical to independent 47-tap reference (0 ULP)");
            require(actual.latency() == expectedLatency, "classic latency remains 0/23/26.5");
        }
    }
}

struct OversamplerImpulseMeasurement
{
    static constexpr int impulseAt = 100;
    std::array<float, 1024> output{};
    double centroid = 0.0;
    double energy = 0.0;
    float latency = 0.0f;
    double magnitudeDb(double frequency) const
    {
        double real = 0.0, imaginary = 0.0;
        constexpr double pi = 3.14159265358979323846;
        for (size_t i = 0; i < output.size(); ++i)
        {
            const double angle = 2.0 * pi * frequency * static_cast<double>(i) / 44100.0;
            real += output[i] * std::cos(angle);
            imaginary -= output[i] * std::sin(angle);
        }
        return 20.0 * std::log10(std::hypot(real, imaginary));
    }
};

template <class Oversampler>
OversamplerImpulseMeasurement measureOversamplerImpulse(Oversampler& os)
{
    OversamplerImpulseMeasurement result;
    os.reset();
    result.latency = os.latency();
    for (size_t i = 0; i < result.output.size(); ++i)
    {
        result.output[i] = os.processSample(
            i == OversamplerImpulseMeasurement::impulseAt ? 1.0f : 0.0f,
            [](float x) { return x; });
        const double power = static_cast<double>(result.output[i]) * result.output[i];
        result.energy += power;
        result.centroid += (static_cast<double>(i) - OversamplerImpulseMeasurement::impulseAt) * power;
    }
    result.centroid /= result.energy;
    return result;
}

void testWideOversamplerResponse()
{
    for (int factor : {2, 4})
    {
        duskaudio::OversamplerWide wide;
        wide.setFactor(factor);
        const auto measured = measureOversamplerImpulse(wide);
        // Also measure the integration wrapper: changing just its audio FIR
        // must fail even while the standalone OversamplerWide still passes.
        duskaudio::MultiCompAntiAliasing audio;
        audio.prepare(1024);
        audio.setFactor(factor);
        const auto integrated = measureOversamplerImpulse(audio);
        duskaudio::Oversampler classic;
        classic.setFactor(factor);
        const auto control = measureOversamplerImpulse(classic);
        std::printf("wide FIR: factor=%d centroid=%.9f latency=%.1f energy=%.9f classic20k=%.6f dB\n",
                    factor, measured.centroid, measured.latency, measured.energy,
                    control.magnitudeDb(20000.0));
        for (double frequency : {1000.0, 10000.0, 15000.0, 19000.0, 20000.0, 21000.0})
            std::printf("wide FIR: factor=%d Hz=%.0f standalone=%+.9f helper=%+.9f dB\n",
                        factor, frequency, measured.magnitudeDb(frequency), integrated.magnitudeDb(frequency));
        require(std::abs(measured.centroid - (factor == 2 ? 62.5 : 65.75))
                    <= (factor == 2 ? 0.05 : 0.1), "wide FIR energy centroid matches rendered delay");
        require(measured.latency == (factor == 2 ? 63.0f : 66.5f),
                "wide FIR reports 63/66.5 samples");
        require(std::abs(control.magnitudeDb(20000.0) + 1.18) <= 0.05,
                "classic control retains its 20 kHz droop at 44.1 kHz");
        for (double frequency : {1000.0, 10000.0, 15000.0, 19000.0, 20000.0})
        {
            require(std::abs(measured.magnitudeDb(frequency)) <= 0.01,
                    "wide FIR passband stays within 0.01 dB through 20 kHz");
            require(std::abs(integrated.magnitudeDb(frequency)) <= 0.01,
                    "Multi-Comp audio helper uses the wide FIR passband");
        }
        require(measured.magnitudeDb(21000.0) < -0.5,
                "wide FIR attenuates 21 kHz by more than 0.5 dB");
    }
}

void testWideDigitalLatencyContract()
{
    for (double rate : {48000.0, 44100.0})
        for (int setting : {0, 1, 2})
        {
            MultiCompDSP dsp;
            dsp.setMode(static_cast<int>(duskaudio::MultiCompMode::Digital));
            dsp.setOversampling(setting);
            dsp.setMix(100.0f);
            dsp.setParameter(MultiCompDSP::Parameter::DigitalThreshold, 0.0f);
            dsp.setParameter(MultiCompDSP::Parameter::DigitalRatio, 1.0f);
            dsp.setParameter(MultiCompDSP::Parameter::DigitalLookahead, 0.0f);
            dsp.setParameter(MultiCompDSP::Parameter::GlobalLookahead, 0.0f);
            dsp.setParameter(MultiCompDSP::Parameter::NoiseEnable, 0.0f);
            dsp.prepare(rate, 512);
            std::array<float, 512> input{}, output{};
            input[0] = 0.25f;
            const float* in[] = {input.data()};
            float* out[] = {output.data()};
            dsp.processBlock(in, out, 1, static_cast<int>(input.size()));
            const auto peak = std::max_element(output.begin(), output.end(),
                [](float a, float b) { return std::abs(a) < std::abs(b); });
            const int index = static_cast<int>(peak - output.begin());
            // The FIR spreads the impulse over neighbouring samples, so its
            // central sample cannot stay at 0.25 (measured 0.246107 at 2x,
            // 0.246104 at 4x); the DC gain (sum of the response) is the level
            // claim: 0.249984 (2x) / 0.249903 (4x), i.e. within -0.004 dB.
            double sum = 0.0;
            for (float v : output) sum += v;
            std::printf("wide Digital: rate=%.0f setting=%d latency=%d peak_index=%d peak=%.9f sum=%.9f\n",
                        rate, setting, dsp.getLatencySamples(), index, *peak, sum);
            require(dsp.getLatencySamples() == 67, "Digital reports 67 samples at every oversampling setting");
            require(index == 67, "neutral Digital impulse peaks exactly at sample 67");
            require(std::abs(sum - 0.25) < 2.5e-4, "neutral Digital impulse DC gain is unity within 0.1%");
            require(*peak > 0.24f, "neutral Digital impulse keeps its central sample above 0.24");
        }
}

// Digital's own lookahead delays the audio inside the mode, at the mode rate; the latency the host is told counts it
// in whole host samples. Rounded at the mode rate, the delay missed the report by a quarter or half a host sample
// wherever the lookahead does not round to the same thing at both rates (2x / 4x: 24 of the 75 settings below, e.g.
// 0.1 ms at 44.1 kHz delayed 4.5 samples against a report of 4), while the bypass and listen paths sit at the report.
// With Ratio 1 the Digital path is linear, and every stage in it (the halfband FIRs, their phase-rate padding, the
// delay lines) is a symmetric FIR or a pure delay, so the response is linear phase and its first moment is its delay
// exactly: 4.5e-13 samples from the report on every setting that matched, against 0.25 for the smallest miss.
void testDigitalLookaheadDelayMatchesReportedLatency()
{
    constexpr int kImpulseAt = 3000, kTotal = kImpulseAt + 12000, kBlock = 512;
    constexpr float kAmplitude = 0.25f;
    constexpr double kTolerance = 1.0e-6;   // samples
    const char* const settingNames[] = {"off", "2x", "4x"};
    int misses = 0;
    double worst = 0.0;
    for (double rate : {44100.0, 48000.0, 88200.0, 96000.0, 192000.0})
        for (int setting : {kOversamplingOffSetting, kOversampling2xSetting, kOversampling4xSetting})
        {
            double settingWorst = 0.0;
            for (float lookaheadMs : {0.1f, 1.3f, 2.7f, 5.0f, 10.0f})
                for (bool bypassed : {false, true})
                {
                    MultiCompDSP dsp;
                    dsp.setMode(static_cast<int>(duskaudio::MultiCompMode::Digital));
                    dsp.setOversampling(setting);
                    dsp.setParameter(MultiCompDSP::Parameter::DigitalThreshold, 0.0f);
                    dsp.setParameter(MultiCompDSP::Parameter::DigitalRatio, 1.0f);
                    dsp.setParameter(MultiCompDSP::Parameter::DigitalLookahead, lookaheadMs);
                    dsp.setParameter(MultiCompDSP::Parameter::GlobalLookahead, 0.0f);
                    dsp.setParameter(MultiCompDSP::Parameter::NoiseEnable, 0.0f);
                    dsp.setHostLatencyPadding(true);   // as the plugin runs
                    dsp.setBypass(bypassed);
                    dsp.prepare(rate, kBlock);
                    std::vector<float> input(kTotal, 0.0f), output(kTotal, 0.0f);
                    input[kImpulseAt] = kAmplitude;
                    for (int start = 0; start < kTotal; start += kBlock)
                    {
                        const float* in[] = {input.data() + start};
                        float* out[] = {output.data() + start};
                        dsp.processBlock(in, out, 1, std::min(kBlock, kTotal - start));
                    }
                    double sum = 0.0, moment = 0.0;
                    for (int i = 0; i < kTotal; ++i)
                    {
                        sum += output[static_cast<size_t>(i)];
                        moment += static_cast<double>(i - kImpulseAt) * output[static_cast<size_t>(i)];
                    }
                    // The moment is a delay only for a response that passes DC: measured 0.99961 at 4x.
                    requireStructure(std::abs(sum / kAmplitude - 1.0) < 1.0e-3,
                                     "the Digital impulse response passes DC at unity within 0.1%");
                    const double error = moment / sum - dsp.getHostLatencySamples();
                    if (std::abs(error) > kTolerance)
                    {
                        ++misses;
                        std::printf("digital lookahead latency: %.0f Hz %s %.1f ms %s delayed %.4f, reported %d\n",
                                    rate, settingNames[setting], static_cast<double>(lookaheadMs),
                                    bypassed ? "bypass" : "wet", moment / sum, dsp.getHostLatencySamples());
                    }
                    settingWorst = std::max(settingWorst, std::abs(error));
                }
            worst = std::max(worst, settingWorst);
            std::printf("digital lookahead latency: %6.0f Hz %-3s worst |delay - reported| %.3e samples\n", rate,
                        settingNames[setting], settingWorst);
        }
    std::printf("digital lookahead latency: %d of 150 renders off the report, worst %.3e samples\n", misses, worst);
    require(misses == 0, "Digital's wet and bypassed paths are delayed by exactly the latency the host is told, "
                         "at every rate, oversampling setting and lookahead");
}

void testOptoWideDetectorCharge()
{
    for (int eventSamples : {24, 32, 36, 40, 48, 480})
        for (float peakDbfs : {-12.0f, -0.25f})
        {
            // A cut away from a zero crossing rings into the first probe
            // cycle. Read the next cycle for those cuts (24 samples per lobe).
            const size_t window = eventSamples % 24 == 0 ? 0 : 1;
            const float two = measureOptoShortEventTrace(eventSamples, peakDbfs,
                -200.0f, 0, -200.0f, kOversampling2xSetting)[window];
            const float four = measureOptoShortEventTrace(eventSamples, peakDbfs,
                -200.0f, 0, -200.0f, kOversampling4xSetting)[window];
            std::printf("wide OPTO charge: event=%d peak=%+.2f 2x=%.9f 4x=%.9f delta=%+.9f dB\n",
                        eventSamples, peakDbfs, two, four, four - two);
            require(two > 0.1f, "2x OPTO event establishes measurable cell charge");
            require(four > 0.1f, "4x OPTO event establishes measurable cell charge");
            require(std::abs(four - two) <= 0.05f, "OPTO short-event charge agrees within 0.05 dB at 2x/4x");
        }
}

void testVcaWideOutputOnset()
{
    constexpr int rate = 48000, stepAt = rate / 2, cycle = rate / 1000;
    constexpr int total = stepAt + rate / 10, block = 127;
    std::vector<float> input(total);
    for (int i = 0; i < total; ++i)
        input[i] = duskaudio::decibelsToGain(i < stepAt ? -36.0f : -24.0f)
            * static_cast<float>(std::sin(2.0 * 3.14159265358979323846 * 1000.0 * i / rate));
    std::array<int, 3> onset{{-1, -1, -1}};
    for (int setting : {0, 1, 2})
    {
        MultiCompDSP dsp;
        dsp.setMode(static_cast<int>(duskaudio::MultiCompMode::VCA));
        dsp.setOversampling(setting);
        dsp.setParameter(MultiCompDSP::Parameter::VcaThreshold, -30.0f);
        dsp.setParameter(MultiCompDSP::Parameter::VcaRatio, 50.4944f);
        dsp.setParameter(MultiCompDSP::Parameter::VcaOutput, 0.0f);
        dsp.setParameter(MultiCompDSP::Parameter::NoiseEnable, 0.0f);
        dsp.setParameter(MultiCompDSP::Parameter::SidechainHP, 0.0f);
        dsp.prepare(rate, block);
        std::vector<float> output(total);
        for (int start = 0; start < total; start += block)
        {
            const float* in[] = {input.data() + start};
            float* out[] = {output.data() + start};
            dsp.processBlock(in, out, 1, std::min(block, total - start));
        }
        // A trailing full carrier cycle avoids dividing by zero crossings.
        // Compensate only reported latency, then compare output/input power.
        // Subtract the settled quiet gain to remove the VCA reference's static voicing.
        const auto gainDb = [&](int end) {
            double inPower = 0.0, outPower = 0.0;
            for (int i = end - cycle + 1; i <= end; ++i)
            {
                inPower += static_cast<double>(input[i]) * input[i];
                const double value = output[i + dsp.getLatencySamples()];
                outPower += value * value;
            }
            return 10.0 * std::log10(outPower / inPower);
        };
        const double quietGain = gainDb(stepAt - cycle);
        const double finalReduction = quietGain - gainDb(total - 1 - dsp.getLatencySamples());
        for (int i = stepAt; i < total - dsp.getLatencySamples(); ++i)
            if (quietGain - gainDb(i) >= 0.1)
            {
                onset[setting] = i - stepAt;
                break;
            }
        std::printf("wide VCA output: setting=%d latency=%d onset_after_step=%d quiet_gain=%+.9f final_GR=%.9f dB\n",
                    setting, dsp.getLatencySamples(), onset[setting], quietGain, finalReduction);
        require(std::isfinite(quietGain), "VCA quiet carrier has finite output/input gain");
        require(finalReduction > 1.0, "VCA +12 dB step establishes output gain reduction");
        require(onset[setting] >= 0, "VCA output GR onset is observed");
    }
    std::printf("wide VCA output onsets after latency compensation: 1x=%d 2x=%d 4x=%d\n",
                onset[0], onset[1], onset[2]);
    require(std::abs(onset[1] - onset[0]) <= 1, "2x VCA output GR onset agrees with 1x within one host sample");
    require(std::abs(onset[2] - onset[0]) <= 1, "4x VCA output GR onset agrees with 1x within one host sample");
}

void testLatencyMixBypassAndDigitalStereo()
{
    for (int oversampling : {0, 1, 2})
    {
        MultiCompDSP dsp;
        dsp.prepare(48000.0, 512);
        dsp.setMode(static_cast<int>(duskaudio::MultiCompMode::Digital));
        dsp.setOversampling(oversampling);
        dsp.setMix(100.0f);
        dsp.setParameter(MultiCompDSP::Parameter::DigitalThreshold, 0.0f);
        dsp.setParameter(MultiCompDSP::Parameter::DigitalRatio, 1.0f);
        dsp.setParameter(MultiCompDSP::Parameter::NoiseEnable, 0.0f);
        const int latency = dsp.getLatencySamples();
        require(latency == 67, "constant maximum anti-alias latency");

        std::vector<float> impulse(512, 0.0f), output(512, 0.0f);
        impulse[0] = 0.25f;
        const float* ip[] = {impulse.data()}; float* op[] = {output.data()};
        dsp.processBlock(ip, op, 1, static_cast<int>(impulse.size()));
        int peakIndex = 0;
        for (int i = 1; i < static_cast<int>(output.size()); ++i)
            if (std::abs(output[static_cast<size_t>(i)]) > std::abs(output[static_cast<size_t>(peakIndex)])) peakIndex = i;
        float peakValue = 0.0f; for (float x : output) peakValue = std::max(peakValue, std::abs(x));
        std::printf("latency impulse: os=%d reported=%d peak=%d amplitude=%.6f\n", oversampling, latency, peakIndex, peakValue);
        require(std::abs(peakIndex - latency) <= 2, "wet impulse group delay matches reported latency");

        const float fullWet = renderNeutralSine(oversampling, 100.0f);
        const float halfMix = renderNeutralSine(oversampling, 50.0f);
        const float mixDelta = std::abs(duskaudio::gainToDecibels(halfMix / std::max(fullWet, 1.0e-9f)));
        require(mixDelta < 0.05f, "phase-coherent 50% mix has no comb ripple");

        MultiCompDSP bypass;
        bypass.prepare(48000.0, 512);
        bypass.setOversampling(oversampling);
        bypass.setBypass(true);
        bypass.reset();
        std::vector<float> input(512), bypassed(512);
        for (int i = 0; i < 512; ++i) input[static_cast<size_t>(i)] = 0.3f * std::sin(2.0f * kPi * 440.0f * i / 48000.0f);
        const float* bip[] = {input.data()}; float* bop[] = {bypassed.data()};
        bypass.processBlock(bip, bop, 1, 512);
        // Bypass aligns with the bypassed instance's own reported latency
        // (its default mode is Opto, whose output stage adds 6 samples).
        const int bypassLatency = bypass.getLatencySamples();
        for (int i = 0; i < 512; ++i)
        {
            const float expected = i >= bypassLatency
                ? input[static_cast<size_t>(i - bypassLatency)] : 0.0f;
            require(bypassed[static_cast<size_t>(i)] == expected, "settled bypass is latency-aligned bit-exact passthrough");
        }
        std::printf("latency/mix: os=%d reported=%d mix_delta=%.5f dB\n", oversampling, latency, mixDelta);
    }

    MultiCompDSP latencyMatrix;
    latencyMatrix.prepare(48000.0, 512);
    latencyMatrix.setMode(static_cast<int>(duskaudio::MultiCompMode::Digital));
    for (int oversampling : {0, 1, 2})
        for (float globalLookahead : {0.0f, 10.0f})
            for (float digitalLookahead : {0.0f, 10.0f})
            {
                latencyMatrix.setOversampling(oversampling);
                latencyMatrix.setParameter(MultiCompDSP::Parameter::GlobalLookahead, globalLookahead);
                latencyMatrix.setParameter(MultiCompDSP::Parameter::DigitalLookahead, digitalLookahead);
                const int expected = 67 + static_cast<int>(globalLookahead * 48.0f)
                                        + static_cast<int>(digitalLookahead * 48.0f);
                require(latencyMatrix.getLatencySamples() == expected,
                        "Digital latency reports AA plus global and mode lookahead");
            }
    latencyMatrix.setMode(static_cast<int>(duskaudio::MultiCompMode::FET));
    require(latencyMatrix.getLatencySamples() == 67,
            "mode change removes both the Digital and the global lookahead");
    std::printf("latency matrix: os=off/2x/4x, global=0/10ms, digital=0/10ms; Digital max=1027 FET max=67\n");

    MultiCompDSP stereo;
    stereo.prepare(48000.0, 256);
    stereo.setMode(static_cast<int>(duskaudio::MultiCompMode::Digital));
    stereo.setParameter(MultiCompDSP::Parameter::DigitalLookahead, 5.0f);
    stereo.setParameter(MultiCompDSP::Parameter::DigitalThreshold, -20.0f);
    stereo.setParameter(MultiCompDSP::Parameter::DigitalRatio, 4.0f);
    std::vector<float> left(256), right(256, 0.0f), outLeft(256), outRight(256);
    for (int i = 0; i < 256; ++i) left[static_cast<size_t>(i)] = 0.3f * std::sin(2.0f * kPi * 440.0f * i / 48000.0f);
    const float* stereoIn[] = {left.data(), right.data()}; float* stereoOut[] = {outLeft.data(), outRight.data()};
    float rightPeak = 0.0f, leftEnergy = 0.0f;
    for (int block = 0; block < 8; ++block)
    {
        for (int i = 0; i < 256; ++i) left[static_cast<size_t>(i)] = 0.3f * std::sin(2.0f * kPi * 440.0f * (block * 256 + i) / 48000.0f);
        stereo.processBlock(stereoIn, stereoOut, 2, 256);
        if (block >= 6) for (int i = 0; i < 256; ++i) { rightPeak = std::max(rightPeak, std::abs(outRight[static_cast<size_t>(i)])); leftEnergy += outLeft[static_cast<size_t>(i)] * outLeft[static_cast<size_t>(i)]; }
    }
    std::printf("digital stereo: right_peak=%.9g left_energy=%.9g\n", rightPeak, leftEnergy);
    require(rightPeak < 1.0e-7f && leftEnergy > 1.0e-5f, "digital lookahead keeps stereo channels independent");

    std::vector<float> largeIn(1025, 0.1f), largeOut(1025);
    const float* largeIp[] = {largeIn.data()}; float* largeOp[] = {largeOut.data()};
    stereo.processBlock(largeIp, largeOp, 1, static_cast<int>(largeIn.size()));
    for (float x : largeOut) require(std::isfinite(x), "oversized blocks are chunked");
    std::puts("latency alignment, mix comb, bypass, digital stereo, oversized block: OK");
}

std::array<float, 4> renderAnalogStereoLink(int mode, float linkAmount)
{
    MultiCompDSP dsp;
    dsp.prepare(48000.0, 256);
    dsp.setOversampling(0);
    dsp.setMode(mode);
    dsp.setStereoLink(linkAmount);
    dsp.setParameter(MultiCompDSP::Parameter::ExternalSidechain, 1.0f);
    configureStrongCompression(dsp, mode);
    // Keep BUS inside the reference threshold range and above the audibility
    // floor: the calibrated external path now really compresses this hot source.
    if (mode == 3) dsp.setParameter(MultiCompDSP::Parameter::BusThreshold, 0);
    std::array<float, 256> inputLeft{}, inputRight{}, sidechainLeft{}, sidechainRight{};
    std::array<float, 256> outputLeft{}, outputRight{};
    const float* input[] = {inputLeft.data(), inputRight.data()};
    const float* sidechain[] = {sidechainLeft.data(), sidechainRight.data()};
    float* output[] = {outputLeft.data(), outputRight.data()};
    double leftSum = 0.0, rightSum = 0.0;
    float maxChannelDelta = 0.0f;
    for (int block = 0; block < 8; ++block)
    {
        for (int i = 0; i < 256; ++i)
        {
            const float sample = 0.02f * std::sin(2.0f * kPi * 997.0f
                * static_cast<float>(block * 256 + i) / 48000.0f);
            inputLeft[static_cast<size_t>(i)] = sample;
            inputRight[static_cast<size_t>(i)] = sample;
            sidechainLeft[static_cast<size_t>(i)] = 0.8f;
            sidechainRight[static_cast<size_t>(i)] = 0.0f;
        }
        dsp.processBlockExternal(input, sidechain, output, 2, 256);
        if (block >= 4)
            for (int i = 0; i < 256; ++i)
            {
                const float left = outputLeft[static_cast<size_t>(i)];
                const float right = outputRight[static_cast<size_t>(i)];
                leftSum += static_cast<double>(left) * left;
                rightSum += static_cast<double>(right) * right;
                maxChannelDelta = std::max(maxChannelDelta, std::abs(left - right));
            }
    }
    constexpr double kMeasuredSamples = 4.0 * 256.0;
    return {{static_cast<float>(std::sqrt(leftSum / kMeasuredSamples)),
             static_cast<float>(std::sqrt(rightSum / kMeasuredSamples)),
             maxChannelDelta, dsp.getGainReduction()}};
}

void testAnalogStereoLinkSharesEnvelope()
{
    for (int mode = static_cast<int>(duskaudio::MultiCompMode::Opto);
         mode <= static_cast<int>(duskaudio::MultiCompMode::StudioVCA); ++mode)
    {
        const auto linked = renderAnalogStereoLink(mode, 100.0f);
        const auto independent = renderAnalogStereoLink(mode, 0.0f);
        std::printf("analog stereo link: mode=%d linked=(%.7g, %.7g) independent-right=%.7g delta=%.3g GR=%.3f\n",
                    mode, linked[0], linked[1], independent[1], linked[2], linked[3]);
        require(linked[3] < -0.5f, "analog stereo-link stimulus establishes gain reduction");
        require(independent[1] > 1.0e-4f, "analog stereo-link reference produces right-channel signal");
        require(linked[0] > 1.0e-4f && linked[1] > 1.0e-4f,
                "analog stereo-link render produces nonzero output on both channels");
        require(linked[2] < 1.0e-5f, "100% analog stereo link gives both channels the same envelope");
        require(linked[1] < independent[1] * 0.9f,
                "100% analog stereo link makes the hot left detector compress the right channel");
    }
}

std::array<float, 2> renderInternalStereoLink(int mode, float linkAmount,
                                               int oversampling, bool swapInputs = false)
{
    constexpr int blockSize = 256;
    MultiCompDSP dsp;
    dsp.setMode(mode);
    dsp.setOversampling(oversampling);
    dsp.setStereoLink(linkAmount);
    dsp.setMix(100.0f);
    dsp.setParameter(MultiCompDSP::Parameter::AutoMakeup, 0.0f);
    dsp.setParameter(MultiCompDSP::Parameter::Distortion, 0.0f);
    dsp.setParameter(MultiCompDSP::Parameter::NoiseEnable, 0.0f);
    dsp.setParameter(MultiCompDSP::Parameter::SidechainHP, 0.0f);
    dsp.setParameter(MultiCompDSP::Parameter::ScLowGain, 0.0f);
    dsp.setParameter(MultiCompDSP::Parameter::ScHighGain, 0.0f);
    configureStrongCompression(dsp, mode);
    if (mode == static_cast<int>(duskaudio::MultiCompMode::FET))
        dsp.setParameter(MultiCompDSP::Parameter::FetRatio, 4.0f); // All Buttons
    dsp.prepare(48000.0, blockSize);

    std::array<float, blockSize> inputLeft{}, inputRight{};
    std::array<float, blockSize> outputLeft{}, outputRight{};
    const float* input[] = {inputLeft.data(), inputRight.data()};
    if (swapInputs) std::swap(input[0], input[1]);
    float* output[] = {outputLeft.data(), outputRight.data()};
    std::array<double, 2> power{{0.0, 0.0}};
    constexpr int totalBlocks = 120;
    constexpr int measuredBlocks = 8;
    for (int block = 0; block < totalBlocks; ++block)
    {
        for (int i = 0; i < blockSize; ++i)
        {
            const float carrier = std::sin(2.0f * kPi * 997.0f
                * static_cast<float>(block * blockSize + i) / 48000.0f);
            inputLeft[static_cast<size_t>(i)] = 0.5f * carrier;
            inputRight[static_cast<size_t>(i)] = 0.02f * carrier;
        }
        dsp.processBlock(input, output, 2, blockSize);
        if (block >= totalBlocks - measuredBlocks)
            for (int i = 0; i < blockSize; ++i)
            {
                power[0] += static_cast<double>(outputLeft[static_cast<size_t>(i)])
                          * outputLeft[static_cast<size_t>(i)];
                power[1] += static_cast<double>(outputRight[static_cast<size_t>(i)])
                          * outputRight[static_cast<size_t>(i)];
            }
    }
    constexpr double sampleCount = measuredBlocks * blockSize;
    return {{static_cast<float>(std::sqrt(power[0] / sampleCount)),
             static_cast<float>(std::sqrt(power[1] / sampleCount))}};
}

void testFetAllButtonsNativeLink()
{
    // All Buttons uses the host-rate link detector. At 1x the idle feeds skip their scratch writes.
    constexpr int mode = static_cast<int>(duskaudio::MultiCompMode::FET);
    for (bool swap : {false, true})
    {
        const int quiet = swap ? 0 : 1;
        const float independent = renderInternalStereoLink(mode, 0.0f, 0, swap)[quiet];
        const float linked = renderInternalStereoLink(mode, 100.0f, 0, swap)[quiet];
        std::printf("FET All 1x quiet %d RMS independent %.7f linked %.7f\n", quiet, independent, linked);
        require(linked > 1.0e-5f && linked < 0.8f * independent,
                "FET All at 1x links the louder input to the quieter channel");
    }
}

// Exercise both directions of the handoff, including a one-frame block
// shorter than the 4x phase delay and blocks that wrap the dry alignment ring.
void testAlternatingOversamplingPaths()
{
    constexpr int maxFrames = 149;
    for (const int factor : {1, 2, 4})
    {
        duskaudio::MultiCompAntiAliasing scalar, alternating;
        scalar.prepare(maxFrames);
        alternating.prepare(maxFrames);
        scalar.setFactor(factor);
        alternating.setFactor(factor);
        std::array<float, maxFrames> input{}, expected{}, output{};
        std::array<float, 4 * maxFrames> phases{};
        int t = 0, mismatches = 0;
        float peak = 0.0f;
        const auto shape = [](float x) { return x + 0.125f * x * x; };
        for (const int n : {3, 1, 17, 64, 5, 149, 1, 32, 71})
        {
            for (int i = 0; i < n; ++i, ++t)
            {
                input[i] = 0.4f * std::sin(0.43f * t);
                expected[i] = scalar.processSample(input[i], shape);
                peak = std::max(peak, std::abs(expected[i]));
            }
            alternating.processBlock(input.data(), output.data(), n, phases.data(),
                [shape](int, int, float x) { return shape(x); });
            for (int i = 0; i < n; ++i)
                if (output[i] != expected[i]) ++mismatches;
            const float next = 0.4f * std::sin(0.43f * t++);
            if (alternating.processSample(next, shape) != scalar.processSample(next, shape))
                ++mismatches;
        }
        std::printf("alternating oversampling %dx peak %.6f mismatches %d\n", factor, peak, mismatches);
        require(peak > 0.1f && mismatches == 0,
                "alternating blocks and single samples preserve oversampling and delay history");
    }
}

void testSplitOversamplingMatchesFunctorPath()
{
    for (const int factor : {1, 2, 4})
    {
        duskaudio::MultiCompAntiAliasing direct, split;
        direct.setFactor(factor);
        split.setFactor(factor);
        direct.prepare(64);
        split.prepare(64);
        direct.setFactor(factor);
        split.setFactor(factor);
        direct.reset();
        split.reset();
        float maxDelta = 0.0f;
        float signalPeak = 0.0f;
        for (int sampleIndex = 0; sampleIndex < 4096; ++sampleIndex)
        {
            const float input = 0.47f * std::sin(2.0f * kPi * 7313.0f
                * static_cast<float>(sampleIndex) / 48000.0f);
            const auto process = [](float sample) noexcept {
                return 0.75f * sample + 0.1f * sample * sample * sample;
            };
            const float expected = direct.processSample(input, process);
            std::array<float, 4> phases{};
            split.upsampleSample(input, phases.data());
            for (int phase = 0; phase < factor; ++phase)
                phases[static_cast<size_t>(phase)] = process(
                    phases[static_cast<size_t>(phase)]);
            const float actual = split.downsampleSample(phases.data());
            maxDelta = std::max(maxDelta, std::abs(actual - expected));
            signalPeak = std::max(signalPeak, std::max(std::abs(actual), std::abs(expected)));
        }
        std::printf("split oversampling: factor=%dx signal peak %.9g max delta %.9g\n",
                    factor, signalPeak, maxDelta);
        require(signalPeak > 1.0e-4f,
                "split oversampling comparison produces output");
        require(maxDelta == 0.0f,
                "split oversampling is sample-identical to the functor path");
    }
}

float renderInternalSidechainShelf(duskaudio::MultiCompMode mode, float highGainDb)
{
    constexpr int blockSize = 256;
    MultiCompDSP dsp;
    dsp.setMode(static_cast<int>(mode));
    dsp.setOversampling(0);
    dsp.setMix(100.0f);
    dsp.setParameter(MultiCompDSP::Parameter::AutoMakeup, 0.0f);
    dsp.setParameter(MultiCompDSP::Parameter::Distortion, 0.0f);
    dsp.setParameter(MultiCompDSP::Parameter::NoiseEnable, 0.0f);
    dsp.setParameter(MultiCompDSP::Parameter::SidechainHP, 0.0f);
    dsp.setParameter(MultiCompDSP::Parameter::ScLowGain, 0.0f);
    dsp.setParameter(MultiCompDSP::Parameter::ScHighFreq, 2000.0f);
    dsp.setParameter(MultiCompDSP::Parameter::ScHighGain, highGainDb);
    configureStrongCompression(dsp, static_cast<int>(mode));
    dsp.prepare(48000.0, blockSize);

    std::array<float, blockSize> input{}, output{};
    const float* inputs[] = {input.data()};
    float* outputs[] = {output.data()};
    double power = 0.0;
    constexpr int totalBlocks = 120;
    constexpr int measuredBlocks = 8;
    for (int block = 0; block < totalBlocks; ++block)
    {
        for (int i = 0; i < blockSize; ++i)
            input[static_cast<size_t>(i)] = 0.2f * std::sin(2.0f * kPi * 8000.0f
                * static_cast<float>(block * blockSize + i) / 48000.0f);
        dsp.processBlock(inputs, outputs, 1, blockSize);
        if (block >= totalBlocks - measuredBlocks)
            for (float sample : output) power += static_cast<double>(sample) * sample;
    }
    return static_cast<float>(std::sqrt(power / (measuredBlocks * blockSize)));
}

void testVcaAndBusInternalDetectorControls()
{
    for (const auto mode : {duskaudio::MultiCompMode::VCA,
                            duskaudio::MultiCompMode::Bus})
        for (const int oversampling : {0, 1, 2})
        {
            const auto independent = renderInternalStereoLink(
                static_cast<int>(mode), 0.0f, oversampling);
            const auto linked = renderInternalStereoLink(
                static_cast<int>(mode), 100.0f, oversampling);
            const auto partial = renderInternalStereoLink(
                static_cast<int>(mode), 50.0f, oversampling);
            const float quietRatio = linked[1] / independent[1];
            const float partialQuietRatio = partial[1] / independent[1];
            const float loudDeltaDb = duskaudio::gainToDecibels(linked[0] / independent[0]);
            std::printf("internal detector link: mode=%d os=%dx quiet ratio "
                        "full %.6f partial %.6f loud delta %+.6f dB\n",
                        static_cast<int>(mode), oversampling == 2 ? 4 : oversampling == 1 ? 2 : 1,
                        quietRatio, partialQuietRatio, loudDeltaDb);
            require(independent[0] > 1.0e-5f && independent[1] > 1.0e-5f
                        && linked[0] > 1.0e-5f && linked[1] > 1.0e-5f,
                    "internal detector link comparison produces stereo output");
            require(quietRatio < 0.8f,
                    "100% internal stereo link makes the loud channel compress the quiet channel");
            require(quietRatio < partialQuietRatio && partialQuietRatio < 1.0f,
                    "partial internal stereo link stays between independent and fully linked");
            require(std::abs(loudDeltaDb) < 0.1f,
                    "internal stereo link leaves the already-dominant channel unchanged");
        }

    for (const auto mode : {duskaudio::MultiCompMode::VCA,
                            duskaudio::MultiCompMode::Bus})
    {
        const float cut = renderInternalSidechainShelf(mode, -12.0f);
        const float boost = renderInternalSidechainShelf(mode, 12.0f);
        const float shelfDeltaDb = duskaudio::gainToDecibels(boost / cut);
        std::printf("internal sidechain shelf: mode=%d -12 dB RMS %.9g; "
                    "+12 dB RMS %.9g; output delta %+.6f dB\n",
                    static_cast<int>(mode), cut, boost, shelfDeltaDb);
        require(cut > 1.0e-5f && boost > 1.0e-5f,
                "internal sidechain shelf comparison produces output");
        require(shelfDeltaDb < -3.0f,
                "internal detector consumes the sidechain shelf EQ");
    }
}

void testLinkedBusResetDeterminism(bool external = false, bool prepareAgain = false, int os = 2)
{
    constexpr int blockSize = 256;
    constexpr int blocks = 16;
    MultiCompDSP dsp;
    dsp.setMode(static_cast<int>(duskaudio::MultiCompMode::Bus));
    dsp.setOversampling(os);
    dsp.setStereoLink(65.0f);
    dsp.setExternalSidechain(external);
    dsp.setMix(100.0f);
    dsp.setParameter(MultiCompDSP::Parameter::AutoMakeup, 0.0f);
    dsp.setParameter(MultiCompDSP::Parameter::Distortion, 0.0f);
    dsp.setParameter(MultiCompDSP::Parameter::NoiseEnable, 0.0f);
    dsp.setParameter(MultiCompDSP::Parameter::SidechainHP, 180.0f);
    dsp.setParameter(MultiCompDSP::Parameter::ScLowFreq, 120.0f);
    dsp.setParameter(MultiCompDSP::Parameter::ScLowGain, -6.0f);
    dsp.setParameter(MultiCompDSP::Parameter::ScHighFreq, 3000.0f);
    dsp.setParameter(MultiCompDSP::Parameter::ScHighGain, 9.0f);
    configureStrongCompression(dsp, static_cast<int>(duskaudio::MultiCompMode::Bus));
    dsp.prepare(48000.0, blockSize);

    std::array<float, blockSize> inputLeft{}, inputRight{};
    std::array<float, blockSize> outputLeft{}, outputRight{};
    const float* input[] = {inputLeft.data(), inputRight.data()};
    float* output[] = {outputLeft.data(), outputRight.data()};
    auto render = [&]() {
        std::vector<float> result(static_cast<size_t>(2 * blocks * blockSize));
        for (int block = 0; block < blocks; ++block)
        {
            for (int i = 0; i < blockSize; ++i)
            {
                const int sampleIndex = block * blockSize + i;
                inputLeft[static_cast<size_t>(i)] = 0.45f * std::sin(
                    2.0f * kPi * 713.0f * static_cast<float>(sampleIndex) / 48000.0f);
                inputRight[static_cast<size_t>(i)] = 0.07f * std::sin(
                    2.0f * kPi * 3299.0f * static_cast<float>(sampleIndex) / 48000.0f);
            }
            if (external) dsp.processBlockExternal(input, input, output, 2, blockSize);
            else dsp.processBlock(input, output, 2, blockSize);
            std::copy(outputLeft.begin(), outputLeft.end(),
                result.begin() + static_cast<ptrdiff_t>(2 * block * blockSize));
            std::copy(outputRight.begin(), outputRight.end(),
                result.begin() + static_cast<ptrdiff_t>((2 * block + 1) * blockSize));
        }
        return result;
    };

    const auto first = render();
    if (prepareAgain) { dsp.prepare(48000.0, blockSize); dsp.prepare(48000.0, blockSize); }
    else dsp.reset();
    const auto second = render();
    float signalPeak = 0.0f;
    float maxDelta = 0.0f;
    for (size_t i = 0; i < first.size(); ++i)
    {
        signalPeak = std::max(signalPeak, std::max(std::abs(first[i]), std::abs(second[i])));
        maxDelta = std::max(maxDelta, std::abs(first[i] - second[i]));
    }
    std::printf("linked Bus reset external %d prepare %d os %d: signal peak %.9g max delta %.9g\n",
                external, prepareAgain, os, signalPeak, maxDelta);
    require(signalPeak > 1.0e-4f, "linked Bus reset comparison produces output");
    require(maxDelta == 0.0f,
            "reset clears linked Bus detector, filter and split-oversampling state");
}

std::array<float, 2> renderOptoInternalStereo(float leftDbfs, float rightDbfs,
                                               float peakReduction,
                                               float linkAmount = 100.0f,
                                               int oversampling = 1)
{
    constexpr int kSamples = 24000;
    constexpr int kMeasureSamples = 4096;
    constexpr int kBlockSize = 256;
    MultiCompDSP dsp;
    dsp.setMode(static_cast<int>(duskaudio::MultiCompMode::Opto));
    dsp.setStereoLink(linkAmount);
    dsp.setOversampling(oversampling);
    dsp.setMix(100.0f);
    dsp.setParameter(MultiCompDSP::Parameter::SidechainHP, 0.0f);
    dsp.setParameter(MultiCompDSP::Parameter::TruePeakEnable, 0.0f);
    dsp.setParameter(MultiCompDSP::Parameter::AutoMakeup, 0.0f);
    dsp.setParameter(MultiCompDSP::Parameter::Distortion, 0.0f);
    dsp.setParameter(MultiCompDSP::Parameter::GlobalLookahead, 0.0f);
    dsp.setParameter(MultiCompDSP::Parameter::NoiseEnable, 0.0f);
    dsp.setParameter(MultiCompDSP::Parameter::OptoPeakReduction, peakReduction);
    dsp.setParameter(MultiCompDSP::Parameter::OptoGain,
                     duskaudio::optoGainDbToKnob(0.0f));
    dsp.setParameter(MultiCompDSP::Parameter::OptoLimit, 0.0f);
    dsp.prepare(48000.0, kBlockSize);

    const std::array<float, 2> amplitudes{{
        duskaudio::decibelsToGain(leftDbfs),
        duskaudio::decibelsToGain(rightDbfs)}};
    std::array<double, 2> power{{0.0, 0.0}};
    std::array<float, kBlockSize> inputLeft{}, inputRight{};
    std::array<float, kBlockSize> outputLeft{}, outputRight{};
    const float* input[] = {inputLeft.data(), inputRight.data()};
    float* output[] = {outputLeft.data(), outputRight.data()};
    for (int blockStart = 0; blockStart < kSamples; blockStart += kBlockSize)
    {
        const int count = std::min(kBlockSize, kSamples - blockStart);
        for (int i = 0; i < count; ++i)
        {
            const float sine = std::sin(2.0f * kPi * 997.0f
                * static_cast<float>(blockStart + i) / 48000.0f);
            inputLeft[static_cast<size_t>(i)] = amplitudes[0] * sine;
            inputRight[static_cast<size_t>(i)] = amplitudes[1] * sine;
        }
        dsp.processBlock(input, output, 2, count);
        for (int i = 0; i < count; ++i)
        {
            if (blockStart + i < kSamples - kMeasureSamples) continue;
            power[0] += static_cast<double>(outputLeft[static_cast<size_t>(i)])
                      * outputLeft[static_cast<size_t>(i)];
            power[1] += static_cast<double>(outputRight[static_cast<size_t>(i)])
                      * outputRight[static_cast<size_t>(i)];
        }
    }
    return {{static_cast<float>(std::sqrt(power[0] / kMeasureSamples)),
             static_cast<float>(std::sqrt(power[1] / kMeasureSamples))}};
}

void testOptoInternalStereoLinkUsesSignedMaximum()
{
    constexpr std::array<std::array<float, 2>, 2> levels{{
        {{-12.0f, -40.0f}}, {{-40.0f, -12.0f}}}};
    constexpr std::array<std::array<float, 2>, 2> referenceReduction{{
        {{17.484f, 17.429f}}, {{17.429f, 17.484f}}}};
    for (size_t row = 0; row < levels.size(); ++row)
    {
        const auto control = renderOptoInternalStereo(
            levels[row][0], levels[row][1], 0.0f);
        const auto active = renderOptoInternalStereo(
            levels[row][0], levels[row][1], 70.0f);
        for (size_t ch = 0; ch < 2; ++ch)
        {
            const float reduction = duskaudio::gainToDecibels(control[ch])
                                  - duskaudio::gainToDecibels(active[ch]);
            std::printf("opto internal stereo link: L %.0f R %.0f channel %c "
                        "reference %.3f dB measured %.6f dB delta %+.6f dB\n",
                        levels[row][0], levels[row][1], ch == 0 ? 'L' : 'R',
                        referenceReduction[row][ch], reduction,
                        reduction - referenceReduction[row][ch]);
            // Keep the routing regression inside the same 0.5 dB envelope as
            // the existing Opto processBlock static-law gate.  The important
            // new failure is the quiet channel's former 0 dB reduction; this
            // test does not retune the already-gated Opto model residual.
            // Per-check require (not a folded boolean): a long-lived matches
            // accumulator was miscompiled at -O2 -ffp-contract=off (values
            // printed in-tolerance, folded result false; any observation of
            // the flag restored correctness).  Immediate asserts are also the
            // better diagnostic.
            require(std::abs(reduction - referenceReduction[row][ch]) < 0.5f,
                    "Opto internal stereo link keeps both channels within the routing envelope");
        }
    }
    for (const int oversampling : {0, 1, 2})
    {
        const auto independent = renderOptoInternalStereo(
            -12.0f, -12.0f, 70.0f, 0.0f, oversampling);
        const auto linked = renderOptoInternalStereo(
            -12.0f, -12.0f, 70.0f, 100.0f, oversampling);
        float worstDeltaDb = 0.0f;
        for (size_t ch = 0; ch < 2; ++ch)
            worstDeltaDb = std::max(worstDeltaDb, std::abs(
                duskaudio::gainToDecibels(linked[ch] / independent[ch])));
        std::printf("opto dual-mono link identity: os=%dx worst delta %.9f dB\n",
                    oversampling == 2 ? 4 : oversampling == 1 ? 2 : 1,
                    worstDeltaDb);
        // FMA contraction moves the 4x accumulation by about 0.000012 dB.
        // Keep the identity guard far below the 0.5 dB routing oracle while
        // allowing that harmless compiler-level rounding difference.
        require(worstDeltaDb < 1.0e-4f,
                "Opto internal stereo link is a dual-mono identity at every oversampling factor");
    }
}

// Output level of the left channel of a fully linked Opto pair at Limit, settled, for a low tone at -12 dBFS
// on both channels with the right one rightPhase radians behind. `rightRms`, when given, receives the right
// channel's output level over the same window.
float renderOptoLinkedLowTone(float peakReduction, double rightPhase, float* rightRms = nullptr,
                             double frequencyHz = 40.0)
{
    constexpr int kSampleRate = 48000;
    constexpr int kSamples = 3 * kSampleRate;
    constexpr int kMeasureSamples = kSampleRate;   // whole cycles at the fixture frequencies
    constexpr int kBlockSize = 256;
    MultiCompDSP dsp;
    dsp.setMode(static_cast<int>(duskaudio::MultiCompMode::Opto));
    dsp.setStereoLink(100.0f);
    dsp.setOversampling(1);
    dsp.setMix(100.0f);
    dsp.setParameter(MultiCompDSP::Parameter::SidechainHP, 0.0f);
    dsp.setParameter(MultiCompDSP::Parameter::TruePeakEnable, 0.0f);
    dsp.setParameter(MultiCompDSP::Parameter::AutoMakeup, 0.0f);
    dsp.setParameter(MultiCompDSP::Parameter::Distortion, 0.0f);
    dsp.setParameter(MultiCompDSP::Parameter::GlobalLookahead, 0.0f);
    dsp.setParameter(MultiCompDSP::Parameter::NoiseEnable, 0.0f);
    dsp.setParameter(MultiCompDSP::Parameter::OptoPeakReduction, peakReduction);
    dsp.setParameter(MultiCompDSP::Parameter::OptoGain,
                     duskaudio::optoGainDbToKnob(0.0f));
    dsp.setParameter(MultiCompDSP::Parameter::OptoLimit, 1.0f);
    dsp.prepare(static_cast<double>(kSampleRate), kBlockSize);

    const double amplitude = static_cast<double>(duskaudio::decibelsToGain(-12.0f));
    const double step = 2.0 * 3.141592653589793 * frequencyHz / kSampleRate;
    double power = 0.0;
    double rightPower = 0.0;
    std::array<float, kBlockSize> inputLeft{}, inputRight{};
    std::array<float, kBlockSize> outputLeft{}, outputRight{};
    const float* input[] = {inputLeft.data(), inputRight.data()};
    float* output[] = {outputLeft.data(), outputRight.data()};
    for (int blockStart = 0; blockStart < kSamples; blockStart += kBlockSize)
    {
        const int count = std::min(kBlockSize, kSamples - blockStart);
        for (int i = 0; i < count; ++i)
        {
            const double angle = step * static_cast<double>(blockStart + i);
            inputLeft[static_cast<size_t>(i)] = static_cast<float>(amplitude * std::sin(angle));
            inputRight[static_cast<size_t>(i)] = static_cast<float>(amplitude * std::sin(angle - rightPhase));
        }
        dsp.processBlock(input, output, 2, count);
        for (int i = 0; i < count; ++i)
            if (blockStart + i >= kSamples - kMeasureSamples)
            {
                power += static_cast<double>(outputLeft[static_cast<size_t>(i)])
                       * outputLeft[static_cast<size_t>(i)];
                rightPower += static_cast<double>(outputRight[static_cast<size_t>(i)])
                            * outputRight[static_cast<size_t>(i)];
            }
    }
    if (rightRms != nullptr)
        *rightRms = static_cast<float>(std::sqrt(rightPower / kMeasureSamples));
    return static_cast<float>(std::sqrt(power / kMeasureSamples));
}

// Each channel of a linked Opto pair has its own panel, which emits at its own drive's polarity changes. In
// antiphase the two drives change polarity together, so the pair reduces as it does in phase. Reference
// captures of 2026-10-13 (40 Hz at -12 dBFS, Limit): antiphase reads 0.04 dB more reduction than in phase at
// Peak Reduction 81.25 and 0.21 dB more at 100. The envelope is the 0.5 dB of the routing test above.
// The right channel sits a ten-thousandth of a radian (0.4 microseconds) off exact antiphase, as a real
// antiphase signal does. With exact antiphase the two lights tie on every sample, and a cell that takes its
// polarity from whichever light is the larger does not show its fault; off the tie it opens both of its charge
// stores inside one half-cycle and reduces too much.
void testOptoLinkedAntiphaseLowTone()
{
    // Both channels are read (2026-11-03). Both inputs are the same -12 dBFS 40 Hz tone (the antiphase right one
    // 0.4 microseconds off the tie, so the larger light alternates every quarter cycle), so the linked pair must
    // apply the same gain to both: the right output level has to equal the left's. kLinkSymmetryDb is the file's
    // dual-mono identity bound (testOptoInternalStereoLinkUsesSignedMaximum). Main 92e1e201 reads R - L = 0
    // exactly in phase and +0.0000305 / +0.0000343 dB in antiphase (PR 81.25 / 100), the off-tie offset's own
    // asymmetry, 2.9x inside the bound.
    constexpr float kLinkSymmetryDb = 1.0e-4f;
    float worstSymmetryDb = 0.0f;
    struct Row { float peakReduction, referenceAddedDb; };
    for (const Row row : {Row{81.25f, 0.04f}, Row{100.0f, 0.21f}})
    {
        float inPhaseRight = 0.0f, antiphaseRight = 0.0f;
        const float inPhase = renderOptoLinkedLowTone(row.peakReduction, 0.0, &inPhaseRight);
        const float antiphase = renderOptoLinkedLowTone(row.peakReduction, 3.141592653589793 - 1.0e-4,
                                                        &antiphaseRight);
        const float addedDb = duskaudio::gainToDecibels(inPhase) - duskaudio::gainToDecibels(antiphase);
        const float inPhaseSymmetryDb = duskaudio::gainToDecibels(inPhaseRight) - duskaudio::gainToDecibels(inPhase);
        const float antiphaseSymmetryDb = duskaudio::gainToDecibels(antiphaseRight)
                                        - duskaudio::gainToDecibels(antiphase);
        std::printf("opto linked antiphase low tone: PR %.2f reference %+.2f dB measured %+.6f dB delta %+.6f dB\n",
                    static_cast<double>(row.peakReduction), static_cast<double>(row.referenceAddedDb),
                    static_cast<double>(addedDb), static_cast<double>(addedDb - row.referenceAddedDb));
        std::printf("opto linked antiphase low tone right channel: PR %.2f in-phase R-L %+.9f dB, antiphase R-L "
                    "%+.9f dB (symmetry bound %.1e)\n", static_cast<double>(row.peakReduction),
                    static_cast<double>(inPhaseSymmetryDb), static_cast<double>(antiphaseSymmetryDb),
                    static_cast<double>(kLinkSymmetryDb));
        require(std::abs(addedDb - row.referenceAddedDb) < 0.5f,
                "linked Opto pair reduces an antiphase low tone as it does an in-phase one");
        for (const float symmetryDb : {inPhaseSymmetryDb, antiphaseSymmetryDb})
            worstSymmetryDb = std::max(worstSymmetryDb,
                                       std::isfinite(symmetryDb) ? std::abs(symmetryDb)
                                                                 : std::numeric_limits<float>::infinity());
    }
    // After every left-channel check, so a right-channel failure cannot hide one.
    require(worstSymmetryDb < kLinkSymmetryDb,
            "linked Opto pair applies the same gain to both channels of an equal low tone");
}

void testOptoLinkedQuadratureLowTone()
{
    // LA-2A reference at Limit, Peak Reduction 81.25, 48 kHz, measured over the third second.
    // The added reduction is relative to the same tone and settings with the channels in phase.
    struct Row { double frequency; std::array<float, 2> referenceAddedDb; };
    constexpr std::array<Row, 2> rows{{
        {40.0, {{2.218857f, 2.218829f}}},
        {60.0, {{2.765731f, 2.765708f}}}
    }};
    for (const auto& row : rows)
    {
        std::array<float, 2> inPhase{}, quadrature{};
        inPhase[0] = renderOptoLinkedLowTone(81.25f, 0.0, &inPhase[1], row.frequency);
        quadrature[0] = renderOptoLinkedLowTone(81.25f, 1.5707963267948966, &quadrature[1], row.frequency);
        for (size_t ch = 0; ch < inPhase.size(); ++ch)
        {
            const float addedDb = duskaudio::gainToDecibels(inPhase[ch])
                                - duskaudio::gainToDecibels(quadrature[ch]);
            const float error = addedDb - row.referenceAddedDb[ch];
            std::printf("opto quadrature low tone %.0f Hz channel %zu reference %.6f measured %.6f error %+.6f dB\n",
                        row.frequency, ch, static_cast<double>(row.referenceAddedDb[ch]),
                        static_cast<double>(addedDb), static_cast<double>(error));
            require(std::abs(error) < 0.5f,
                    "Opto Limit quadrature bass follows the reference within the stereo routing envelope");
        }
    }
}

void testDigitalLookaheadMixAlignment()
{
    // 100 Hz against 5 ms of lookahead is half a period: a dry path taken from
    // the undelayed input cancels the wet one at 50% local mix.
    constexpr float lookaheadMs = 5.0f;
    for (const float frequency : {100.0f, 300.0f, 997.0f})
    {
        const float wet = renderLookaheadSine(100.0f, frequency, lookaheadMs);
        const float half = renderLookaheadSine(50.0f, frequency, lookaheadMs);
        const float delta = std::abs(duskaudio::gainToDecibels(half / std::max(wet, 1.0e-9f)));
        require(delta < 0.05f, "digital lookahead 50% mix has no comb ripple");
        std::printf("digital lookahead mix: %.0f Hz delta=%.5f dB\n",
                    static_cast<double>(frequency), static_cast<double>(delta));
    }
}

void testGoldenVectors(int selectedMode = -1)
{
    constexpr int kSamples = 4096;
    // These vectors were recorded from this extracted core. They detect drift
    // from its current behaviour; they do NOT prove parity with the JUCE
    // original, which was not used as the recording oracle.
    //
    // Opto is intentionally absent. It is being rebuilt against measured
    // commercial-hardware data, and its old recorded values describe
    // superseded behaviour. Do not restore them or use them to judge the new
    // implementation: the hardware reference is the only Opto oracle.
    // VCA left 2026-09-01 for the same reason: it is being rebuilt against
    // the measured reference VCA compressor (VCA reference-comparison harness), whose
    // static and control laws already differ from the JUCE implementation.
    constexpr duskaudio::MultiCompMode modes[] = {
        duskaudio::MultiCompMode::FET,
        duskaudio::MultiCompMode::Bus, duskaudio::MultiCompMode::FetBlue,
        duskaudio::MultiCompMode::StudioVCA, duskaudio::MultiCompMode::Digital,
        duskaudio::MultiCompMode::Multiband};
    // Re-recorded 2026-08-19: affected hardware modes encoded stale oversampling-rate coefficients.
    // FET was re-recorded 2026-08-25 after the measured reference calibration,
    // again 2026-08-26 when the attack drive law was inverted to match the
    // reference's measured direction (0.059634957/0.266311735), and again the
    // same day when that law's unmeasured shallow-drive segment was replaced by
    // the measured six-anchor table (0.042118039/0.242844120), and again the
    // same day when the measured +0.149329 dB pre-detector gain excess was
    // removed from fetInputGainDb (0.039900590/0.242788911 -> below; this
    // vector runs at Input 18 dB, i.e. deep reduction, where a pre-detector
    // change passes at the output slope, hence the small -0.030 dB move), and
    // again the same day when fetBroadbandK2 was re-fitted against the measured
    // H2 surface (0.039760567/0.242730290 -> below). That last move is larger
    // than a colour term looks like it should be, and the reason is the vector
    // itself: 512 of its 4096 samples are the step and the rest is the attack
    // transient, so it integrates the whole 0-25 dB reduction sweep, including
    // the band where the old table read 5.1 dB high. The settled-sine static
    // grid, by contrast, moved 3.7e-05 dB across all 80 cells. Restoring the
    // old table reproduces 0.039760567/0.242730290 exactly, which is what
    // establishes this table as the sole cause. And again the same day when the
    // low-frequency colour coefficient became the measured `fetLowFrequencyK2`
    // table instead of `0.0400 * clamp(grDb / 12) * saturation`
    // (0.039726499/0.241402537 -> below). Restoring the old expression
    // reproduces that pair exactly, and the settled-sine static grid moved
    // 1.6e-07 dB across all 80 cells, so this table is likewise the sole cause.
    // The depth-gated intermediate FET population then moved only the vintage
    // vector to 0.038088631/0.241441056; restoring the single slow population
    // reproduces 0.039597437/0.241449714 and fails this assertion. Finally, the
    // measured reduction-dependent broadband cubic moved it to
    // 0.038748693/0.255038023. Restoring its constant -0.006 coefficient
    // reproduces 0.038088631/0.241441056 and fails this assertion. The jointly
    // closed low-frequency T3 and broadband K3 coordinate pair then moved it to
    // 0.038780950/0.259218961; restoring the Wave 12 odd-order coefficients
    // reproduces 0.038748693/0.255038023 and fails this assertion.
    //
    // Re-recorded 2026-08-26 (Wave 20) to the value below. This vector had gone
    // stale: Waves 17-20A were accepted against their own targeted gates while
    // the full suite was not re-run, so the pair above describes the pre-Wave-17
    // core. The move is attributed, not assumed. Forcing `fetAttackKnobScale`
    // to return 1.0f -- its pre-Wave-20A identity -- reproduces
    // 0.038771123/0.259201407, so the Wave 20A drive-dependent Attack-knob
    // correction accounts for essentially the whole move; the remaining
    // 9.8e-06 of RMS is Waves 17-19 (stereo link, the ratio-specific detector
    // caps, and the All-buttons overload memory), which touch this vector only
    // where its transient grazes the deep-reduction caps.
    //
    // The Wave 20 startup peak ceiling itself moves this vector by EXACTLY
    // zero: the stage-disabled diagnostic binary 28dd845b6adf reports the same
    // 0.039380543/0.259151727 pair. This vector runs at Output 1.0, above the
    // `outputControlBlend` fade-out at Output position 0.90, so the ceiling is
    // switched off for it by construction -- which is the intended protection
    // for the already-matched Output=1 ceiling sweep, here observed working.
    //
    // Re-recorded 2026-08-27 (Wave 21) after bounding only the source passed to
    // the measured broadband K3 polynomial. The fitted coefficient is retained
    // throughout its measured domain, while the first uncompressed cycle no
    // longer extrapolates that cubic tens of times beyond the fitted source
    // range. Removing the bound by setting kFetBroadbandK3SourceLimit to 1000
    // reproduces the prior 0.039380543/0.259151727 pair exactly; restoring the
    // bound moves only FET to 0.043111119/0.593543887. The six neighbouring
    // modes print the same nine-decimal values in both control runs.
    //
    // The six neighbouring mode values remain the original regression oracles
    // and must stay byte-identical across any vintage-FET change. They did:
    // only mode=1 moved at any point in this wave.
    // BUS re-recorded 2026-09-08 after the independently validated bus-compressor static
    // law calibration (72 fit cells, 171 held-out cells). Its old fixture
    // encoded the uncalibrated threshold/slope. Re-recorded again after the
    // measured BUS detector timing/coupling changes; all sibling oracles remain.
    // BUS defaults to 2:1. Its RMS was re-recorded on 2026-09-09 after the
    // independent knee/headroom/transient gates validated that ratio's curve
    // and attack calibration. Re-recorded after native clean-path/saturation
    // captures proved the generic BUS colour was spurious. Siblings unchanged.
    // Re-recorded 2026-09-11 after the 2:1 upper-law nodes and the release-
    // dependent charge offset (2026-09-11 BUS recalibration report); this
    // vector's crests reach 2:1 over ~32 dB, where the old law was extrapolated.
    // Re-recorded after the complete BUS law/detector calibration; native gates
    // and the stable Auto shape guard are documented in the finish report.
    // Native taper16 promotion: FET RMS .043111119 -> .043101102, peak .593543887 -> .593093991.
    // Trial B 2600 Hz audio control: BUS RMS .020585179 -> .021936152, peak .349974662 -> .349974453.
    // 127-tap wide oversampler (latency 27 -> 67 shifts the fixed analysis window):
    // FET .043101102/.593093991 -> .042996734/.593003154, BUS .021936152/.349974453 ->
    // .021881176/.349883616, VCA .618480802/1.836098075 -> .615188122/1.836065888,
    // Studio .195874527/.657691538 -> .195212007/.657659471, Digital .173109755 -> .172583029,
    // mode 7 .212109938/.815853894 -> .212110028/.815853953.
    // H-S2R 3500/12000 Hz audio control: BUS RMS .021881176 -> .021684144
    // (delta -.000197032); peak .349883616 unchanged. Re-recorded 2026-09-17.
    // FET feedback gain computer (candidate C6: one capacitor on the rectified
    // output, saturating slow population, depth-dependent release, second-order
    // 9.88 Hz LF stage; fet-parity 2026-10-04): FET RMS .042996734 ->
    // .047884170, peak .593003154 -> .609301269 (the build before this change
    // printed .042997077/.593044102, inside the bound). Re-recorded 2026-10-04
    // with the owner's approval; the five sibling modes print unchanged values.
    // FET attack lag pole (fbAttackLagRatio / fbAttackLagSlope, fet-parity
    // 2026-10-05): FET RMS .047884170 -> .048171215, peak .609301269 ->
    // .644106686. Re-recorded 2026-10-06 with the owner's approval; the five
    // sibling modes print unchanged values.
    // FET attack turn-on in place of the lag pole (fbTurnOnDb / fbTurnOnBiasDb,
    // lag ratio 0) and the Release pot taper (fbReleaseTaperEnd /
    // fbReleaseTaperCurve; this vector's Release sits below the taper's range),
    // fet-parity 2026-10-06: FET RMS .048171215 -> .047656160, peak
    // .644106686 -> .611023188. Re-recorded 2026-10-06 with the owner's
    // approval; the five sibling modes print unchanged values.
    // FET loop changes landed 2026-10-07..16 (dark-release limit, slow state in
    // double, land10, sub-knee static law): FET RMS .047656160 -> .043774959,
    // peak .611023188 -> .553591609. Re-recorded 2026-10-17 with the owner's
    // approval; the five sibling modes stay within the bound.
    // FET 4:1 release depth term and its recalibrated constants (2026-10-18):
    // FET RMS .043774959 -> .043787036,
    // peak .553591609 -> .553540170, inside the bound but re-recorded with the
    // owner's approval so the next change has the full bound; siblings unchanged.
    // Studio VCA converted to the measured studio VCA reference (peak detector, measured static law and release /
    // attack laws, host rate; 2026-10-26, owner's conversion request): Studio VCA RMS .195212007 -> .161433503,
    // peak .657659471 -> .349220395; siblings unchanged, bound unchanged.
    // FET BLUE replaces the generic Studio FET in mode 4 (the FET loop with its own measured voice; 2026-10-27,
    // owner's request): mode-4 RMS .615188122 -> .061227035, peak 1.836065888 -> .488671184; siblings unchanged,
    // bound unchanged.
    // Digital / Multiband re-recorded 2026-10-27 after independent soft-knee
    // and flat-recombination regressions established the corrected laws.
    // Restoring the old knee / uncompensated splits fails these same bounds;
    // all six hardware modes also byte-null against the pre-fix step/burst.
    // FET BLUE's tip balance referred to the nominal Release (fbTipReferenceShare; 2026-10-27, owner's approval):
    // mode-4 RMS .061227035 -> .059194174, peak unchanged; siblings unchanged, bound unchanged.
    // FET BLUE's creep element and the constants refitted with it (fbCreepShare, refit 8; 2026-10-29, owner's
    // approval): mode-4 RMS .059194174 -> .057669543, peak unchanged; siblings unchanged, bound unchanged.
    // FET BLUE's gain element bends the signal as the reference's does (MultiCompFetBlueCellLaw.hpp; 2026-12-22):
    // mode-4 RMS .057669543 -> .057527512, peak .488671184 -> .508806050; siblings unchanged, bound unchanged. The
    // same signal through the reference: the waveform left over falls from -16.4 to -16.6 dB in the first 4096
    // samples and from -18.1 to -18.4 dB in the first 8192. The peak is the DC step's first sample, which the
    // reference band-limits: there it stands 1.4 dB over the reference's, where it stood 1.0 dB over.
    // Internal 4:1 now follows Output on the first crest. For this step the
    // independent onset peak was 0.401740, previously 0.553540 in the core.
    // The 4:1 attack and early gain curve moved this step/burst RMS
    // toward the independent 0.039997 render. Keep the first crest guard.
    // Both FET modes run the measured detector circuit (MultiCompFetCircuit.hpp; 2026-12-23): mode-1 RMS .041610885 ->
    // .039807227, peak .366986364 -> .385402024, both nearer the reference's .039997 and .401740; mode-4 RMS .057527512
    // -> .052062348, peak .508806050 -> .460520834, where the reference's peak is .433: 0.5 dB over, after 1.4.
    // Siblings unchanged, bound unchanged.
    // FET BLUE's element and amplifier are one curve of the knobs' gain, and its loop loses charge by where a sample lands
    // (MultiCompFetBlueCellLaw.hpp, MultiCompFetCircuit.hpp; 2026-12-24): mode-4 RMS .052062348 -> .052156623, peak
    // .460520834 -> .455457330, where the reference's peak is .433. Siblings unchanged, bound unchanged.
    // FET BLACK's output stage holds a clipped onset as the reference does, and its loop is solved closer
    // (MultiCompFetBlackBend.hpp, MultiCompFetCircuit.hpp; 2026-12-24): mode-1 RMS .039807227 -> .039779119, peak
    // .385402024 -> .386699885, where the reference has .039997 and .401740. Siblings unchanged, bound unchanged.
    constexpr float expectedRms[] = {0.039779119f, 0.021684144f,
                                     0.052156623f, 0.161433503f, 0.172472671f, 0.213454589f};
    constexpr float expectedPeak[] = {0.386699885f, 0.349883616f,
                                      0.455457330f, 0.349220395f, 0.349556237f, 0.820877731f};
    std::puts("golden vectors: six JUCE-oracle modes, deterministic step/sine-burst RMS peak");
    for (size_t vectorIndex = 0; vectorIndex < std::size(modes); ++vectorIndex)
    {
        const int mode = static_cast<int>(modes[vectorIndex]);
        if (selectedMode >= 0 && mode != selectedMode) continue;
        MultiCompDSP dsp;
        dsp.prepare(48000.0, 256);
        dsp.setOversampling(0);
        dsp.setMode(mode);
        dsp.setMix(100.0f);
        dsp.setParameter(MultiCompDSP::Parameter::SidechainHP, 0.0f);
        dsp.setParameter(MultiCompDSP::Parameter::FetInput, 18.0f);
        dsp.setParameter(MultiCompDSP::Parameter::FetOutput, -4.0f);
        dsp.setParameter(MultiCompDSP::Parameter::FetAttack, 0.8f);
        dsp.setParameter(MultiCompDSP::Parameter::FetRelease, 150.0f);
        dsp.setParameter(MultiCompDSP::Parameter::VcaThreshold, -20.0f);
        dsp.setParameter(MultiCompDSP::Parameter::VcaRatio, 4.0f);
        dsp.setParameter(MultiCompDSP::Parameter::BusThreshold, -18.0f);
        dsp.setParameter(MultiCompDSP::Parameter::StudioVcaThreshold, -20.0f);
        dsp.setParameter(MultiCompDSP::Parameter::DigitalThreshold, -20.0f);
        std::vector<float> output;
        output.reserve(kSamples);
        for (int block = 0; block < kSamples / 256; ++block)
        {
            std::vector<float> in(256), out(256);
            for (int i = 0; i < 256; ++i)
            {
                const int n = block * 256 + i;
                in[static_cast<size_t>(i)] = n < 512 ? 0.35f : 0.55f * std::sin(2.0f * kPi * 997.0f * n / 48000.0f);
            }
            const float* inputs[] = {in.data()}; float* outputs[] = {out.data()};
            dsp.processBlock(inputs, outputs, 1, 256);
            output.insert(output.end(), out.begin(), out.end());
        }
        double sum = 0.0; float peak = 0.0f;
        for (float sample : output) { sum += static_cast<double>(sample) * sample; peak = std::max(peak, std::abs(sample)); }
        const float valueRms = static_cast<float>(std::sqrt(sum / output.size()));
        std::printf("  mode=%d rms=%.9f peak=%.9f\n", mode, valueRms, peak);
        const bool unchanged = std::abs(valueRms - expectedRms[vectorIndex]) <= 1.0e-4f
                            && std::abs(peak - expectedPeak[vectorIndex]) <= 1.0e-4f;
        if (!unchanged)
            std::fprintf(stderr, "golden mismatch mode=%d expected=(%.9f, %.9f) actual=(%.9f, %.9f)\n",
                         mode, expectedRms[vectorIndex], expectedPeak[vectorIndex], valueRms, peak);
        require(unchanged, "golden vector unchanged");
    }
}

void configureNeutralMultiband(MultiCompDSP& dsp)
{
    dsp.setMode(static_cast<int>(duskaudio::MultiCompMode::Multiband));
    dsp.setOversampling(0);
    dsp.setParameter(MultiCompDSP::Parameter::MbMix, 100.0f);
    dsp.setParameter(MultiCompDSP::Parameter::MbOutput, 0.0f);
    dsp.setParameter(MultiCompDSP::Parameter::Distortion, 0.0f);
    dsp.setParameter(MultiCompDSP::Parameter::NoiseEnable, 0.0f);
    for (int band = 0; band < duskaudio::kMultiCompBands; ++band)
    {
        dsp.setMultibandParameter(band, MultiCompDSP::MultibandParameter::Threshold, 0.0f);
        dsp.setMultibandParameter(band, MultiCompDSP::MultibandParameter::Ratio, 1.0f);
    }
}

float renderSoloedLowBand(bool enabled, bool bypass)
{
    MultiCompDSP dsp;
    dsp.prepare(48000.0, 256);
    configureNeutralMultiband(dsp);
    dsp.setMultibandParameter(0, MultiCompDSP::MultibandParameter::Enabled, enabled ? 1.0f : 0.0f);
    dsp.setMultibandParameter(0, MultiCompDSP::MultibandParameter::Bypass, bypass ? 1.0f : 0.0f);
    dsp.setMultibandParameter(0, MultiCompDSP::MultibandParameter::Solo, 1.0f);
    std::vector<float> input(256), output(256);
    const float* ip[] = {input.data()}; float* op[] = {output.data()};
    for (int block = 0; block < 80; ++block)
    {
        for (int i = 0; i < 256; ++i)
            input[static_cast<size_t>(i)] = 0.25f * std::sin(2.0f * kPi * 80.0f * static_cast<float>(block * 256 + i) / 48000.0f);
        dsp.processBlock(ip, op, 1, 256);
    }
    return rms(output);
}

void testMultibandEnabledTopology()
{
    const float disabled = renderSoloedLowBand(false, false);
    const float bypassed = renderSoloedLowBand(true, true);
    std::printf("multiband Enabled topology: disabled-solo RMS %.9g; bypassed-solo RMS %.9g\n",
                disabled, bypassed);
    require(disabled > 0.1f, "Solo on a disabled band leaves the active bands audible");
    require(bypassed > 0.1f, "bypassed band remains audible without compression");

    MultiCompDSP minimumTwo;
    minimumTwo.prepare(48000.0, 256);
    configureNeutralMultiband(minimumTwo);
    for (int band = 0; band < duskaudio::kMultiCompBands; ++band)
        minimumTwo.setMultibandParameter(band, MultiCompDSP::MultibandParameter::Enabled, 0.0f);
    std::vector<float> input(256, 0.25f), output(256);
    const float* ip[] = {input.data()}; float* op[] = {output.data()};
    for (int block = 0; block < 20; ++block) minimumTwo.processBlock(ip, op, 1, 256);
    require(rms(output) > 0.1f, "all-disabled automation snapshot still enforces two active bands");
}

void testCrossoverAutomationContinuity()
{
    MultiCompDSP dsp;
    dsp.prepare(48000.0, 256);
    configureNeutralMultiband(dsp);
    std::vector<float> input(256), output(256);
    const float* ip[] = {input.data()}; float* op[] = {output.data()};
    float previous = 0.0f, steadyMaxDelta = 0.0f;
    for (int block = 0; block < 40; ++block)
    {
        for (int i = 0; i < 256; ++i)
            input[static_cast<size_t>(i)] = 0.25f * std::sin(2.0f * kPi * 350.0f * static_cast<float>(block * 256 + i) / 48000.0f);
        dsp.processBlock(ip, op, 1, 256);
        if (block == 39)
        {
            previous = output.back();
            for (int i = 1; i < 256; ++i)
                steadyMaxDelta = std::max(steadyMaxDelta, std::abs(output[static_cast<size_t>(i)] - output[static_cast<size_t>(i - 1)]));
        }
    }
    dsp.setParameter(MultiCompDSP::Parameter::Crossover1, 500.0f);
    for (int i = 0; i < 256; ++i)
        input[static_cast<size_t>(i)] = 0.25f * std::sin(2.0f * kPi * 350.0f * static_cast<float>(40 * 256 + i) / 48000.0f);
    dsp.processBlock(ip, op, 1, 256);
    const float boundaryStep = std::abs(output.front() - previous);
    float automationMaxDelta = boundaryStep;
    for (int i = 1; i < 256; ++i)
        automationMaxDelta = std::max(automationMaxDelta, std::abs(output[static_cast<size_t>(i)] - output[static_cast<size_t>(i - 1)]));
    std::printf("crossover automation: steady max delta %.9g; automation max delta %.9g; ratio %.4f\n",
                steadyMaxDelta, automationMaxDelta, automationMaxDelta / std::max(steadyMaxDelta, 1.0e-9f));
    require(automationMaxDelta < steadyMaxDelta * 1.2f, "crossover automation does not create a block-boundary transient");
}

float renderReprepareTone(MultiCompDSP& dsp, float frequency)
{
    dsp.reset();
    std::vector<float> in(256), out(256);
    double sum = 0.0;
    for (int block = 0; block < 80; ++block)
    {
        for (int i = 0; i < 256; ++i)
            in[static_cast<size_t>(i)] = 0.2f * std::sin(2.0f * kPi * frequency * static_cast<float>(block * 256 + i) / 96000.0f);
        const float* ip[] = {in.data()}; float* op[] = {out.data()};
        dsp.processBlock(ip, op, 1, 256);
        if (block >= 76)
            for (float sample : out) sum += static_cast<double>(sample) * sample;
    }
    return static_cast<float>(std::sqrt(sum / (4.0 * 256.0)));
}

void testReprepareMultiband()
{
    MultiCompDSP reused, fresh;
    reused.prepare(48000.0, 256);
    configureNeutralMultiband(reused);
    reused.prepare(96000.0, 256);
    fresh.prepare(96000.0, 256);
    configureNeutralMultiband(fresh);
    float maxDelta = 0.0f;
    for (const float frequency : {50.0f, 500.0f, 3000.0f, 10000.0f})
    {
        const float a = renderReprepareTone(reused, frequency);
        const float b = renderReprepareTone(fresh, frequency);
        require(a > 1.0e-5f && b > 1.0e-5f, "re-prepare band-tone comparison produces output");
        maxDelta = std::max(maxDelta, std::abs(a - b));
    }
    require(maxDelta < 1.0e-6f, "re-prepare 48 kHz to 96 kHz matches fresh multiband");
    std::printf("multiband re-prepare: max band-tone energy delta %.9g\n", maxDelta);
}

void testSettledGlides()
{
    using Access = duskaudio::MultiCompDSPTestAccess;
    using P = MultiCompDSP::Parameter;
    MultiCompDSP dsp;
    dsp.setMode(static_cast<int>(duskaudio::MultiCompMode::VCA));
    dsp.setParameter(P::VcaThreshold, -40.0f);
    dsp.setParameter(P::AutoMakeup, 1.0f);
    dsp.setMix(50.0f);
    dsp.prepare(48000.0, 256);
    std::array<float, 256> input{}, output{};
    const float* in[] = {input.data()};
    float* out[] = {output.data()};
    for (int i = 0; i < 256; ++i)
        input[i] = 0.5f * std::sin(i * 0.19634954f);
    for (int block = 0; block < 400; ++block) dsp.processBlock(in, out, 1, 256);
    const float lift = Access::autoGainDb(dsp);
    dsp.setMix(100.0f);
    dsp.setParameter(P::AutoMakeup, 0.0f);
    dsp.processBlock(in, out, 1, 256);
    const float moving = Access::mix(dsp);
    for (int block = 0; block < 256; ++block) dsp.processBlock(in, out, 1, 256);
    const float mix = Access::mix(dsp), gain = Access::autoGainDb(dsp);
    std::printf("glides: first mix %.9g, settled %.9g, auto %.9g -> %.9g dB\n", moving, mix, lift, gain);
    require(moving > 0.5f && moving < 1.0f && lift > 0.5f && mix == 1.0f && gain == 0.0f,
            "Mix and Auto Makeup move and settle exactly on their targets");
}

void testSameRateReprepare()
{
    auto configure = [](MultiCompDSP& dsp) {
        dsp.setMode(static_cast<int>(duskaudio::MultiCompMode::Digital));
        dsp.setOversampling(2);
        dsp.setMix(73.0f);
        dsp.setParameter(MultiCompDSP::Parameter::GlobalLookahead, 10.0f);
        dsp.setParameter(MultiCompDSP::Parameter::DigitalLookahead, 10.0f);
        dsp.setParameter(MultiCompDSP::Parameter::DigitalThreshold, -30.0f);
        dsp.setParameter(MultiCompDSP::Parameter::DigitalRatio, 8.0f);
        dsp.setParameter(MultiCompDSP::Parameter::DigitalAttack, 0.3f);
        dsp.setParameter(MultiCompDSP::Parameter::DigitalRelease, 80.0f);
        dsp.setParameter(MultiCompDSP::Parameter::NoiseEnable, 0.0f);
    };

    MultiCompDSP repeated, fresh;
    configure(repeated);
    repeated.prepare(48000.0, 256);
    configure(fresh);
    fresh.prepare(48000.0, 256);

    std::array<float, 256> inputLeft{}, inputRight{}, repeatedLeft{}, repeatedRight{}, freshLeft{}, freshRight{};
    const float* input[] = {inputLeft.data(), inputRight.data()};
    float* repeatedOutput[] = {repeatedLeft.data(), repeatedRight.data()};
    float* freshOutput[] = {freshLeft.data(), freshRight.data()};
    // Fill both lookaheads and drive the detector. Two adjacent prepare calls
    // without audio between them cannot detect retained samples or gain.
    inputLeft.fill(0.8f);
    inputRight.fill(-0.4f);
    for (int block = 0; block < 8; ++block)
        repeated.processBlock(input, repeatedOutput, 2, 256);
    repeated.prepare(48000.0, 256);
    float maxDelta = 0.0f, outputPeak = 0.0f;
    for (int block = 0; block < 8; ++block)
    {
        for (int i = 0; i < 256; ++i)
        {
            const int n = block * 256 + i;
            inputLeft[static_cast<size_t>(i)] = 0.6f * std::sin(2.0f * kPi * 997.0f * static_cast<float>(n) / 48000.0f);
            inputRight[static_cast<size_t>(i)] = 0.3f * std::sin(2.0f * kPi * 431.0f * static_cast<float>(n) / 48000.0f);
        }
        repeated.processBlock(input, repeatedOutput, 2, 256);
        fresh.processBlock(input, freshOutput, 2, 256);
        for (int i = 0; i < 256; ++i)
            for (int ch = 0; ch < 2; ++ch)
            {
                const float a = ch == 0 ? repeatedLeft[static_cast<size_t>(i)] : repeatedRight[static_cast<size_t>(i)];
                const float b = ch == 0 ? freshLeft[static_cast<size_t>(i)] : freshRight[static_cast<size_t>(i)];
                maxDelta = std::max(maxDelta, std::abs(a - b));
                outputPeak = std::max(outputPeak, std::abs(a));
            }
    }
    require(outputPeak > 1.0e-3f, "same-rate re-prepare comparison produces signal");
    require(repeated.getGainReduction() < -0.5f, "same-rate re-prepare comparison produces compression");
    require(repeated.getLatencySamples() == fresh.getLatencySamples(),
            "same-rate re-prepare preserves latency configuration");
    std::printf("same-rate re-prepare: latency=%d max output delta %.9g\n",
                repeated.getLatencySamples(), maxDelta);
    require(maxDelta < 1.0e-7f, "same-rate re-prepare matches a freshly prepared core");
}

// Level of `seconds` of a 1 kHz sine, stereo, measured over the last second.
float renderHighRateToneDb(duskaudio::MultiCompMode mode, double rate, float& peak, bool& finite)
{
    constexpr int kBlock = 512;
    MultiCompDSP dsp;
    dsp.setMode(static_cast<int>(mode));
    dsp.setParameter(MultiCompDSP::Parameter::SidechainHP, 20.0f);
    dsp.setParameter(MultiCompDSP::Parameter::Crossover1, 20.0f);
    dsp.setParameter(MultiCompDSP::Parameter::OptoPeakReduction, 70.0f);
    dsp.setParameter(MultiCompDSP::Parameter::FetInput, 18.0f);
    dsp.setParameter(MultiCompDSP::Parameter::BusThreshold, -12.0f);
    dsp.setParameter(MultiCompDSP::Parameter::DigitalThreshold, -24.0f);
    dsp.prepare(rate, kBlock);
    std::array<float, kBlock> left{}, right{}, outLeft{}, outRight{};
    const float* input[] = {left.data(), right.data()};
    float* output[] = {outLeft.data(), outRight.data()};
    const int blocks = static_cast<int>(3.0 * rate / kBlock);
    const int measureFrom = static_cast<int>(2.0 * rate / kBlock);
    double power = 0.0;
    long count = 0;
    peak = 0.0f;
    finite = true;
    for (int block = 0; block < blocks; ++block)
    {
        for (int i = 0; i < kBlock; ++i)
        {
            const double t = static_cast<double>(block * kBlock + i) / rate;
            left[static_cast<size_t>(i)] = right[static_cast<size_t>(i)]
                = 0.25f * static_cast<float>(std::sin(2.0 * 3.141592653589793 * 1000.0 * t));
        }
        dsp.processBlock(input, output, 2, kBlock);
        for (int i = 0; i < kBlock; ++i)
        {
            const float y = outLeft[static_cast<size_t>(i)];
            finite = finite && std::isfinite(y) && std::isfinite(outRight[static_cast<size_t>(i)]);
            peak = std::max(peak, std::abs(y));
            if (block >= measureFrom) { power += static_cast<double>(y) * y; ++count; }
        }
    }
    return static_cast<float>(10.0 * std::log10(power / std::max(1L, count) + 1.0e-30));
}


// With a 192 kHz host the reference passes 20 kHz but rejects 30 kHz by over 70 dB.
// Check both the audio path and what actually drives the cell. Odd blocks exercise
// the detector phase carried from one callback to the next.
void testOptoHighRateBandwidth()
{
    // The route change fades out, mutes and fades in (512 samples at 192 kHz). The impulse right after it must play
    // as through the destination route from startup: nothing of the old route is left in the path.
    const auto impulse = [](int from, int to) {
        constexpr int block = 128;
        MultiCompDSP dsp;
        dsp.setMode(static_cast<int>(duskaudio::MultiCompMode::Opto));
        dsp.setParameter(MultiCompDSP::Parameter::OptoPeakReduction, 0.0f);
        dsp.setParameter(MultiCompDSP::Parameter::OptoGain, 25.0f);
        dsp.setParameter(MultiCompDSP::Parameter::StereoLinkMode, static_cast<float>(from));
        dsp.prepare(192000, block);
        std::array<float, block> left{}, right{};
        std::array<std::array<float, block>, 2> result{};
        const float* in[]{left.data(), right.data()};
        float* out[]{result[0].data(), result[1].data()};
        dsp.processBlock(in, out, 2, block);
        dsp.setParameter(MultiCompDSP::Parameter::StereoLinkMode, static_cast<float>(to));
        for (int k = 0; k < 4; ++k) dsp.processBlock(in, out, 2, block);
        left.back() = 0.25f;
        dsp.processBlock(in, out, 2, block);
        left.back() = 0.0f;
        dsp.processBlock(in, out, 2, block);
        return result;
    };
    bool routesMatch = true;
    for (int to : {0, 1})
    {
        const auto reference = impulse(to, to);
        const auto switched = impulse(1 - to, to);
        float peak = 0.0f, error = 0.0f;
        for (size_t ch = 0; ch < reference.size(); ++ch)
            for (size_t i = 0; i < reference[ch].size(); ++i)
            {
                peak = std::max(peak, std::abs(reference[ch][i]));
                const float delta = std::abs(switched[ch][i] - reference[ch][i]);
                routesMatch &= std::isfinite(delta);
                error = std::max(error, delta);
            }
        std::printf("Opto route %d -> %d peak %.9g error %.9g\n", 1 - to, to, peak, error);
        routesMatch &= peak > 0.01f && error < 1.0e-5f;
    }
    require(routesMatch, "Opto plays the entered route alone after an M/S switch");

    const auto level = [](int rate, int setting, int audioHz, int keyHz) {
        constexpr int block = 127;
        MultiCompDSP dsp;
        const bool keyed = keyHz != 0;
        dsp.setMode(static_cast<int>(duskaudio::MultiCompMode::Opto));
        dsp.setParameter(MultiCompDSP::Parameter::OptoPeakReduction, keyed ? 60.0f : 0.0f);
        dsp.setParameter(MultiCompDSP::Parameter::OptoGain, 25.0f);
        dsp.setExternalSidechain(keyed);
        dsp.setParameter(MultiCompDSP::Parameter::Oversampling, static_cast<float>(setting));
        dsp.prepare(rate, block);
        std::array<float, block> signal{}, key{}, result{};
        const float* inputs[]{signal.data()};
        const float* keys[]{key.data()};
        float* outputs[]{result.data()};
        double power = 0.0;
        for (int offset = 0; offset < rate / 2; offset += block)
        {
            const int count = std::min(block, rate / 2 - offset);
            for (int i = 0; i < count; ++i)
            {
                const double t = (offset + i) * (6.283185307179586 / rate);
                signal[i] = static_cast<float>(0.04 * std::sin(audioHz * t));
                key[i] = static_cast<float>(0.2 * std::sin(keyHz * t));
            }
            dsp.processBlockExternal(inputs, keyed ? keys : nullptr, outputs, 1, count);
            for (int i = std::max(0, rate / 4 - offset); i < count; ++i)
                power += static_cast<double>(result[i]) * result[i];
        }
        return 10.0 * std::log10(power / (rate / 4) + 1.0e-30);
    };
    bool audioOk = true, keyOk = true, aligned = true;
    for (const int rate : {88200, 96000, 192000})
        for (const int setting : {0, 1, 2})
        {
            const double carrier = level(rate, setting, 1000, 0);
            const double pass = level(rate, setting, 20000, 0);
            const double stop = level(rate, setting, 30000, 0);
            const double keyed = level(rate, setting, 1000, 1000);
            const double ultrasonic = level(rate, setting, 1000, 30000);
            std::printf("Opto %d Hz %dx RMS: carrier %.3f pass %.3f stop %.3f keyed %.3f ultrasonic %.3f dBFS\n",
                        rate, 1 << setting, carrier, pass, stop, keyed, ultrasonic);
            audioOk &= carrier > -35.0 && std::abs(pass - carrier - 0.8) < 1.0 && stop < carrier - 50.0;
            keyOk &= keyed < carrier - 5.0 && std::abs(ultrasonic - carrier) < 1.0;

            // The input FIR and the phase-rate filters share the host latency budget.
            MultiCompDSP dsp;
            dsp.setHostLatencyPadding(true);
            dsp.setMode(static_cast<int>(duskaudio::MultiCompMode::Opto));
            dsp.setParameter(MultiCompDSP::Parameter::OptoPeakReduction, 0.0f);
            dsp.setParameter(MultiCompDSP::Parameter::OptoGain, 25.0f);
            dsp.setParameter(MultiCompDSP::Parameter::Oversampling, static_cast<float>(setting));
            constexpr int block = 192;
            dsp.prepare(rate, block);
            std::array<float, block> pulse{}, output{};
            pulse.front() = 0.25f;
            const float* in[]{pulse.data()};
            float* out[]{output.data()};
            dsp.processBlock(in, out, 1, block);
            const auto peak = std::max_element(output.begin(), output.end(),
                [](float a, float b) { return std::abs(a) < std::abs(b); });
            const int index = static_cast<int>(peak - output.begin());
            std::printf("Opto %d Hz %dx latency: reported %d peak %d amplitude %.6f\n",
                        rate, 1 << setting, dsp.getHostLatencySamples(), index, *peak);
            aligned &= std::abs(*peak) > 0.01f && index == dsp.getHostLatencySamples();
        }
    std::printf("Opto audio bandwidth %s, external key bandwidth %s\n", audioOk ? "pass" : "FAIL", keyOk ? "pass" : "FAIL");
    require(audioOk, "Opto keeps audible treble and rejects ultrasonic audio");
    require(keyOk, "Opto responds to an audible external key and rejects an ultrasonic one");
    require(aligned, "Opto input bandwidth filter fits the reported latency");
}

// At 352.8 kHz and above, rounding a 20 Hz corner's coefficients to float puts
// its poles on or past the unit circle. Before GuardedBiquad the sidechain
// high-pass ran away (compression stopped; in FET the output rose from 0.069 to
// 0.189 peak) and a 20 Hz Multiband crossover pinned the output at 2.0. Every
// mode that uses those sections must stay finite and match its 192 kHz level.
void testHighRateLowCornerFiltersStayStable()
{
    using duskaudio::MultiCompMode;
    for (const MultiCompMode mode : {MultiCompMode::Opto, MultiCompMode::FET, MultiCompMode::Bus,
                                     MultiCompMode::Digital, MultiCompMode::Multiband})
    {
        float peakHigh = 0.0f, peakRef = 0.0f;
        bool finiteHigh = true, finiteRef = true;
        const float high = renderHighRateToneDb(mode, 384000.0, peakHigh, finiteHigh);
        const float ref = renderHighRateToneDb(mode, 192000.0, peakRef, finiteRef);
        std::printf("high-rate filters: mode %d 384 kHz %.3f dB (peak %.4f) 192 kHz %.3f dB (peak %.4f)\n",
                    static_cast<int>(mode), high, peakHigh, ref, peakRef);
        require(finiteHigh && finiteRef, "384 kHz with 20 Hz sidechain and crossover corners stays finite");
        require(peakHigh < 1.0f, "384 kHz with 20 Hz corners does not run away");
        require(std::abs(high - ref) < 0.5f, "384 kHz with 20 Hz corners matches the 192 kHz level");
    }
}

// Gain reduction 12 s into the longest release, after 2 s of heavy reduction.
float gainReductionAfterLongRelease(duskaudio::MultiCompMode mode, double sampleRate, int oversampling)
{
    constexpr int kBlock = 512;
    MultiCompDSP dsp;
    dsp.setParameter(MultiCompDSP::Parameter::Oversampling, static_cast<float>(oversampling));
    dsp.prepare(sampleRate, kBlock);
    dsp.setMode(static_cast<int>(mode));
    dsp.setParameter(MultiCompDSP::Parameter::FetInput, 30.0f);
    dsp.setParameter(MultiCompDSP::Parameter::FetRelease, 1100.0f);
    dsp.setParameter(MultiCompDSP::Parameter::StudioVcaThreshold, -35.0f);
    dsp.setParameter(MultiCompDSP::Parameter::StudioVcaRatio, 10.0f);
    dsp.setParameter(MultiCompDSP::Parameter::StudioVcaRelease, 4000.0f);
    dsp.setParameter(MultiCompDSP::Parameter::DigitalThreshold, -45.0f);
    dsp.setParameter(MultiCompDSP::Parameter::DigitalRatio, 20.0f);
    dsp.setParameter(MultiCompDSP::Parameter::DigitalRelease, 5000.0f);
    for (int band = 0; band < duskaudio::kMultiCompBands; ++band)
    {
        dsp.setMultibandParameter(band, MultiCompDSP::MultibandParameter::Threshold, -30.0f);
        dsp.setMultibandParameter(band, MultiCompDSP::MultibandParameter::Ratio, 10.0f);
        dsp.setMultibandParameter(band, MultiCompDSP::MultibandParameter::Release, 1000.0f);
    }
    std::array<float, kBlock> left{}, outLeft{}, outRight{};
    const float* input[] = {left.data(), left.data()};
    float* output[] = {outLeft.data(), outRight.data()};
    constexpr double pi = 3.14159265358979323846;
    const long total = static_cast<long>(14.0 * sampleRate);
    double phase = 0.0;
    for (long n = 0; n < total; n += kBlock)
    {
        for (int i = 0; i < kBlock; ++i)
        {
            const double amplitude = static_cast<double>(n + i) < 2.0 * sampleRate ? 0.5 : 0.00316;
            left[static_cast<size_t>(i)] = static_cast<float>(amplitude * std::sin(phase));
            phase += 2.0 * pi * 997.0 / sampleRate;
        }
        dsp.processBlock(input, output, 2, kBlock);
    }
    return dsp.getGainReduction();
}

// A release is a time, so how far it has recovered cannot depend on the rate it
// runs at. Float gain envelopes broke that: one release step fell below the float
// spacing near unity gain and the envelope settled short for good, by up to
// 1.16 dB at 192 kHz with 4x oversampling.
void testLongReleaseSettlesAtHighRates()
{
    using duskaudio::MultiCompMode;
    for (const MultiCompMode mode : {MultiCompMode::FetBlue, MultiCompMode::StudioVCA,
                                     MultiCompMode::Digital, MultiCompMode::Multiband})
    {
        const float base = gainReductionAfterLongRelease(mode, 48000.0, 0);
        const float high = gainReductionAfterLongRelease(mode, 192000.0, 2);
        std::printf("long release: mode %d 48 kHz 1x %.4f dB, 192 kHz 4x %.4f dB\n",
                    static_cast<int>(mode), base, high);
        require(std::abs(high - base) < 0.01f,
                "a long release recovers as far at 192 kHz with 4x oversampling as at 48 kHz");
    }
}

// Stereo render of a two-tone programme; returns the left channel.
std::vector<float> renderWithControl(duskaudio::MultiCompMode mode, MultiCompDSP::Parameter control, float value)
{
    constexpr int kBlock = 256;
    MultiCompDSP dsp;
    dsp.setMode(static_cast<int>(mode));
    dsp.setParameter(MultiCompDSP::Parameter::OptoPeakReduction, 70.0f);
    dsp.setParameter(MultiCompDSP::Parameter::FetInput, 18.0f);
    dsp.setParameter(MultiCompDSP::Parameter::BusThreshold, -12.0f);
    dsp.setParameter(MultiCompDSP::Parameter::DigitalThreshold, -24.0f);
    dsp.setParameter(MultiCompDSP::Parameter::StudioVcaThreshold, -24.0f);
    dsp.setParameter(control, value);
    dsp.prepare(48000.0, kBlock);
    std::array<float, kBlock> left{}, right{}, outLeft{}, outRight{};
    const float* input[] = {left.data(), right.data()};
    float* output[] = {outLeft.data(), outRight.data()};
    std::vector<float> rendered;
    for (int block = 0; block < 96; ++block)
    {
        for (int i = 0; i < kBlock; ++i)
        {
            const double t = static_cast<double>(block * kBlock + i) / 48000.0;
            left[static_cast<size_t>(i)] = right[static_cast<size_t>(i)] = static_cast<float>(
                0.3 * std::sin(2.0 * 3.141592653589793 * 80.0 * t) + 0.2 * std::sin(2.0 * 3.141592653589793 * 1700.0 * t));
        }
        dsp.processBlock(input, output, 2, kBlock);
        rendered.insert(rendered.end(), outLeft.begin(), outLeft.end());
    }
    return rendered;
}

// The global Mix and SC HP act only on the faces that show them. Bus and
// Digital carry their own MIX and Multiband its MB Mix; Opto, VCA, Bus and Digital
// carry the sidechain high-pass. Before, a Mix or SC HP set on one face kept
// acting, unseen, after switching to a mode without that control.
void testHiddenControlsStayOutOfModesWithoutThem()
{
    using duskaudio::MultiCompMode;
    using Parameter = MultiCompDSP::Parameter;
    for (const MultiCompMode mode : {MultiCompMode::Bus, MultiCompMode::Digital, MultiCompMode::Multiband})
        require(renderWithControl(mode, Parameter::Mix, 40.0f) == renderWithControl(mode, Parameter::Mix, 100.0f),
                "the global Mix does not act in a mode whose face has its own mix");
    require(renderWithControl(MultiCompMode::Opto, Parameter::Mix, 40.0f)
                != renderWithControl(MultiCompMode::Opto, Parameter::Mix, 100.0f),
            "the global Mix still acts on a face that shows it");
    for (const MultiCompMode mode : {MultiCompMode::FET, MultiCompMode::FetBlue, MultiCompMode::StudioVCA,
                                     MultiCompMode::Multiband})
        require(renderWithControl(mode, Parameter::SidechainHP, 300.0f)
                    == renderWithControl(mode, Parameter::SidechainHP, 0.0f),
                "SC HP does not act in a mode whose face has no sidechain filter");
    for (const MultiCompMode mode : {MultiCompMode::Opto, MultiCompMode::VCA, MultiCompMode::Bus, MultiCompMode::Digital})
        require(renderWithControl(mode, Parameter::SidechainHP, 300.0f)
                    != renderWithControl(mode, Parameter::SidechainHP, 0.0f),
                "SC HP still acts on a face that shows it");
    std::puts("hidden controls: global Mix and SC HP act only where their face shows them");
}

// Global Lookahead belongs to the digital compressors. In the modes that follow
// a hardware unit it used to delay the audio behind an undelayed detector and
// add up to 10 ms of latency. It still adds its latency in Digital and Multiband.
void testGlobalLookaheadOnlyInDigitalModes()
{
    using duskaudio::MultiCompMode;
    using Parameter = MultiCompDSP::Parameter;
    const auto latencyAt = [](MultiCompMode mode, float lookaheadMs) {
        MultiCompDSP dsp;
        dsp.prepare(48000.0, 256);
        dsp.setMode(static_cast<int>(mode));
        dsp.setParameter(Parameter::GlobalLookahead, lookaheadMs);
        return dsp.getLatencySamples();
    };
    for (const MultiCompMode mode : {MultiCompMode::Opto, MultiCompMode::FET, MultiCompMode::VCA,
                                     MultiCompMode::Bus, MultiCompMode::FetBlue, MultiCompMode::StudioVCA})
    {
        require(renderWithControl(mode, Parameter::GlobalLookahead, 10.0f)
                    == renderWithControl(mode, Parameter::GlobalLookahead, 0.0f),
                "Global Lookahead does not act in a mode that follows a hardware unit");
        require(latencyAt(mode, 10.0f) == latencyAt(mode, 0.0f),
                "Global Lookahead adds no latency in a mode that follows a hardware unit");
    }
    for (const MultiCompMode mode : {MultiCompMode::Digital, MultiCompMode::Multiband})
        require(latencyAt(mode, 10.0f) == latencyAt(mode, 0.0f) + 480,
                "Global Lookahead adds its 10 ms to the digital compressors' latency");
    // A lookahead lets the detector hear the onset before the audio does, so
    // the first 5 ms after the audio arrives already come out reduced. A plain
    // delay of audio and detector together would leave the onset as loud as
    // without it. Both digital modes must provide a detector lead.
    // The audio must also arrive where the reported latency says: before it,
    // from 240 to 70 samples ahead (clear of the anti-alias filter's
    // pre-ringing), the output is silent, since the input starts at t = 0.
    const auto peakDb = [](const std::vector<float>& out, size_t from, size_t to) {
        float peak = 0.0f;
        for (size_t i = from; i < to; ++i) peak = std::max(peak, std::abs(out[i]));
        return 20.0f * std::log10(std::max(peak, 1.0e-9f));
    };
    const auto onsetPeakDb = [&](MultiCompMode mode, float lookaheadMs) {
        const std::vector<float> out = renderWithControl(mode, Parameter::GlobalLookahead, lookaheadMs);
        const size_t start = static_cast<size_t>(latencyAt(mode, lookaheadMs));
        if (lookaheadMs > 0.0f)
            require(peakDb(out, start - 240, start - 70) < -60.0f,
                    "the delayed audio arrives no earlier than the reported latency");
        return peakDb(out, start, start + 240);
    };
    const float digitalLead = onsetPeakDb(MultiCompMode::Digital, 0.0f) - onsetPeakDb(MultiCompMode::Digital, 10.0f);
    const float multibandLead = onsetPeakDb(MultiCompMode::Multiband, 0.0f) - onsetPeakDb(MultiCompMode::Multiband, 10.0f);
    require(digitalLead > 1.0f, "Global Lookahead lets Digital reduce the onset before it arrives");
    require(multibandLead > 1.0f, "Global Lookahead lets Multiband reduce the onset before it arrives");
    std::printf("global lookahead: adds latency only in Digital and Multiband; onset lead Digital %.2f dB, "
                "Multiband %.2f dB\n", digitalLead, multibandLead);
}

// Level in dB of one channel of `out` from `from` to the end.
float tailLevelDb(const std::vector<float>& out, size_t from)
{
    double power = 0.0;
    for (size_t i = from; i < out.size(); ++i) power += static_cast<double>(out[i]) * out[i];
    return static_cast<float>(10.0 * std::log10(power / static_cast<double>(std::max<size_t>(1, out.size() - from)) + 1.0e-30));
}

// Nothing advances a mode while another one is selected, so before
// clearModeState a re-entered mode resumed the reduction it held when it was
// left: 8 to 28 dB too deep 10 ms after switching back (FET worst), and still
// several dB for seconds. The quiet stretch before the switch back keeps loud
// audio out of the latency line, so the entered mode must match a freshly
// prepared one from 10 ms on.
void testModeReentryStartsFromRest()
{
    using duskaudio::MultiCompMode;
    // static: MSVC rejects a lambda reading a constant uncaptured (C3493).
    static constexpr int kBlock = 64;
    const auto configure = [](MultiCompDSP& dsp, MultiCompMode mode, double rate, int oversampling) {
        dsp.setMode(static_cast<int>(mode));
        dsp.setOversampling(oversampling);
        dsp.setParameter(MultiCompDSP::Parameter::OptoPeakReduction, 80.0f);
        dsp.setParameter(MultiCompDSP::Parameter::FetInput, 20.0f);
        dsp.setParameter(MultiCompDSP::Parameter::BusThreshold, -12.0f);
        dsp.setParameter(MultiCompDSP::Parameter::DigitalThreshold, -24.0f);
        dsp.setParameter(MultiCompDSP::Parameter::StudioVcaThreshold, -24.0f);
        dsp.prepare(rate, kBlock);
    };
    struct Driver
    {
        MultiCompDSP& dsp;
        double rate;
        double phase = 0.0;
        void run(double seconds, float amplitude, std::vector<float>* capture = nullptr)
        {
            std::array<float, kBlock> left{}, right{}, outLeft{}, outRight{};
            const float* input[] = {left.data(), right.data()};
            float* output[] = {outLeft.data(), outRight.data()};
            const int blocks = static_cast<int>(seconds * rate / kBlock);
            for (int block = 0; block < blocks; ++block)
            {
                for (int i = 0; i < kBlock; ++i)
                {
                    left[static_cast<size_t>(i)] = right[static_cast<size_t>(i)]
                        = amplitude * static_cast<float>(std::sin(phase));
                    phase += 2.0 * 3.141592653589793 * 1000.0 / rate;
                }
                dsp.processBlock(input, output, 2, kBlock);
                if (capture) capture->insert(capture->end(), outLeft.begin(), outLeft.end());
            }
        }
    };
    // Each mode is re-entered from another that ran the loud passage, at the 2x and 4x settings: Opto (FET for Opto
    // itself); Studio VCA, which runs at the host rate while the anti-alias stages and detector feeds of the
    // oversampled modes sit idle; Multiband, which runs none of them; and at 96 kHz vintage FET, which runs at the
    // host rate there (and Opto and FET at 2x under the 4x setting, leaving the 4x inner stage idle). Re-entered
    // after such a spell, a mode must not start from the audio before it.
    for (const double rate : {48000.0, 96000.0})
        for (const int oversampling : {kOversampling2xSetting, kOversampling4xSetting})
        for (int m = 0; m < 8; ++m)
        {
            const auto mode = static_cast<MultiCompMode>(m);
            std::vector<MultiCompMode> vias{mode == MultiCompMode::Opto ? MultiCompMode::FET : MultiCompMode::Opto};
            if (mode != MultiCompMode::StudioVCA) vias.push_back(MultiCompMode::StudioVCA);
            if (mode != MultiCompMode::Multiband) vias.push_back(MultiCompMode::Multiband);
            if (rate > 48000.0 && mode != MultiCompMode::FET && mode != MultiCompMode::Opto)
                vias.push_back(MultiCompMode::FET);
            for (const MultiCompMode other : vias)
            {
                MultiCompDSP fresh, reentered;
                configure(fresh, mode, rate, oversampling);
                configure(reentered, mode, rate, oversampling);
                std::vector<float> freshOut, reenteredOut;
                Driver freshDriver{fresh, rate};
                freshDriver.run(0.3, 0.01f, &freshOut);
                Driver driver{reentered, rate};
                driver.run(2.0, 0.5f);
                reentered.setMode(static_cast<int>(other));
                driver.run(2.0, 0.5f);
                driver.run(0.5, 0.01f);
                reentered.setMode(m);
                // Same quiet tone, phase-aligned with the fresh render's start.
                driver.phase = 0.0;
                driver.run(0.3, 0.01f, &reenteredOut);
                const size_t from = static_cast<size_t>(0.010 * rate);
                const float freshDb = tailLevelDb(freshOut, from);
                const float reenteredDb = tailLevelDb(reenteredOut, from);
                std::printf("mode re-entry %.0f Hz %s: mode %d via %d fresh %.3f dB re-entered %.3f dB\n",
                            rate, oversampling == kOversampling4xSetting ? "4x" : "2x", m, static_cast<int>(other),
                            freshDb, reenteredDb);
                require(std::abs(reenteredDb - freshDb) < 0.1f, "a re-entered mode starts from rest");
            }
        }
}

// An Oversampling change during playback restarts a stage the new factor steps and the old one did not (both from
// Off, the 4x inner stage from 2x): it held the audio from before, and used to replay it. A 1 kHz tone, loud for 1 s
// and then quiet, is switched to the lower setting for 0.5 s of the quiet part and back: the 20 ms after the return
// must not rise more than 6 dB above the settled quiet level (a stale stage replayed the loud passage some 30 dB
// over it).
void testOversamplingRiseDoesNotReplayStaleAudio()
{
    using duskaudio::MultiCompMode;
    static constexpr int kBlock = 64;
    struct Toggle { int high, low; const char* name; };
    const Toggle toggles[] = {{kOversampling2xSetting, kOversamplingOffSetting, "2x/Off/2x"},
                              {kOversampling4xSetting, kOversampling2xSetting, "4x/2x/4x"}};
    float worst = -std::numeric_limits<float>::infinity();
    for (const double rate : {48000.0, 96000.0})
        for (const Toggle& toggle : toggles)
            for (const MultiCompMode mode : {MultiCompMode::VCA, MultiCompMode::Bus, MultiCompMode::Digital,
                                             MultiCompMode::FET})
            {
                MultiCompDSP dsp;
                dsp.setMode(static_cast<int>(mode));
                dsp.setOversampling(toggle.high);
                dsp.setParameter(MultiCompDSP::Parameter::NoiseEnable, 0.0f);
                dsp.prepare(rate, kBlock);
                std::vector<float> out;
                double phase = 0.0;
                const auto run = [&](double seconds, float amplitude) {
                    std::array<float, kBlock> left{}, right{}, outLeft{}, outRight{};
                    const float* input[] = {left.data(), right.data()};
                    float* output[] = {outLeft.data(), outRight.data()};
                    for (int block = 0; block < static_cast<int>(seconds * rate / kBlock); ++block)
                    {
                        for (int i = 0; i < kBlock; ++i)
                        {
                            left[static_cast<size_t>(i)] = right[static_cast<size_t>(i)]
                                = amplitude * static_cast<float>(std::sin(phase));
                            phase += 2.0 * 3.141592653589793 * 1000.0 / rate;
                        }
                        dsp.processBlock(input, output, 2, kBlock);
                        out.insert(out.end(), outLeft.begin(), outLeft.end());
                    }
                };
                run(1.0, 0.5f);
                dsp.setOversampling(toggle.low);
                run(0.5, 0.01f);
                const size_t back = out.size();
                dsp.setOversampling(toggle.high);
                run(0.3, 0.01f);
                float after = 0.0f, settled = 0.0f;
                for (size_t i = back; i < back + static_cast<size_t>(0.020 * rate); ++i)
                    after = std::max(after, std::abs(out[i]));
                for (size_t i = out.size() - static_cast<size_t>(0.1 * rate); i < out.size(); ++i)
                    settled = std::max(settled, std::abs(out[i]));
                const float overDb = 20.0f * std::log10(std::max(after, 1.0e-9f) / std::max(settled, 1.0e-9f));
                std::printf("oversampling rise %.0f Hz %s mode %d: 20 ms after the return %+.2f dB over settled\n",
                            rate, toggle.name, static_cast<int>(mode), overDb);
                worst = std::max(worst, overDb);
            }
    require(worst <= 6.0f, "an Oversampling change does not replay the audio from before it");
}

// The tone the mode-switch tests run: 1 kHz at -6 dBFS.
std::vector<float> modeSwitchTone(double sampleRate, int samples)
{
    std::vector<float> tone(static_cast<size_t>(samples));
    for (int n = 0; n < samples; ++n)
        tone[static_cast<size_t>(n)] = static_cast<float>(
            0.5 * std::sin(2.0 * 3.141592653589793 * 1000.0 * n / sampleRate));
    return tone;
}

struct ModeRequest
{
    int sample;
    duskaudio::MultiCompMode mode;
};

// How a render is hosted. Core: each mode plays at its own latency, and the host splits its block at a request and
// carries on from it. Plugin: as MultiCompPlugin runs the DSP, every mode padded to the one host latency
// (setHostLatencyPadding), with host blocks on a fixed grid of `block` samples that a request splits only where it
// falls, as a host with sample-accurate automation does.
enum class ModeRenderHost { Core, Plugin };

// What a render plays. Wet: Mix at 100 %, so the output is the wet path the duck shapes. Dry: Mix and MB Mix at 0 %.
// Bypass: bypassed from the start, settled after its 30 ms crossfade. Listen: Sidechain Listen on from the start.
enum class ModeRenderPath { Wet, Dry, Bypass, Listen };

// A parameter change made at `sample` (a mode, an Oversampling setting, a Ratio button, ...).
struct ParameterRequest
{
    int sample;
    std::function<void(MultiCompDSP&)> apply;
};

// `input` on both channels through one instance at near-unity settings (no mode compresses the tone; FET's Input
// at -20 dB keeps it linear, 20 dB down; every Multiband band at 0 dB and 1:1), starting in `startMode`, with
// `setup` (if any) applied last before prepare. Each request is made at its sample, which lands mid-block unless it
// falls a multiple of `block` after the block start (`host` says where blocks start). Returns the left channel.
std::vector<float> renderParameterRequests(double sampleRate, int oversampling, int block,
                                           duskaudio::MultiCompMode startMode,
                                           const std::vector<ParameterRequest>& requests,
                                           const std::vector<float>& input, float fetInputDb = -20.0f,
                                           ModeRenderHost host = ModeRenderHost::Core,
                                           ModeRenderPath path = ModeRenderPath::Wet,
                                           const std::function<void(MultiCompDSP&, int)>& beforeBlock = {},
                                           const std::function<void(MultiCompDSP&)>& setup = {})
{
    using Parameter = MultiCompDSP::Parameter;
    MultiCompDSP dsp;
    dsp.setOversampling(oversampling);
    dsp.setMode(static_cast<int>(startMode));
    dsp.setMix(path == ModeRenderPath::Dry ? 0.0f : 100.0f);
    dsp.setParameter(Parameter::MbMix, path == ModeRenderPath::Dry ? 0.0f : 100.0f);
    dsp.setBypass(path == ModeRenderPath::Bypass);
    dsp.setParameter(Parameter::GlobalSidechainListen, path == ModeRenderPath::Listen ? 1.0f : 0.0f);
    dsp.setParameter(Parameter::OptoPeakReduction, 0.0f);
    dsp.setParameter(Parameter::FetInput, fetInputDb);
    dsp.setParameter(Parameter::VcaThreshold, 0.0f);
    dsp.setParameter(Parameter::StudioVcaThreshold, 0.0f);
    dsp.setParameter(Parameter::DigitalThreshold, 0.0f);
    for (int band = 0; band < duskaudio::kMultiCompBands; ++band)
    {
        dsp.setMultibandParameter(band, MultiCompDSP::MultibandParameter::Threshold, 0.0f);
        dsp.setMultibandParameter(band, MultiCompDSP::MultibandParameter::Ratio, 1.0f);
    }
    if (host == ModeRenderHost::Plugin) dsp.setHostLatencyPadding(true);
    if (setup) setup(dsp);
    dsp.prepare(sampleRate, block);
    const int total = static_cast<int>(input.size());
    std::vector<float> left(input.size()), right(input.size());
    size_t next = 0;
    for (int position = 0; position < total;)
    {
        for (; next < requests.size() && requests[next].sample <= position; ++next)
            requests[next].apply(dsp);
        int count = std::min(host == ModeRenderHost::Plugin ? block - position % block : block, total - position);
        if (next < requests.size()) count = std::min(count, requests[next].sample - position);
        const float* inputs[] = {input.data() + position, input.data() + position};
        float* outputs[] = {left.data() + position, right.data() + position};
        if (beforeBlock) beforeBlock(dsp, position);
        dsp.processBlock(inputs, outputs, 2, count);
        position += count;
    }
    return left;
}

// renderParameterRequests with mode requests: the first request's mode from the start, each later one at its sample.
std::vector<float> renderModeRequests(double sampleRate, int oversampling, int block,
                                      const std::vector<ModeRequest>& requests, const std::vector<float>& input,
                                      float fetInputDb = -20.0f, ModeRenderHost host = ModeRenderHost::Core,
                                      ModeRenderPath path = ModeRenderPath::Wet,
                                      const std::function<void(MultiCompDSP&, int)>& beforeBlock = {})
{
    std::vector<ParameterRequest> changes;
    for (size_t k = 1; k < requests.size(); ++k)
    {
        const int mode = static_cast<int>(requests[k].mode);
        changes.push_back({requests[k].sample, [mode](MultiCompDSP& dsp) { dsp.setMode(mode); }});
    }
    return renderParameterRequests(sampleRate, oversampling, block, requests.front().mode, changes, input,
                                   fetInputDb, host, path, beforeBlock);
}

// One segment per request, the mode's own renders included, so every render shares its samples (the same tone
// from sample 0) with the ones it is compared with. Odd, so a request never falls on a block boundary of a chain
// (21 samples into a 32-sample block, 85 into a 256-sample one); 11 ms even at 192 kHz, four times the longest duck.
constexpr int kModeSwitchSegment = 2133;

// The modes of `sequence` over the tone, a segment each: mode k is requested at sample k * kModeSwitchSegment.
std::vector<float> renderModeSwitchSequence(double sampleRate, int oversampling, int block,
                                            const std::vector<duskaudio::MultiCompMode>& sequence,
                                            ModeRenderHost host = ModeRenderHost::Core)
{
    std::vector<ModeRequest> requests;
    for (size_t k = 0; k < sequence.size(); ++k)
        requests.push_back({static_cast<int>(k) * kModeSwitchSegment, sequence[k]});
    return renderModeRequests(sampleRate, oversampling, block, requests,
                              modeSwitchTone(sampleRate, kModeSwitchSegment * static_cast<int>(sequence.size())),
                              -20.0f, host);
}

// The largest step |x[n] - x[n - 1]| over n in [from, to).
float largestStepBetween(const std::vector<float>& x, int from, int to)
{
    float step = 0.0f;
    for (int n = from; n < to; ++n)
        step = std::max(step, std::abs(x[static_cast<size_t>(n)] - x[static_cast<size_t>(n - 1)]));
    return step;
}

// The largest difference |a[n] - b[n]| over n in [from, to).
float largestDifferenceBetween(const std::vector<float>& a, const std::vector<float>& b, int from, int to)
{
    float difference = 0.0f;
    for (int n = from; n < to; ++n)
        difference = std::max(difference, std::abs(a[static_cast<size_t>(n)] - b[static_cast<size_t>(n)]));
    return difference;
}

// The peak |x[n]| over n in [from, to).
float peakBetween(const std::vector<float>& x, int from, int to)
{
    float value = 0.0f;
    for (int n = from; n < to; ++n) value = std::max(value, std::abs(x[static_cast<size_t>(n)]));
    return value;
}

// A switch's click: its largest step |y[n] - y[n-1]| after the request, over the larger of the two modes' steady
// slopes (the largest step of each mode's own render after its first segment). A tone of amplitude A steps at most
// A w per sample (w = 2 pi 1 kHz / fs). The duck's 1 ms smoothstep moves the gain at most 1.5 / F per sample
// (F = fs x 1 ms), so a faded tone steps at most A w + 1.5 A / F = A w (1 + 1.5 / 2 pi): 1.24 times the steady
// slope, and 1.3 leaves room for the two modes' slightly different levels. A replayed or skipped stretch of the
// waveform jumps by up to 2 A, up to fs / (pi 1 kHz) times the slope: 31x at 96 kHz, 61x at 192 kHz (2.9x to 49x
// measured without the duck).
constexpr float kModeSwitchClickBound = 1.3f;
// A switch completes when, over the second half of the segment after its request, the output is the entered mode's
// own render to within 0.05. Without this a duck that never let the new mode back in, or a request never acted on,
// would pass the click and level checks. The two modes of each switch tested differ there by 0.377 or more (Opto's
// extra latency is 45 degrees of the tone at every rate, Multiband has none, FET runs 20 dB down), except VCA and
// Digital, which render alike; entering from rest leaves under 0.005.
constexpr float kModeSwitchSettledTolerance = 0.05f;

constexpr std::array<const char*, duskaudio::kMultiCompModes> kModeSwitchModeNames{{
    "OPTO", "FET BLACK", "VCA", "BUS", "FET BLUE", "Studio VCA", "Digital", "Multiband"}};

const char* oversamplingSettingName(int oversampling)
{
    return oversampling == kOversampling4xSetting ? "4x" : oversampling == kOversampling2xSetting ? "2x" : "off";
}

// An Eulerian circuit through every ordered pair of distinct modes: the complete directed graph on the modes has
// every in-degree equal to its out-degree, so one exists (Hierholzer). 57 modes from OPTO back to OPTO, each of the
// 56 switches once.
std::vector<duskaudio::MultiCompMode> everyModeSwitchChain()
{
    constexpr int modes = duskaudio::kMultiCompModes;
    std::array<int, modes> nextTarget{};
    std::vector<int> stack{0}, circuit;
    while (!stack.empty())
    {
        const int from = stack.back();
        int& target = nextTarget[static_cast<size_t>(from)];
        if (target == from) ++target;
        if (target < modes)
            stack.push_back(target++);
        else
        {
            circuit.push_back(from);
            stack.pop_back();
        }
    }
    std::reverse(circuit.begin(), circuit.end());
    std::vector<duskaudio::MultiCompMode> chain;
    for (const int mode : circuit) chain.push_back(static_cast<duskaudio::MultiCompMode>(mode));
    return chain;
}

// A switch test's segment: 30 ms, odd so a request never falls on a block boundary of a chain. Long enough for
// every entered mode to settle in its second half (BUS, entered from rest, runs above its steady level for about
// 10 ms).
int switchTestSegment(double sampleRate)
{
    return static_cast<int>(sampleRate * 0.030) | 1;
}

// Whether the output went quiet after a request: some 32-sample window in [from, to) peaks under 1e-3. A ducked
// switch's 128-sample mute holds the wet path at 0 (Mix at 100 %: the output, but for Analog Noise at 1e-4), and a
// dry path it fades at 0 for as long; padded, the wet path's silence reaches the output its padding later, so at Mix
// 50 % the two overlap by the mute less the padding (55 samples out of Multiband at 48 kHz). The 1 kHz tones the
// switch tests play stay under 1e-3 for at most 2 samples around each zero crossing at 48 kHz (4 at 96 kHz).
bool wentQuietBetween(const std::vector<float>& x, int from, int to)
{
    for (int n = from; n + 32 <= to; n += 4)
        if (peakBetween(x, n, n + 32) < 1.0e-3f) return true;
    return false;
}

// Every mode switch is ducked (owner ruling 2026-11-05; until then only the switches that changed the anti-alias
// oversampler's factor or brought Opto's output stage in or out, ruling 2026-10-21). An instant switch started the
// entered mode from rest under the audio, restarted VCA's anti-alias filters (1.4 ms of near-silence) and, into or
// out of Multiband, moved the wet padding by the anti-alias latency (67 samples replayed or skipped). Every one of
// the 56 ordered switches between the eight modes, at 48 kHz with Oversampling off, 2x and 4x and at 96 kHz 2x,
// host blocks of 32 and 256: the output goes quiet after the request (ducked), steps at most kModeSwitchClickBound
// times the larger of the two modes' own largest steps (BUS entered from rest runs up to 14 dB above its steady
// level for about 10 ms, so each mode's own render from rest is its measure, not its steady slope alone), and
// completes into the entered mode's own render.
void testEveryModeSwitchIsDucked()
{
    using duskaudio::MultiCompMode;
    const std::vector<MultiCompMode> chain = everyModeSwitchChain();
    std::array<std::array<int, duskaudio::kMultiCompModes>, duskaudio::kMultiCompModes> covered{};
    for (size_t k = 1; k < chain.size(); ++k)
        ++covered[static_cast<size_t>(chain[k - 1])][static_cast<size_t>(chain[k])];
    bool everyPairOnce = chain.size() == 57;
    for (int from = 0; from < duskaudio::kMultiCompModes; ++from)
        for (int to = 0; to < duskaudio::kMultiCompModes; ++to)
            everyPairOnce = everyPairOnce
                && covered[static_cast<size_t>(from)][static_cast<size_t>(to)] == (from == to ? 0 : 1);
    require(everyPairOnce, "the switch chain takes every ordered pair of modes exactly once");

    struct Config { double sampleRate; int oversampling; };
    const Config configs[] = {{48000.0, kOversamplingOffSetting}, {48000.0, kOversampling2xSetting},
                              {48000.0, kOversampling4xSetting}, {96000.0, kOversampling2xSetting}};
    float worstClick = 0.0f, worstSettled = 0.0f;
    int switches = 0, unducked = 0;
    for (const Config& config : configs)
    {
        const int segment = switchTestSegment(config.sampleRate);
        const int total = segment * static_cast<int>(chain.size());
        const std::vector<float> input = modeSwitchTone(config.sampleRate, total);
        std::array<std::vector<float>, duskaudio::kMultiCompModes> alone;
        std::array<float, duskaudio::kMultiCompModes> ownStep{};
        for (int mode = 0; mode < duskaudio::kMultiCompModes; ++mode)
        {
            alone[static_cast<size_t>(mode)] = renderParameterRequests(
                config.sampleRate, config.oversampling, 256, static_cast<MultiCompMode>(mode), {}, input);
            ownStep[static_cast<size_t>(mode)] = largestStepBetween(alone[static_cast<size_t>(mode)], 1, total);
        }
        // The duck's switch count as each switch is requested, and at the end (MultiCompDSPTestAccess).
        std::vector<unsigned> duckedAt(chain.size() + 1, 0);
        std::vector<ParameterRequest> requests;
        for (size_t k = 1; k < chain.size(); ++k)
        {
            const int mode = static_cast<int>(chain[k]);
            requests.push_back({static_cast<int>(k) * segment, [mode, k, &duckedAt](MultiCompDSP& dsp) {
                duckedAt[k] = duskaudio::MultiCompDSPTestAccess::duckedSwitches(dsp);
                dsp.setMode(mode);
            }});
        }
        requests.push_back({total - 1, [&duckedAt](MultiCompDSP& dsp) {
            duckedAt.back() = duskaudio::MultiCompDSPTestAccess::duckedSwitches(dsp);
        }});
        for (const int block : {32, 256})
        {
            const std::vector<float> out = renderParameterRequests(config.sampleRate, config.oversampling, block,
                                                                   chain.front(), requests, input);
            float chainClick = 0.0f, chainSettled = 0.0f;
            size_t worstSwitch = 1;
            for (size_t k = 1; k < chain.size(); ++k)
            {
                const size_t from = static_cast<size_t>(chain[k - 1]), to = static_cast<size_t>(chain[k]);
                const int request = static_cast<int>(k) * segment;
                const float click = largestStepBetween(out, request, request + segment)
                    / std::max(ownStep[from], ownStep[to]);
                if (click > chainClick)
                {
                    chainClick = click;
                    worstSwitch = k;
                }
                chainSettled = std::max(chainSettled, largestDifferenceBetween(
                    out, alone[to], request + segment / 2, request + segment));
                // Through the duck: the output goes quiet, and the duck made exactly this one switch.
                const unsigned duckedThen = k + 1 < chain.size() ? duckedAt[k + 1] : duckedAt.back();
                const bool switchedByDuck = duckedThen - duckedAt[k] == 1;
                if (!wentQuietBetween(out, request, request + segment / 2) || !switchedByDuck)
                {
                    ++unducked;
                    std::printf("mode-switch duck: %3.0f kHz %-3s block %3d, %s>%s %s\n",
                                config.sampleRate / 1000.0, oversamplingSettingName(config.oversampling), block,
                                kModeSwitchModeNames[from], kModeSwitchModeNames[to],
                                switchedByDuck ? "did not go quiet" : "was not switched by the duck");
                }
                ++switches;
            }
            std::printf("mode-switch duck: %3.0f kHz %-3s block %3d, all 56 switches: click worst %.2fx (%s>%s), "
                        "settled %.1e\n", config.sampleRate / 1000.0, oversamplingSettingName(config.oversampling),
                        block, chainClick, kModeSwitchModeNames[static_cast<size_t>(chain[worstSwitch - 1])],
                        kModeSwitchModeNames[static_cast<size_t>(chain[worstSwitch])], chainSettled);
            worstClick = std::max(worstClick, chainClick);
            worstSettled = std::max(worstSettled, chainSettled);
        }
    }
    require(unducked == 0, "every mode switch is ducked");
    require(worstClick < kModeSwitchClickBound, "no mode switch clicks");
    require(worstSettled < kModeSwitchSettledTolerance, "every mode switch completes into the entered mode");
    std::printf("mode-switch duck: %d switches between every ordered pair of modes ducked, worst step %.2fx, "
                "settled within %.1e\n", switches, worstClick, worstSettled);

    // Every switch between a mode at the host-rate side (Opto and FET at 96 / 192 kHz, Studio VCA always) and one that
    // runs the setting (VCA, Digital), both ways, at 96 and 192 kHz and both settings: one chain, so each request
    // leaves a steady mode that was itself entered through a duck. At 44.1 and 48 kHz, where Opto and FET run the 2x
    // setting's rate, Studio VCA's switches to and from every other mode change the factor: a chain through it. BUS
    // is left out here (entered from rest it runs up to 14 dB above its steady level for about 10 ms, a level
    // transient that the steady slope below does not measure; the all-pairs check above measures it against its
    // own render from rest). Multiband never runs the anti-alias path. Each switch's click must stay under
    // kModeSwitchClickBound.
    const std::vector<MultiCompMode> factorChain{
        MultiCompMode::Opto, MultiCompMode::VCA, MultiCompMode::FET, MultiCompMode::Digital,
        MultiCompMode::StudioVCA, MultiCompMode::VCA, MultiCompMode::Opto, MultiCompMode::Digital,
        MultiCompMode::FET, MultiCompMode::VCA, MultiCompMode::StudioVCA, MultiCompMode::Digital,
        MultiCompMode::Opto};
    const std::vector<MultiCompMode> hostRateChain{
        MultiCompMode::StudioVCA, MultiCompMode::VCA, MultiCompMode::StudioVCA, MultiCompMode::FET,
        MultiCompMode::StudioVCA, MultiCompMode::Digital, MultiCompMode::StudioVCA, MultiCompMode::Opto,
        MultiCompMode::StudioVCA};
    struct ChangeChain { double sampleRate; const std::vector<MultiCompMode>* modes; };
    const ChangeChain changeChains[] = {{96000.0, &factorChain}, {192000.0, &factorChain},
                                        {44100.0, &hostRateChain}, {48000.0, &hostRateChain}};
    float factorClick = 0.0f, changeSettled = 0.0f;
    int changeSwitches = 0;
    for (const ChangeChain& changeChain : changeChains)
        for (const int oversampling : {kOversampling2xSetting, kOversampling4xSetting})
        {
            const double sampleRate = changeChain.sampleRate;
            const std::vector<MultiCompMode>& modes = *changeChain.modes;
            std::array<std::vector<float>, duskaudio::kMultiCompModes> alone;
            std::array<float, duskaudio::kMultiCompModes> steadySlope{};
            for (const MultiCompMode mode : {MultiCompMode::Opto, MultiCompMode::FET, MultiCompMode::VCA,
                                             MultiCompMode::StudioVCA, MultiCompMode::Digital})
            {
                std::vector<float>& own = alone[static_cast<size_t>(mode)];
                own = renderModeSwitchSequence(sampleRate, oversampling, 256,
                                               std::vector<MultiCompMode>(modes.size(), mode));
                steadySlope[static_cast<size_t>(mode)] = largestStepBetween(own, kModeSwitchSegment,
                                                                            static_cast<int>(own.size()));
            }
            for (const int block : {32, 256})
            {
                const std::vector<float> out = renderModeSwitchSequence(sampleRate, oversampling, block, modes);
                float chainWorst = 0.0f, chainLeast = std::numeric_limits<float>::max(), chainSettled = 0.0f;
                size_t worstSwitch = 1;
                for (size_t k = 1; k < modes.size(); ++k)
                {
                    const size_t from = static_cast<size_t>(modes[k - 1]);
                    const size_t to = static_cast<size_t>(modes[k]);
                    const int request = static_cast<int>(k) * kModeSwitchSegment;
                    const float click = largestStepBetween(out, request, request + kModeSwitchSegment)
                        / std::max(steadySlope[from], steadySlope[to]);
                    if (click > chainWorst)
                    {
                        chainWorst = click;
                        worstSwitch = k;
                    }
                    chainLeast = std::min(chainLeast, click);
                    chainSettled = std::max(chainSettled, largestDifferenceBetween(
                        out, alone[to], request + kModeSwitchSegment / 2, request + kModeSwitchSegment));
                    ++changeSwitches;
                }
                std::printf("mode-switch duck: %3.0f kHz %-3s block %3d, factor changes: click worst %.2fx (%s>%s) "
                            "least %.2fx, settled %.1e\n",
                            sampleRate / 1000.0, oversamplingSettingName(oversampling), block, chainWorst,
                            kModeSwitchModeNames[static_cast<size_t>(modes[worstSwitch - 1])],
                            kModeSwitchModeNames[static_cast<size_t>(modes[worstSwitch])], chainLeast, chainSettled);
                factorClick = std::max(factorClick, chainWorst);
                changeSettled = std::max(changeSettled, chainSettled);
            }
        }
    require(changeSettled < kModeSwitchSettledTolerance,
            "a mode switch that changes the anti-alias factor completes into the entered mode");
    require(factorClick < kModeSwitchClickBound, "a mode switch that changes the anti-alias factor does not click");
    std::printf("mode-switch duck: %d switches that change the anti-alias factor (to 192 kHz) step at most %.2fx the "
                "steady slope\n", changeSwitches, factorClick);
}

// The duck's state at two awkward moments, 2x setting, each request starting a host block of up to 256 samples:
// A. A recovery reset inside the fade-out (96 kHz). FET BLUE faults (MultiCompDSPTestAccess::faultFetBlue) as the
//    1 ms fade-out of a switch to Opto starts, so its output turns NaN inside it: the recovery silences that part and
//    resets the duck. (Until 2026-10-27 a 1000-peak burst through Studio FET at +20 dB Input overflowed there; no
//    sub-ceiling input overflows a mode now.) A mute armed after the part regardless counted down at full gain, and
//    a Digital request inside it switched at full gain, 14x the steady slope here. The part must leave the duck as
//    reset() left it, so the Digital request 104 samples later is ducked like any other.
// B. A factor-changing request 120 samples into the 128-sample mute of another (Opto to Digital and back, and the
//    reverse, at 96 and 192 kHz). It switches at once, at silence, and must re-arm the mute for its own
//    realignment: left to the first switch's last 8 samples of mute it stepped 7.7x to 14x the steady slope.
void testModeSwitchDuckRearmsAndSurvivesRecovery()
{
    using duskaudio::MultiCompMode;
    const auto ownRender = [](double sampleRate, MultiCompMode mode) {
        return renderModeSwitchSequence(sampleRate, kOversampling2xSetting, 256, std::vector<MultiCompMode>(3, mode));
    };
    const auto steadySlope = [](const std::vector<float>& own) {
        return largestStepBetween(own, kModeSwitchSegment, static_cast<int>(own.size()));
    };
    // Opto and Digital alone at each rate; three segments outlast every render below.
    const std::array<double, 2> rates{{96000.0, 192000.0}};
    std::array<std::vector<float>, 2> opto, digital;
    for (size_t r = 0; r < rates.size(); ++r)
    {
        opto[r] = ownRender(rates[r], MultiCompMode::Opto);
        digital[r] = ownRender(rates[r], MultiCompMode::Digital);
    }

    constexpr int kFadeAt96k = 96;
    const int optoAt = kModeSwitchSegment;
    const int digitalAt = optoAt + kFadeAt96k + 104;
    const int faultTotal = digitalAt + kModeSwitchSegment;
    const std::vector<float> fault = renderModeRequests(
        rates[0], kOversampling2xSetting, 256,
        {{0, MultiCompMode::FetBlue}, {optoAt, MultiCompMode::Opto}, {digitalAt, MultiCompMode::Digital}},
        modeSwitchTone(rates[0], faultTotal), -20.0f, ModeRenderHost::Core, ModeRenderPath::Wet,
        [optoAt](MultiCompDSP& dsp, int position) {
            if (position == optoAt) duskaudio::MultiCompDSPTestAccess::faultFetBlue(dsp);
        });
    const float faultPartPeak = peakBetween(fault, optoAt, optoAt + kFadeAt96k);
    const float faultClick = largestStepBetween(fault, digitalAt, faultTotal)
        / std::max(steadySlope(opto[0]), steadySlope(digital[0]));
    const float faultSettled = largestDifferenceBetween(fault, digital[0], digitalAt + kModeSwitchSegment / 2,
                                                        faultTotal);
    std::printf("mode-switch duck:  96 kHz 2x, recovery inside the fade-out to OPTO: fade-out peak %.3g; Digital "
                "requested after it: click %.2fx, settled %.1e\n", faultPartPeak, faultClick, faultSettled);

    float muteClick = 0.0f, muteSettled = 0.0f;
    for (size_t r = 0; r < rates.size(); ++r)
    {
        const int backAt = kModeSwitchSegment + static_cast<int>(std::lround(rates[r] * 0.001)) + 120;
        const int total = backAt + kModeSwitchSegment;
        const float slope = std::max(steadySlope(opto[r]), steadySlope(digital[r]));
        for (const bool fromOpto : {true, false})
        {
            const MultiCompMode first = fromOpto ? MultiCompMode::Opto : MultiCompMode::Digital;
            const MultiCompMode second = fromOpto ? MultiCompMode::Digital : MultiCompMode::Opto;
            const std::vector<float> out = renderModeRequests(
                rates[r], kOversampling2xSetting, 256, {{0, first}, {kModeSwitchSegment, second}, {backAt, first}},
                modeSwitchTone(rates[r], total));
            const float click = largestStepBetween(out, backAt, total) / slope;
            const float settled = largestDifferenceBetween(out, fromOpto ? opto[r] : digital[r],
                                                           backAt + kModeSwitchSegment / 2, total);
            std::printf("mode-switch duck: %3.0f kHz 2x, %s>%s, back 120 samples into its mute: click %.2fx, "
                        "settled %.1e\n", rates[r] / 1000.0, fromOpto ? "OPTO" : "Digital",
                        fromOpto ? "Digital" : "OPTO", click, settled);
            muteClick = std::max(muteClick, click);
            muteSettled = std::max(muteSettled, settled);
        }
    }
    require(faultPartPeak == 0.0f,
            "FET BLUE faults inside the fade-out, so the recovery resets the duck there");
    require(std::max(faultSettled, muteSettled) < kModeSwitchSettledTolerance,
            "a switch requested after a recovered fade-out or inside a mute completes into the entered mode");
    require(faultClick < kModeSwitchClickBound,
            "a factor-changing request after a recovery inside the fade-out does not click");
    require(muteClick < kModeSwitchClickBound, "a factor-changing request inside the mute of another does not click");
    std::printf("mode-switch duck: a request after a recovered fade-out steps %.2fx, one inside a mute at most %.2fx "
                "the steady slope\n", faultClick, muteClick);
}

// MultiCompPlugin holds every mode's output at the deepest mode's latency (setHostLatencyPadding), so the host hears
// one latency in every mode. Of the anti-alias modes only Opto's base latency differs (its output stage: 6 samples
// at 44.1 / 48 kHz, 12 at 88.2 / 96 kHz, 24 at 176.4 / 192 kHz), so every switch to or from Opto is ducked and
// changes the padding too, and the output the host plays must not click either. Every such switch, both ways (VCA,
// Studio VCA, Digital and FET), at 44.1, 48, 88.2, 96, 176.4 and 192 kHz and both settings, with 32- and 512-sample
// host blocks on a fixed grid (every request mid-block), against each mode's own padded render: padded renders all
// play at the host latency, so they line up sample for sample. (Instant VCA / FET <-> Opto switches stepped 6.6-7x
// the steady slope at 44.1 / 48 kHz and 12-29x at 88.2-176.4 kHz before 2026-10-26.) Padding each host
// block with the padding of the mode it ended in (the plugin's own pad before the DSP took it over) moved a ducked
// switch's fade-out by the padding change: up to 22x the steady slope.
void testModeSwitchDuckPaddedToHostLatency()
{
    using duskaudio::MultiCompMode;
    const std::vector<MultiCompMode> chain{
        MultiCompMode::Opto, MultiCompMode::VCA, MultiCompMode::Opto, MultiCompMode::StudioVCA,
        MultiCompMode::Opto, MultiCompMode::Digital, MultiCompMode::Opto, MultiCompMode::FET, MultiCompMode::Opto};
    // The padding is in effect only if Opto's padded render lines up with its partners': unpadded they stand 0.377
    // or more apart (Opto's extra latency is 45 degrees of the tone), padded they differ by their voicing alone.
    float alignment = 0.0f, worstClick = 0.0f, worstSettled = 0.0f;
    int switches = 0;
    for (const double sampleRate : {44100.0, 48000.0, 88200.0, 96000.0, 176400.0, 192000.0})
        for (const int oversampling : {kOversampling2xSetting, kOversampling4xSetting})
        {
            std::array<std::vector<float>, duskaudio::kMultiCompModes> padded;
            std::array<float, duskaudio::kMultiCompModes> steadySlope{};
            for (const MultiCompMode mode : {MultiCompMode::Opto, MultiCompMode::VCA, MultiCompMode::StudioVCA,
                                             MultiCompMode::Digital, MultiCompMode::FET})
            {
                std::vector<float>& own = padded[static_cast<size_t>(mode)];
                own = renderModeSwitchSequence(sampleRate, oversampling, 256,
                                               std::vector<MultiCompMode>(chain.size(), mode), ModeRenderHost::Plugin);
                steadySlope[static_cast<size_t>(mode)] = largestStepBetween(own, kModeSwitchSegment,
                                                                            static_cast<int>(own.size()));
            }
            const std::vector<float>& opto = padded[static_cast<size_t>(MultiCompMode::Opto)];
            // FET's own voicing stands 0.45 apart from Opto's at this level, so it takes part in the switch checks
            // below but not in this alignment check, which needs partners near Opto's level.
            for (const MultiCompMode partner : {MultiCompMode::VCA, MultiCompMode::StudioVCA, MultiCompMode::Digital})
                alignment = std::max(alignment, largestDifferenceBetween(opto, padded[static_cast<size_t>(partner)],
                                                                         kModeSwitchSegment,
                                                                         static_cast<int>(opto.size())));
            for (const int block : {32, 512})
            {
                const std::vector<float> out = renderModeSwitchSequence(sampleRate, oversampling, block, chain,
                                                                        ModeRenderHost::Plugin);
                float chainWorst = 0.0f, chainSettled = 0.0f;
                size_t worstSwitch = 1;
                for (size_t k = 1; k < chain.size(); ++k)
                {
                    const size_t from = static_cast<size_t>(chain[k - 1]);
                    const size_t to = static_cast<size_t>(chain[k]);
                    const int request = static_cast<int>(k) * kModeSwitchSegment;
                    const float click = largestStepBetween(out, request, request + kModeSwitchSegment)
                        / std::max(steadySlope[from], steadySlope[to]);
                    if (click > chainWorst)
                    {
                        chainWorst = click;
                        worstSwitch = k;
                    }
                    chainSettled = std::max(chainSettled, largestDifferenceBetween(
                        out, padded[to], request + kModeSwitchSegment / 2, request + kModeSwitchSegment));
                    ++switches;
                }
                std::printf("mode-switch duck: %5.1f kHz %-3s block %3d, padded to the host latency: click worst "
                            "%.2fx (%s>%s), settled %.1e\n",
                            sampleRate / 1000.0, oversamplingSettingName(oversampling), block, chainWorst,
                            kModeSwitchModeNames[static_cast<size_t>(chain[worstSwitch - 1])],
                            kModeSwitchModeNames[static_cast<size_t>(chain[worstSwitch])], chainSettled);
                worstClick = std::max(worstClick, chainWorst);
                worstSettled = std::max(worstSettled, chainSettled);
            }
        }
    std::printf("mode-switch duck: padded, Opto and its partners' own renders differ by at most %.4f\n", alignment);
    require(alignment < kModeSwitchSettledTolerance,
            "padded, Opto plays at the host latency of the modes it switches with");
    require(worstSettled < kModeSwitchSettledTolerance,
            "a padded switch to or from Opto completes into the entered mode's padded render");
    require(worstClick < kModeSwitchClickBound, "a padded switch to or from Opto does not click");
    std::printf("mode-switch duck: %d padded switches to or from Opto step at most %.2fx the steady slope\n",
                switches, worstClick);
}

// With host latency padding only the wet path is padded, before Mix; the dry, bypass and listen paths are delayed
// straight to the host latency, which every mode shares, so a mode switch never moves them. Padding the whole
// output instead (the plugin's own pad, then the DSP's per part) let those paths take the new mode's delay at a
// switch while the pad still held samples written under the old one, so the switch replayed or skipped samples at
// full level on them (48 kHz bypassed VCA>Multiband replayed 67). Padded, through mode switches requested mid-block
// (instant at 48 kHz across every base-latency change: Opto 73, VCA, FET and Studio VCA 67, Multiband 0; ducked at
// 96 and 192 kHz), a settled bypass and Mix 0 must output exactly the input delayed by the host latency, and Listen
// must play exactly what Opto alone plays: the sidechain after its EQ, delayed by the host latency (the EQ's 0 dB
// shelves are an identity only to float rounding). Mix 0 leaves out Digital, which mixes inside its anti-alias
// path, and Multiband, whose dry is its crossover's phase-matched sum; Listen leaves out VCA, whose sidechain
// response is its own. Lookaheads stay at 0: a lookahead change moves the host latency itself.
void testModeSwitchKeepsDryPathsAtHostLatency()
{
    using duskaudio::MultiCompMode;
    constexpr std::array<const char*, 4> kPathNames{{"wet", "Mix 0", "settled bypass", "Listen"}};
    const std::vector<MultiCompMode> instantBypass{
        MultiCompMode::Opto, MultiCompMode::VCA, MultiCompMode::Multiband, MultiCompMode::Opto,
        MultiCompMode::Multiband, MultiCompMode::VCA, MultiCompMode::Opto};
    const std::vector<MultiCompMode> duckedBypass{
        MultiCompMode::Opto, MultiCompMode::VCA, MultiCompMode::Opto, MultiCompMode::Digital, MultiCompMode::Opto};
    const std::vector<MultiCompMode> dryChain{
        MultiCompMode::Opto, MultiCompMode::VCA, MultiCompMode::Opto, MultiCompMode::StudioVCA, MultiCompMode::Opto};
    const std::vector<MultiCompMode> instantListen{
        MultiCompMode::Opto, MultiCompMode::FET, MultiCompMode::Multiband, MultiCompMode::Opto,
        MultiCompMode::Multiband, MultiCompMode::FET, MultiCompMode::Opto};
    const std::vector<MultiCompMode> duckedListen{
        MultiCompMode::Opto, MultiCompMode::Digital, MultiCompMode::Opto, MultiCompMode::StudioVCA,
        MultiCompMode::Opto};
    std::array<int, 4> samplesOff{};   // per ModeRenderPath
    for (const double sampleRate : {48000.0, 96000.0, 192000.0})
    {
        const bool ducked = sampleRate > 50000.0;
        MultiCompDSP latencyProbe;   // every padded mode reports this latency
        latencyProbe.setHostLatencyPadding(true);
        latencyProbe.setOversampling(kOversampling2xSetting);
        latencyProbe.prepare(sampleRate, 256);
        const int hostLatency = latencyProbe.getHostLatencySamples();
        // Bypass has settled by 30 ms; the check starts at 50 ms, a segment before the first switch.
        const int start = static_cast<int>(std::lround(sampleRate * 0.05));
        for (const ModeRenderPath path : {ModeRenderPath::Bypass, ModeRenderPath::Dry, ModeRenderPath::Listen})
        {
            const std::vector<MultiCompMode>& modes = path == ModeRenderPath::Bypass
                ? (ducked ? duckedBypass : instantBypass)
                : path == ModeRenderPath::Dry ? dryChain : (ducked ? duckedListen : instantListen);
            const int total = start + kModeSwitchSegment * static_cast<int>(modes.size());
            std::vector<ModeRequest> requests{{0, modes.front()}};
            std::string chainName = kModeSwitchModeNames[static_cast<size_t>(modes.front())];
            for (size_t k = 1; k < modes.size(); ++k)
            {
                requests.push_back({start + static_cast<int>(k) * kModeSwitchSegment, modes[k]});
                chainName = chainName + ">" + kModeSwitchModeNames[static_cast<size_t>(modes[k])];
            }
            const std::vector<float> input = modeSwitchTone(sampleRate, total);
            std::vector<float> expected(input.size(), 0.0f);
            if (path == ModeRenderPath::Listen)
                expected = renderModeRequests(sampleRate, kOversampling2xSetting, 256, {{0, MultiCompMode::Opto}},
                                              input, -20.0f, ModeRenderHost::Plugin, ModeRenderPath::Listen);
            else
                std::copy(input.begin(), input.end() - hostLatency, expected.begin() + hostLatency);
            for (const int block : {32, 256})
            {
                const std::vector<float> out = renderModeRequests(sampleRate, kOversampling2xSetting, block,
                                                                  requests, input, -20.0f, ModeRenderHost::Plugin,
                                                                  path);
                int off = 0;
                float worst = 0.0f;
                for (int n = start; n < total; ++n)
                {
                    if (out[static_cast<size_t>(n)] != expected[static_cast<size_t>(n)]) ++off;
                    worst = std::max(worst, std::abs(out[static_cast<size_t>(n)] - expected[static_cast<size_t>(n)]));
                }
                std::printf("mode-switch duck: %3.0f kHz block %3d, padded %s through %s: %d samples off the "
                            "host latency (%d), worst %.3g\n", sampleRate / 1000.0, block,
                            kPathNames[static_cast<size_t>(path)], chainName.c_str(), off, hostLatency,
                            static_cast<double>(worst));
                samplesOff[static_cast<size_t>(path)] += off;
            }
        }
    }
    require(samplesOff[static_cast<size_t>(ModeRenderPath::Bypass)] == 0,
            "padded, a settled bypass is the input delayed by the host latency through every mode switch");
    require(samplesOff[static_cast<size_t>(ModeRenderPath::Dry)] == 0,
            "padded, Mix 0 is the input delayed by the host latency through every mode switch");
    require(samplesOff[static_cast<size_t>(ModeRenderPath::Listen)] == 0,
            "padded, Listen plays the sidechain delayed by the host latency through every mode switch");
    std::puts("mode-switch duck: padded, settled bypass, Mix 0 and Listen hold the host latency through every switch");
}

// An Oversampling change during playback changes the anti-alias oversampler's factor, or in Opto whether its output
// stage oversamples, for every mode that runs the setting. Instant, the anti-alias path's compensation ring replayed
// or skipped the difference in latency and the restarted stages played from rest: a click on every change and every
// automation step. It is ducked like a mode switch (owner ruling 2026-11-05). Every mode, every ordered pair of
// settings, at 48 and 96 kHz, host blocks of 32 and 256: no step over kModeSwitchClickBound times the larger of the
// two settings' own largest steps, and each change completes into the entered setting's own render. A change whose
// two settings' own renders differ (the anti-alias factor or Opto's output stage moves) must go quiet and be switched
// by the duck exactly once, and one whose renders are identical must stay instant: a smooth hand-over that never
// reached silence passed the click and settling checks. Studio VCA (host rate at every setting) and Multiband (no
// oversampler) change nothing, so their renders must be the unchanged ones, bit for bit: nothing is ducked that need
// not be.
void testOversamplingChangeIsDucked()
{
    using duskaudio::MultiCompMode;
    // 2x, off, 4x, 2x, 4x, off, 2x: each of the six ordered pairs of settings once.
    const std::array<int, 7> settings{{kOversampling2xSetting, kOversamplingOffSetting, kOversampling4xSetting,
                                       kOversampling2xSetting, kOversampling4xSetting, kOversamplingOffSetting,
                                       kOversampling2xSetting}};
    float worstClick = 0.0f, worstSettled = 0.0f;
    int changes = 0, unchangedRendersOff = 0, wronglyDucked = 0, pathChanges = 0;
    for (const double sampleRate : {48000.0, 96000.0})
    {
        const int segment = switchTestSegment(sampleRate);
        const int total = segment * static_cast<int>(settings.size());
        const std::vector<float> input = modeSwitchTone(sampleRate, total);
        // The duck's switch count as each change is requested, and before each block: the last is the count at the
        // render's last block, long after its last duck (MultiCompDSPTestAccess).
        std::array<unsigned, std::tuple_size<decltype(settings)>::value + 1> duckedAt{};
        std::vector<ParameterRequest> requests;
        for (size_t k = 1; k < settings.size(); ++k)
        {
            const int setting = settings[k];
            requests.push_back({static_cast<int>(k) * segment, [setting, k, &duckedAt](MultiCompDSP& dsp) {
                duckedAt[k] = duskaudio::MultiCompDSPTestAccess::duckedSwitches(dsp);
                dsp.setOversampling(setting);
            }});
        }
        const std::function<void(MultiCompDSP&, int)> countAtLastBlock = [&duckedAt](MultiCompDSP& dsp, int) {
            duckedAt.back() = duskaudio::MultiCompDSPTestAccess::duckedSwitches(dsp);
        };
        for (int modeIndex = 0; modeIndex < duskaudio::kMultiCompModes; ++modeIndex)
        {
            const auto mode = static_cast<MultiCompMode>(modeIndex);
            const bool settingChangesNothing = mode == MultiCompMode::StudioVCA || mode == MultiCompMode::Multiband;
            std::array<std::vector<float>, 3> alone;
            std::array<float, 3> ownStep{};
            for (int setting = 0; setting < 3 && !settingChangesNothing; ++setting)
            {
                alone[static_cast<size_t>(setting)] = renderParameterRequests(sampleRate, setting, 256, mode, {}, input);
                ownStep[static_cast<size_t>(setting)] = largestStepBetween(alone[static_cast<size_t>(setting)], 1, total);
            }
            for (const int block : {32, 256})
            {
                const std::vector<float> out = renderParameterRequests(sampleRate, settings.front(), block, mode,
                                                                       requests, input, -20.0f, ModeRenderHost::Core,
                                                                       ModeRenderPath::Wet, countAtLastBlock);
                if (settingChangesNothing)
                {
                    const std::vector<float> unchanged = renderParameterRequests(sampleRate, settings.front(), block,
                                                                                 mode, {}, input);
                    if (out != unchanged) ++unchangedRendersOff;
                    std::printf("oversampling change: %3.0f kHz block %3d %-10s %s the render without the changes\n",
                                sampleRate / 1000.0, block, kModeSwitchModeNames[static_cast<size_t>(modeIndex)],
                                out == unchanged ? "is" : "is NOT");
                    continue;
                }
                float modeClick = 0.0f, modeSettled = 0.0f;
                for (size_t k = 1; k < settings.size(); ++k)
                {
                    const size_t from = static_cast<size_t>(settings[k - 1]), to = static_cast<size_t>(settings[k]);
                    const int request = static_cast<int>(k) * segment;
                    modeClick = std::max(modeClick, largestStepBetween(out, request, request + segment)
                        / std::max(ownStep[from], ownStep[to]));
                    modeSettled = std::max(modeSettled, largestDifferenceBetween(
                        out, alone[to], request + segment / 2, request + segment));
                    ++changes;
                    // Through the duck where the change moves the path: quiet, and exactly this one switch made.
                    const bool changesPath = alone[from] != alone[to];
                    const bool quiet = wentQuietBetween(out, request, request + segment / 2);
                    const unsigned made = duckedAt[k + 1] - duckedAt[k];
                    if (changesPath ? !quiet || made != 1 : quiet || made != 0)
                    {
                        ++wronglyDucked;
                        std::printf("oversampling change: %3.0f kHz block %3d %-10s %s>%s %s: %s, %u duck switches\n",
                                    sampleRate / 1000.0, block, kModeSwitchModeNames[static_cast<size_t>(modeIndex)],
                                    oversamplingSettingName(settings[k - 1]), oversamplingSettingName(settings[k]),
                                    changesPath ? "moves the path" : "changes nothing",
                                    quiet ? "went quiet" : "never went quiet", made);
                    }
                    if (changesPath) ++pathChanges;
                }
                std::printf("oversampling change: %3.0f kHz block %3d %-10s all six changes: click worst %.2fx, "
                            "settled %.1e\n", sampleRate / 1000.0, block,
                            kModeSwitchModeNames[static_cast<size_t>(modeIndex)], modeClick, modeSettled);
                worstClick = std::max(worstClick, modeClick);
                worstSettled = std::max(worstSettled, modeSettled);
            }
        }
    }
    require(unchangedRendersOff == 0,
            "an Oversampling change leaves Studio VCA and Multiband bit for bit as they were");
    require(worstClick < kModeSwitchClickBound, "an Oversampling change does not click");
    require(worstSettled < kModeSwitchSettledTolerance, "an Oversampling change completes into the entered setting");
    require(pathChanges > 0 && wronglyDucked == 0,
            "an Oversampling change that moves the path is ducked to silence once, and one that changes nothing is not");
    std::printf("oversampling change: %d changes step at most %.2fx, settled within %.1e\n", changes, worstClick,
                worstSettled);
    std::printf("oversampling change: %d changes move the path, each ducked to silence once; the rest instant\n",
                pathChanges);
}

// FET BLACK's All buttons run laws of their own, and on the Measured curve an arm of their own, so a Ratio change into
// or out of All, or All's Curve, swapped a running state for another under the audio: a jump (alpha 3 known issue). It
// is ducked like a mode switch, and the entered one starts from rest (owner ruling 2026-11-05). At 48 and 96 kHz, 2x,
// blocks 32 and 256, a tone into gain reduction (Input +10 dB) through 4:1 > All > 8:1 > All > 20:1 > 12:1 > All > All
// Measured > All > 4:1 > 4:1 Measured: every change into or out of All, or of its Curve, goes quiet and steps at most
// kModeSwitchClickBound times the larger of the two positions' own largest steps; 20:1 > 12:1 and the Curve at 4:1,
// which plays no part there, stay instant (they never go quiet); each change completes into the entered position's own
// render.
void testFetAllButtonsSwitchIsDucked()
{
    using duskaudio::MultiCompMode;
    static constexpr int kAll = 4, kAllMeasured = 5, kFourToOneMeasured = 6;   // the positions past the Ratio's own
    constexpr float kFetInputDb = 10.0f;
    const std::array<int, 11> positions{{0, kAll, 1, kAll, 3, 2, kAll, kAllMeasured, kAll, 0, kFourToOneMeasured}};
    const auto armOf = [](int position) { return position == kAll || position == kAllMeasured ? position : 0; };
    const auto setPosition = [](int position) {
        return std::function<void(MultiCompDSP&)>([position](MultiCompDSP& dsp) {
            const bool measured = position >= kAllMeasured;
            const int ratio = position == kAllMeasured ? kAll : position == kFourToOneMeasured ? 0 : position;
            dsp.setParameter(MultiCompDSP::Parameter::FetRatio, static_cast<float>(ratio));
            dsp.setParameter(MultiCompDSP::Parameter::FetCurve, measured ? 1.0f : 0.0f);
        });
    };
    float worstClick = 0.0f, worstSettled = 0.0f;
    int allChanges = 0, unducked = 0, needlesslyDucked = 0;
    for (const double sampleRate : {48000.0, 96000.0})
    {
        const int segment = switchTestSegment(sampleRate);
        const int total = segment * static_cast<int>(positions.size());
        const std::vector<float> input = modeSwitchTone(sampleRate, total);
        std::array<std::vector<float>, 7> alone;
        std::array<float, 7> ownStep{};
        for (int position = 0; position < 7; ++position)
        {
            alone[static_cast<size_t>(position)] = renderParameterRequests(
                sampleRate, kOversampling2xSetting, 256, MultiCompMode::FET, {}, input, kFetInputDb,
                ModeRenderHost::Core, ModeRenderPath::Wet, {}, setPosition(position));
            ownStep[static_cast<size_t>(position)]
                = largestStepBetween(alone[static_cast<size_t>(position)], 1, total);
        }
        std::vector<ParameterRequest> requests;
        for (size_t k = 1; k < positions.size(); ++k)
            requests.push_back({static_cast<int>(k) * segment, setPosition(positions[k])});
        for (const int block : {32, 256})
        {
            const std::vector<float> out = renderParameterRequests(
                sampleRate, kOversampling2xSetting, block, MultiCompMode::FET, requests, input, kFetInputDb,
                ModeRenderHost::Core, ModeRenderPath::Wet, {}, setPosition(positions.front()));
            float chainClick = 0.0f, chainSettled = 0.0f;
            for (size_t k = 1; k < positions.size(); ++k)
            {
                const size_t from = static_cast<size_t>(positions[k - 1]), to = static_cast<size_t>(positions[k]);
                const int request = static_cast<int>(k) * segment;
                const bool changesArm = armOf(positions[k - 1]) != armOf(positions[k]);
                const bool quiet = wentQuietBetween(out, request, request + segment / 2);
                if (changesArm)
                {
                    ++allChanges;
                    if (!quiet) ++unducked;
                    chainClick = std::max(chainClick, largestStepBetween(out, request, request + segment)
                        / std::max(ownStep[from], ownStep[to]));
                }
                else if (quiet)
                    ++needlesslyDucked;
                const float settled = largestDifferenceBetween(out, alone[to], request + segment / 2,
                                                               request + segment);
                std::printf("FET All switch: %3.0f kHz block %3d position %zu>%zu: settled %.1e%s\n",
                            sampleRate / 1000.0, block, from, to, static_cast<double>(settled),
                            changesArm ? (quiet ? " (ducked)" : " (NOT ducked)") : (quiet ? " (ducked!)" : ""));
                chainSettled = std::max(chainSettled, settled);
            }
            std::printf("FET All switch: %3.0f kHz block %3d: changes into, out of or within All step at most %.2fx, "
                        "settled %.1e\n", sampleRate / 1000.0, block, chainClick, chainSettled);
            worstClick = std::max(worstClick, chainClick);
            worstSettled = std::max(worstSettled, chainSettled);
        }
    }
    require(unducked == 0, "a FET BLACK Ratio change into or out of All, or of All's Curve, is ducked");
    require(needlesslyDucked == 0, "a FET BLACK Ratio or Curve change between loop ratios stays instant");
    require(worstClick < kModeSwitchClickBound, "a FET BLACK Ratio change into or out of All does not click");
    require(worstSettled < kModeSwitchSettledTolerance, "a FET BLACK Ratio change completes into the entered Ratio");
    std::printf("FET All switch: %d changes into, out of or within All ducked, worst step %.2fx, settled within %.1e\n",
                allChanges, worstClick, worstSettled);
}

// A mode, or FET BLACK's arm, that is switched to must not start on what the one before it left in the anti-alias stages:
// VCA with DRIVE and the FETs send those audio they have already reduced, at their own INPUT and Output, while the
// entered detector reads the track. Its level 30 to 80 ms after the switch is that of the same mode entered from Studio
// VCA, whose stages hold nothing but a delay.
void testSwitchDoesNotDetectOnReducedAudio()
{
    using P = MultiCompDSP::Parameter;
    using Mode = duskaudio::MultiCompMode;
    struct Case { const char* name; Mode from, to; float peakDb, fetInput; };
    constexpr Case cases[] = {
        {"FET BLACK 4:1 to All, Measured", Mode::FET, Mode::FET, -36.0f, 20.0f},
        {"FET BLACK 4:1 to All, Measured", Mode::FET, Mode::FET, -48.0f, 40.0f},
        {"FET BLUE to FET BLACK All, Measured", Mode::FetBlue, Mode::FET, -36.0f, 20.0f},
        {"FET BLACK to BUS", Mode::FET, Mode::Bus, -54.0f, 40.0f},
        {"FET BLUE to BUS", Mode::FetBlue, Mode::Bus, -54.0f, 40.0f},
        {"VCA with DRIVE to FET BLACK All, Measured", Mode::VCA, Mode::FET, -36.0f, 20.0f}};
    static constexpr int block = 64, before = 48000 * 2 / block, after = 48000 / 5 / block;
    double worst = 0.0;
    for (const Case& c : cases)
        for (const float oversampling : {1.0f, 2.0f})
        {
            const auto level = [&](Mode from) {
                MultiCompDSP dsp;
                dsp.setMode(static_cast<int>(from));
                dsp.setParameter(P::Oversampling, oversampling);
                dsp.setParameter(P::AutoMakeup, 0.0f);
                dsp.setParameter(P::FetInput, c.fetInput);
                dsp.setParameter(P::FetRelease, 50.0f);
                dsp.setParameter(P::FetCurve, 1.0f);
                dsp.setParameter(P::BusThreshold, -30.0f);
                dsp.setParameter(P::BusRelease, 3.0f);
                dsp.setParameter(P::VcaThreshold, 0.0f);
                dsp.setParameter(P::VcaOutput, 20.0f);
                dsp.setParameter(P::Distortion, c.from == Mode::VCA ? 1.0f : 0.0f);
                dsp.setParameter(P::DistortionAmount, 30.0f);
                dsp.prepare(48000.0, block);
                std::array<float, block> left{}, right{}, l{}, r{};
                double sum = 0.0;
                int counted = 0;
                for (int k = 0; k < before + after; ++k)
                {
                    if (k == before)
                    {
                        dsp.setMode(static_cast<int>(c.to));
                        if (c.to == Mode::FET) dsp.setParameter(P::FetRatio, 4.0f);
                    }
                    for (int i = 0; i < block; ++i)
                    {
                        const double t = 2.0 * kPi * (k * block + i) / 48000.0;
                        left[static_cast<size_t>(i)] = right[static_cast<size_t>(i)] = static_cast<float>(
                            std::pow(10.0, c.peakDb / 20.0) * (0.6 * std::sin(110.0 * t) + 0.3 * std::sin(700.0 * t) + 0.1 * std::sin(3100.0 * t)));
                    }
                    const float* inputs[] = {left.data(), right.data()};
                    float* outputs[] = {l.data(), r.data()};
                    dsp.processBlock(inputs, outputs, 2, block);
                    const int at = (k - before) * block;
                    if (at < 1440 || at >= 3840) continue;
                    for (const float v : l) sum += static_cast<double>(v) * v;
                    counted += block;
                }
                return 10.0 * std::log10(sum / counted + 1.0e-30);
            };
            const double error = level(c.from) - level(Mode::StudioVCA);
            worst = std::max(worst, std::abs(error));
            std::printf("switch onto the track: %s at %.0f dBFS, setting %.0f: %+.3f dB\n", c.name, c.peakDb, oversampling, error);
            require(std::abs(error) <= 0.5, "an entered mode does not detect on what the last one had reduced");
        }
    std::printf("switch onto the track: worst %.3f dB\n", worst);
}

// A switch between a mode a lookahead counts in (Digital and Multiband for Global Lookahead) and one it does not
// moves the latency every dry path is delayed by: the bypass, Listen and Mix-dry delay lines change length at the
// switch, and instant they replayed or skipped the difference at full level, bypassed too. Into or out of Multiband
// Mix's dry also changes signal (Multiband's is its split-band sum). The duck now fades those paths with the wet
// path (switchDuckDry*). Padded as the plugin runs, 48 kHz 2x, Global Lookahead 5.3 ms, blocks 32 and 256, through
// VCA > Digital > Opto > Multiband > VCA > Multiband > Opto: in a settled bypass every switch goes quiet, steps at most
// kModeSwitchClickBound times the tone's own largest step, and then plays exactly the input delayed by the entered
// mode's host latency; at Mix 50 % (MB Mix 50 %) every switch goes quiet and steps at most the bound.
void testLatencyMovingSwitchDucksTheDryPaths()
{
    using duskaudio::MultiCompMode;
    using Parameter = MultiCompDSP::Parameter;
    constexpr double kRate = 48000.0;
    // 254 samples at 48 kHz: not a whole number of the 1 kHz tone's 48-sample periods, so a delay line that jumps by
    // it steps the waveform (5 ms, 240 samples, would land on the same phase and hide the jump).
    static constexpr float kLookaheadMs = 5.3f;   // static: lambdas below read it uncaptured (MSVC C3493)
    const std::vector<MultiCompMode> modes{MultiCompMode::VCA, MultiCompMode::Digital, MultiCompMode::Opto,
                                           MultiCompMode::Multiband, MultiCompMode::VCA, MultiCompMode::Multiband,
                                           MultiCompMode::Opto};
    std::array<int, duskaudio::kMultiCompModes> hostLatency{};
    for (const MultiCompMode mode : modes)
    {
        MultiCompDSP probe;
        probe.setHostLatencyPadding(true);
        probe.setOversampling(kOversampling2xSetting);
        probe.setMode(static_cast<int>(mode));
        probe.setParameter(Parameter::GlobalLookahead, kLookaheadMs);
        probe.prepare(kRate, 256);
        hostLatency[static_cast<size_t>(mode)] = probe.getHostLatencySamples();
    }
    const auto latencyOf = [&hostLatency](MultiCompMode mode) { return hostLatency[static_cast<size_t>(mode)]; };
    require(latencyOf(MultiCompMode::Digital) != latencyOf(MultiCompMode::VCA)
                && latencyOf(MultiCompMode::Multiband) != latencyOf(MultiCompMode::Opto),
            "Global Lookahead moves the host latency between the modes it counts in and the others");
    const int segment = switchTestSegment(kRate);
    const int total = segment * static_cast<int>(modes.size());
    const std::vector<float> input = modeSwitchTone(kRate, total);
    const float toneStep = largestStepBetween(input, 1, total);
    std::vector<ParameterRequest> requests;
    for (size_t k = 1; k < modes.size(); ++k)
    {
        const int mode = static_cast<int>(modes[k]);
        requests.push_back({static_cast<int>(k) * segment, [mode](MultiCompDSP& dsp) { dsp.setMode(mode); }});
    }
    const std::function<void(MultiCompDSP&)> lookahead = [](MultiCompDSP& dsp) {
        dsp.setParameter(Parameter::GlobalLookahead, kLookaheadMs);
    };
    const std::function<void(MultiCompDSP&)> lookaheadHalfMix = [](MultiCompDSP& dsp) {
        dsp.setParameter(Parameter::GlobalLookahead, kLookaheadMs);
        dsp.setMix(50.0f);
        dsp.setParameter(Parameter::MbMix, 50.0f);
    };
    float worstBypassClick = 0.0f, worstMixClick = 0.0f;
    int unducked = 0, bypassOff = 0;
    for (const int block : {32, 256})
    {
        const std::vector<float> bypassed = renderParameterRequests(
            kRate, kOversampling2xSetting, block, modes.front(), requests, input, -20.0f, ModeRenderHost::Plugin,
            ModeRenderPath::Bypass, {}, lookahead);
        const std::vector<float> halfMix = renderParameterRequests(
            kRate, kOversampling2xSetting, block, modes.front(), requests, input, -20.0f, ModeRenderHost::Plugin,
            ModeRenderPath::Wet, {}, lookaheadHalfMix);
        for (size_t k = 1; k < modes.size(); ++k)
        {
            const int request = static_cast<int>(k) * segment;
            const int latency = latencyOf(modes[k]);
            const bool bypassQuiet = wentQuietBetween(bypassed, request, request + segment / 2);
            const bool mixQuiet = wentQuietBetween(halfMix, request, request + segment / 2);
            const float bypassClick = largestStepBetween(bypassed, request, request + segment) / toneStep;
            const float mixClick = largestStepBetween(halfMix, request, request + segment) / toneStep;
            int off = 0;
            for (int n = request + segment / 2; n < request + segment; ++n)
                if (bypassed[static_cast<size_t>(n)] != input[static_cast<size_t>(n - latency)]) ++off;
            std::printf("lookahead-latency switch: block %3d %s>%s (latency %d>%d): bypassed %s step %.2fx, %d off; "
                        "Mix 50 %% %s step %.2fx\n", block,
                        kModeSwitchModeNames[static_cast<size_t>(modes[k - 1])],
                        kModeSwitchModeNames[static_cast<size_t>(modes[k])], latencyOf(modes[k - 1]), latency,
                        bypassQuiet ? "ducked" : "NOT ducked", static_cast<double>(bypassClick), off,
                        mixQuiet ? "ducked" : "NOT ducked", static_cast<double>(mixClick));
            unducked += (bypassQuiet ? 0 : 1) + (mixQuiet ? 0 : 1);
            worstBypassClick = std::max(worstBypassClick, bypassClick);
            worstMixClick = std::max(worstMixClick, mixClick);
            bypassOff += off;
        }
    }
    require(unducked == 0, "a switch that moves the host latency is ducked, bypassed and at Mix 50 %");
    require(worstBypassClick < kModeSwitchClickBound, "a switch that moves the host latency does not click bypassed");
    require(worstMixClick < kModeSwitchClickBound, "a switch that moves the host latency does not click at Mix 50 %");
    require(bypassOff == 0, "after the switch, a settled bypass is the input delayed by the entered mode's latency");
}

// A preset or INIT writes Mode and the lookaheads in one request. The duck holds the old lookaheads with the old mode
// until its silence, so every delay line moves at the switch, in silence; at the request, the bypass and dry paths
// stepped by the whole old lookahead with no fade. A lookahead change on its own is not a switch: it applies at once
// (a dragged or automated lookahead must never gate the output, testLookaheadRampNeverGates), and where the mode
// ignores the lookahead nothing moves. Digital's own lookahead delays the audio inside the mode, so a switch into it
// keeps the wet path silent until what that delay held from before has passed (switchMuteSamples); in a fade it
// clicked. Padded as the plugin runs, 48 kHz 2x, blocks 32 and 256, bypassed and at Mix 50 % (MB Mix 50 %).
// Lookaheads of 5.3, 3.1 and 2.1 ms, so no latency step is a whole number of the tone's periods.
void testLookaheadMovesWithTheSwitch()
{
    using duskaudio::MultiCompMode;
    using Parameter = MultiCompDSP::Parameter;
    constexpr double kRate = 48000.0;
    struct Step { MultiCompMode mode; float globalMs; float digitalMs; };
    const std::vector<Step> steps{
        {MultiCompMode::Digital, 5.3f, 0.0f},
        {MultiCompMode::Opto, 0.0f, 0.0f},        // Mode and lookaheads in one request (INIT, a preset)
        {MultiCompMode::Opto, 5.3f, 3.1f},        // Opto ignores both: nothing moves
        {MultiCompMode::Digital, 5.3f, 3.1f},     // into Digital at its own lookahead
        {MultiCompMode::Multiband, 2.1f, 3.1f},   // Mode and Global Lookahead
        {MultiCompMode::VCA, 0.0f, 0.0f},
        {MultiCompMode::Digital, 0.0f, 3.1f},
        {MultiCompMode::Digital, 5.3f, 3.1f}};    // a lookahead change alone: at once, not a switch
    const auto setStep = [](MultiCompDSP& dsp, const Step& step) {
        dsp.setMode(static_cast<int>(step.mode));
        dsp.setParameter(Parameter::GlobalLookahead, step.globalMs);
        dsp.setParameter(Parameter::DigitalLookahead, step.digitalMs);
    };
    std::vector<int> latency;
    for (const Step& step : steps)
    {
        MultiCompDSP probe;
        probe.setHostLatencyPadding(true);
        probe.setOversampling(kOversampling2xSetting);
        setStep(probe, step);
        probe.prepare(kRate, 256);
        latency.push_back(probe.getHostLatencySamples());
    }
    bool chainAsMeant = true;
    for (size_t k = 1; k < steps.size(); ++k)
        chainAsMeant = chainAsMeant && (latency[k] != latency[k - 1]) == (k != 2)
            && (std::abs(latency[k] - latency[k - 1]) % 48 != 0) == (k != 2);
    require(chainAsMeant, "every step but Opto's ignored lookaheads moves the host latency, by no whole tone period");

    const int segment = switchTestSegment(kRate);
    const int total = segment * static_cast<int>(steps.size());
    const std::vector<float> input = modeSwitchTone(kRate, total);
    const float toneStep = largestStepBetween(input, 1, total);
    std::vector<unsigned> duckedAt(steps.size() + 1, 0);
    std::vector<ParameterRequest> requests;
    for (size_t k = 1; k < steps.size(); ++k)
    {
        const Step step = steps[k];
        requests.push_back({static_cast<int>(k) * segment, [step, k, &duckedAt, setStep](MultiCompDSP& dsp) {
            duckedAt[k] = duskaudio::MultiCompDSPTestAccess::duckedSwitches(dsp);
            setStep(dsp, step);
        }});
    }
    requests.push_back({total - 1, [&duckedAt](MultiCompDSP& dsp) {
        duckedAt.back() = duskaudio::MultiCompDSPTestAccess::duckedSwitches(dsp);
    }});
    const Step first = steps.front();
    const std::function<void(MultiCompDSP&)> start = [first](MultiCompDSP& dsp) {
        dsp.setParameter(Parameter::GlobalLookahead, first.globalMs);
        dsp.setParameter(Parameter::DigitalLookahead, first.digitalMs);
    };
    const std::function<void(MultiCompDSP&)> startHalfMix = [first](MultiCompDSP& dsp) {
        dsp.setParameter(Parameter::GlobalLookahead, first.globalMs);
        dsp.setParameter(Parameter::DigitalLookahead, first.digitalMs);
        dsp.setMix(50.0f);
        dsp.setParameter(Parameter::MbMix, 50.0f);
    };
    int wrong = 0, bypassOff = 0;
    float worstClick = 0.0f;
    for (const int block : {32, 256})
        for (const bool bypassed : {true, false})
        {
            const std::vector<float> out = renderParameterRequests(
                kRate, kOversampling2xSetting, block, first.mode, requests, input, -20.0f, ModeRenderHost::Plugin,
                bypassed ? ModeRenderPath::Bypass : ModeRenderPath::Wet, {}, bypassed ? start : startHalfMix);
            for (size_t k = 1; k < steps.size(); ++k)
            {
                const int request = static_cast<int>(k) * segment;
                const bool switches = steps[k].mode != steps[k - 1].mode;
                const unsigned duckedThen = k + 1 < steps.size() ? duckedAt[k + 1] : duckedAt.back();
                const bool switchedByDuck = duckedThen - duckedAt[k] == 1;
                const bool quiet = wentQuietBetween(out, request, request + segment / 2);
                const float click = largestStepBetween(out, request, request + segment) / toneStep;
                // Bypassed: the input delayed by the new latency once a switch has settled, and at once otherwise.
                int off = 0;
                if (bypassed)
                    for (int n = switches ? request + segment / 2 : request; n < request + segment; ++n)
                        if (out[static_cast<size_t>(n)] != input[static_cast<size_t>(n - latency[k])]) ++off;
                std::printf("lookahead with switch: block %3d %s %s %.1f/%.1f ms > %s %.1f/%.1f ms (latency %d>%d): "
                            "%s%s, step %.2fx, %d off\n", block, bypassed ? "bypassed" : "Mix 50 %",
                            kModeSwitchModeNames[static_cast<size_t>(steps[k - 1].mode)],
                            static_cast<double>(steps[k - 1].globalMs), static_cast<double>(steps[k - 1].digitalMs),
                            kModeSwitchModeNames[static_cast<size_t>(steps[k].mode)],
                            static_cast<double>(steps[k].globalMs), static_cast<double>(steps[k].digitalMs),
                            latency[k - 1], latency[k], quiet ? "ducked" : "not ducked",
                            switchedByDuck ? " (by the duck)" : "", static_cast<double>(click), off);
                if (quiet != switches || switchedByDuck != switches) ++wrong;
                if (switches) worstClick = std::max(worstClick, click);
                bypassOff += off;
            }
        }
    require(wrong == 0, "a mode switch that carries lookahead changes is ducked, and a lookahead change alone is not");
    require(worstClick < kModeSwitchClickBound, "a mode switch that carries lookahead changes does not click");
    require(bypassOff == 0, "a settled bypass plays the input delayed by the latency of the configuration it runs");
}

// A dragged or automated lookahead must never gate the output: a lookahead change on its own applies at once. A
// version that ducked every latency-moving lookahead change muted the whole of an automated ramp, since each change
// restarted the duck's mute before the last had ended. Global Lookahead ramped from 0.5 to 9.5 ms over one second, a
// new value every 256 samples, in Digital with its own lookahead at 0 and at 3.1 ms, padded, bypassed and at Mix 50 %:
// no 1 ms window of the output falls under 10 % of the tone's level, and the duck makes no switch.
void testLookaheadRampNeverGates()
{
    using duskaudio::MultiCompMode;
    using Parameter = MultiCompDSP::Parameter;
    constexpr double kRate = 48000.0;
    constexpr int kRampStart = 4800, kRampSamples = 48000, kStep = 256, kWindow = 48;
    const int total = kRampStart + kRampSamples + 4800;
    const std::vector<float> input = modeSwitchTone(kRate, total);
    int gated = 0, windows = 0;
    unsigned ducked = 0;
    for (const float digitalMs : {0.0f, 3.1f})
        for (const bool bypassed : {true, false})
        {
            unsigned duckedAtEnd = 0;
            std::vector<ParameterRequest> requests;
            for (int n = kRampStart; n < kRampStart + kRampSamples; n += kStep)
            {
                const float ms = 0.5f + 9.0f * static_cast<float>(n - kRampStart) / static_cast<float>(kRampSamples);
                requests.push_back({n, [ms](MultiCompDSP& dsp) { dsp.setParameter(Parameter::GlobalLookahead, ms); }});
            }
            requests.push_back({total - 1, [&duckedAtEnd](MultiCompDSP& dsp) {
                duckedAtEnd = duskaudio::MultiCompDSPTestAccess::duckedSwitches(dsp);
            }});
            const std::function<void(MultiCompDSP&)> setup = [digitalMs, bypassed](MultiCompDSP& dsp) {
                dsp.setParameter(Parameter::GlobalLookahead, 0.5f);
                dsp.setParameter(Parameter::DigitalLookahead, digitalMs);
                if (!bypassed)
                {
                    dsp.setMix(50.0f);
                    dsp.setParameter(Parameter::MbMix, 50.0f);
                }
            };
            const std::vector<float> out = renderParameterRequests(
                kRate, kOversampling2xSetting, 256, MultiCompMode::Digital, requests, input, -20.0f,
                ModeRenderHost::Plugin, bypassed ? ModeRenderPath::Bypass : ModeRenderPath::Wet, {}, setup);
            int runGated = 0, runWindows = 0;
            for (int n = kRampStart; n + kWindow <= kRampStart + kRampSamples + 2400; n += kWindow)
            {
                float peak = 0.0f;
                for (int i = n; i < n + kWindow; ++i) peak = std::max(peak, std::abs(out[static_cast<size_t>(i)]));
                ++runWindows;
                if (peak < 0.05f) ++runGated;   // 10 % of the tone's 0.5
            }
            std::printf("lookahead ramp: Digital lookahead %.1f ms, %s: %d of %d 1 ms windows gated, %u ducked "
                        "switches\n", static_cast<double>(digitalMs), bypassed ? "bypassed" : "Mix 50 %", runGated,
                        runWindows, duckedAtEnd);
            gated += runGated;
            windows += runWindows;
            ducked += duckedAtEnd;
        }
    require(gated == 0, "a ramped lookahead never gates the output");
    require(ducked == 0, "a lookahead change on its own is not a switch");
    std::printf("lookahead ramp: %d windows, none gated, no switch\n", windows);
}

// LCG noise in [-amplitude, amplitude): an input whose samples tell one delay from another.
std::vector<float> switchTestNoise(int samples, uint32_t seed, float amplitude)
{
    std::vector<float> noise(static_cast<size_t>(samples));
    for (float& value : noise)
    {
        seed = seed * 1664525u + 1013904223u;
        value = amplitude * (static_cast<float>(seed >> 8) / 8388608.0f - 1.0f);
    }
    return noise;
}

// A configuration a latency-report render steps through: a mode at its lookaheads, set together as a preset sets them.
struct LatencyReportStep
{
    duskaudio::MultiCompMode mode;
    float globalMs;
    float digitalMs;
};

// What a latency-report render saw: its audible block ends, those whose report was not the delay their last sample
// carries, and how often the report changed.
struct LatencyReportCount
{
    int observed = 0;
    int wrong = 0;
    int moves = 0;
};

// `steps` through one DSP as MultiCompPlugin runs it (padded, 2x, bypassed and settled: the output is the input delayed
// by the latency, times the duck), step k from sample k * switchTestSegment(), host blocks of `block` on a fixed grid,
// getHostLatencySamples() read after every block (updateLatency()). Requests before the block: each is set before the
// block it starts, which it splits there (sample-accurate automation). After the block: each is set once a block has
// reached its sample, after that block's processing and before its report is read: an edit from the editor, which
// DAF applies on the main thread, landing during run(). Two renders of independent noise tell the delay sample by
// sample: out_x[n] y[n - L] == out_y[n] x[n - L] (both g[n] x[n - L] y[n - L]) holds for the carried L alone.
LatencyReportCount renderLatencyReports(double rate, int block, const std::vector<LatencyReportStep>& steps,
                                        bool requestsAfterTheBlock)
{
    using Parameter = MultiCompDSP::Parameter;
    const auto setStep = [](MultiCompDSP& dsp, const LatencyReportStep& step) {
        dsp.setMode(static_cast<int>(step.mode));
        dsp.setParameter(Parameter::GlobalLookahead, step.globalMs);
        dsp.setParameter(Parameter::DigitalLookahead, step.digitalMs);
    };
    std::vector<int> latency;   // each step's host latency
    for (const LatencyReportStep& step : steps)
    {
        MultiCompDSP probe;
        probe.setHostLatencyPadding(true);
        probe.setOversampling(kOversampling2xSetting);
        setStep(probe, step);
        probe.prepare(rate, 256);
        latency.push_back(probe.getHostLatencySamples());
    }
    bool everyStepMoves = true;
    for (size_t k = 1; k < steps.size(); ++k) everyStepMoves = everyStepMoves && latency[k] != latency[k - 1];
    requireStructure(everyStepMoves, "every step of a latency-report chain moves the host latency");
    std::vector<int> candidates(latency);
    std::sort(candidates.begin(), candidates.end());
    candidates.erase(std::unique(candidates.begin(), candidates.end()), candidates.end());

    const int segment = switchTestSegment(rate);
    const int total = segment * static_cast<int>(steps.size());
    const std::vector<float> x = switchTestNoise(total, 0x1234567u, 0.3f), y = switchTestNoise(total, 0x89abcdeu, 0.3f);
    struct Report { int end; int latency; };
    const auto render = [&](const std::vector<float>& input, std::vector<Report>* reports) {
        MultiCompDSP dsp;
        dsp.setHostLatencyPadding(true);
        dsp.setOversampling(kOversampling2xSetting);
        dsp.setBypass(true);
        setStep(dsp, steps.front());
        dsp.prepare(rate, block);
        std::vector<float> left(input.size()), right(input.size());
        size_t next = 1;
        const auto due = [&](int position) { return next < steps.size() && static_cast<int>(next) * segment <= position; };
        for (int position = 0; position < total;)
        {
            if (!requestsAfterTheBlock)
                for (; due(position); ++next) setStep(dsp, steps[next]);
            int count = std::min(block - position % block, total - position);
            if (!requestsAfterTheBlock && next < steps.size())
                count = std::min(count, static_cast<int>(next) * segment - position);
            const float* inputs[] = {input.data() + position, input.data() + position};
            float* outputs[] = {left.data() + position, right.data() + position};
            dsp.processBlock(inputs, outputs, 2, count);
            position += count;
            if (requestsAfterTheBlock)
                for (; due(position); ++next)
                {
                    setStep(dsp, steps[next]);
                    require(dsp.getRequestedHostLatencySamples() == latency[next],
                            "the requested latency matches a fresh activation before the next block");
                }
            if (reports != nullptr) reports->push_back({position - 1, dsp.getHostLatencySamples()});
        }
        return left;
    };
    std::vector<Report> reports;
    const std::vector<float> outX = render(x, &reports), outY = render(y, nullptr);
    LatencyReportCount count;
    for (size_t r = 0; r < reports.size(); ++r)
    {
        const Report& report = reports[r];
        if (r > 0 && report.latency != reports[r - 1].latency) ++count.moves;
        const size_t n = static_cast<size_t>(report.end);
        if (outX[n] == 0.0f) continue;   // silent (filling, or the duck's mute): no delay to read
        int matches = 0, carried = -1;
        for (const int candidate : candidates)
        {
            if (report.end < candidate) continue;
            const double a = static_cast<double>(outX[n]) * y[n - static_cast<size_t>(candidate)];
            const double b = static_cast<double>(outY[n]) * x[n - static_cast<size_t>(candidate)];
            if (std::abs(a - b) <= 1.0e-5 * std::max(std::abs(a), std::abs(b)))
            {
                ++matches;
                carried = candidate;
            }
        }
        requireStructure(matches == 1, "exactly one of the chain's latencies explains each bypassed sample");
        ++count.observed;
        if (carried != report.latency)
        {
            if (count.wrong < 4)
                std::printf("latency report: %3.0f kHz block %3d, after sample %d the host reads %d, the output "
                            "carries %d\n", rate / 1000.0, block, report.end, report.latency, carried);
            ++count.wrong;
        }
    }
    std::printf("latency report: %3.0f kHz block %3d, requests %s the block: the report moved %d times for %zu "
                "steps; %d of %d audible block ends read a latency the output does not carry\n", rate / 1000.0, block,
                requestsAfterTheBlock ? "after" : "before", count.moves, steps.size() - 1, count.wrong,
                count.observed);
    return count;
}

// The latency the host is told is the latency the output carries. A ducked switch runs the held configuration until
// its silence, so until then the output carries the held configuration's latency, and MultiCompPlugin publishes
// getHostLatencySamples() at the end of every host block (updateLatency()); a report that moved at the request told a
// host reading it during the fade a latency the output did not carry yet (PR #344 review). 48 kHz, host blocks of 16
// (the 48-sample fade spans three), 32 and 256, each request set before the block it starts, through VCA > Digital
// (Global Lookahead 5.3 ms) > VCA > Digital at 2.1 / 3.1 ms (Mode and both lookaheads in one request, as a preset writes
// them) > Multiband at 5.3 ms (renderLatencyReports): after every block whose last sample is audible, the latency read
// is the delay that sample carries, and the report moves once per step.
void testLatencyReportFollowsTheSwitch()
{
    using duskaudio::MultiCompMode;
    const std::vector<LatencyReportStep> steps{
        {MultiCompMode::VCA, 5.3f, 0.0f}, {MultiCompMode::Digital, 5.3f, 0.0f}, {MultiCompMode::VCA, 5.3f, 0.0f},
        {MultiCompMode::Digital, 2.1f, 3.1f}, {MultiCompMode::Multiband, 5.3f, 3.1f}};
    int observed = 0, wrong = 0, extraMoves = 0;
    for (const int block : {16, 32, 256})
    {
        const LatencyReportCount count = renderLatencyReports(48000.0, block, steps, false);
        observed += count.observed;
        wrong += count.wrong;
        extraMoves += std::abs(count.moves - static_cast<int>(steps.size() - 1));
    }
    require(observed > 0, "the latency-report renders reach audible block ends");
    require(wrong == 0, "after every host block, the host latency is the latency the output carries");
    require(extraMoves == 0, "the host latency moves once for each step that moves it");
}

// The same where each request lands after a block has read the parameters and before its report is read, as an edit
// from the editor can (DAF applies those on the main thread, during run()). A report that read the parameters whenever
// no switch was held moved to the new latency after that block (which still ran the old configuration), back to the
// old one while the next held it, and to the new one at the switch: three latency changes, so three restart requests
// from a VST3 host, for one click (PR #344 pre-push review). Digital at Global Lookahead 5.3 ms > VCA > Digital >
// Digital at 2.1 ms (a lookahead change alone, which applies at the next block) > OPTO at 0 ms > Digital at 5.3 ms
// (Mode and lookahead together), at 48 kHz in host blocks of 16, 32, 48 (the fade's length), 64 and 256, and at
// 96 kHz in blocks of 16, 64, 96 (its fade), 128 and 256: the report moves once per step, and after every block whose
// last sample is audible it is the delay that sample carries.
void testLatencyReportFollowsRequestsMadeDuringABlock()
{
    using duskaudio::MultiCompMode;
    const std::vector<LatencyReportStep> steps{
        {MultiCompMode::Digital, 5.3f, 0.0f}, {MultiCompMode::VCA, 5.3f, 0.0f}, {MultiCompMode::Digital, 5.3f, 0.0f},
        {MultiCompMode::Digital, 2.1f, 0.0f}, {MultiCompMode::Opto, 0.0f, 0.0f}, {MultiCompMode::Digital, 5.3f, 0.0f}};
    struct Rate { double rate; std::array<int, 5> blocks; };
    const Rate rates[] = {{48000.0, {{16, 32, 48, 64, 256}}}, {96000.0, {{16, 64, 96, 128, 256}}}};
    int observed = 0, wrong = 0, extraMoves = 0;
    for (const Rate& rate : rates)
        for (const int block : rate.blocks)
        {
            const LatencyReportCount count = renderLatencyReports(rate.rate, block, steps, true);
            observed += count.observed;
            wrong += count.wrong;
            extraMoves += std::abs(count.moves - static_cast<int>(steps.size() - 1));
        }
    require(observed > 0, "the latency-report renders reach audible block ends");
    require(extraMoves == 0, "a request made during a block moves the host latency once");
    require(wrong == 0, "after a request made during a block, the host latency is the latency the output carries");
}

// Auto Makeup learns the level the compressor takes off: its matcher measures the mixed output against the dry. A
// switch's duck fades the wet path, and only a mode switch resets the matcher; an Oversampling change does not, so a
// matcher that has measured nothing since its last reset, or only a quiet passage, can learn from a window the duck
// faded what the compressor never took off (PR #344 review). Digital, Threshold -20 dB, 4:1, a -12 dBFS 1 kHz tone
// (its own correction C: the dry-to-output level of the same tone with Auto Makeup off, settled), Auto Makeup on,
// padded, 48 kHz, host blocks of 32 and 256, Oversampling 2x > 4x requested (a) after 1 s of the steady tone, (b) around
// the tone's start after 1 s of it 38 dB down, (c) around the tone's start after 0.5 s of silence since prepare: the
// gain the output takes must never exceed C by more than 0.5 dB. A compressor that holds no more than its settled
// reduction never asks the matcher for more than C; a window the duck faded can (its clamp is +12 dB).
void testAutoGainIgnoresTheSwitchDuck()
{
    using duskaudio::MultiCompMode;
    using Parameter = MultiCompDSP::Parameter;
    static constexpr double kRate = 48000.0;   // static: a lambda below reads it uncaptured (MSVC C3493)
    constexpr float kOvershootBoundDb = 0.5f;
    const auto configure = [](MultiCompDSP& dsp, bool autoMakeup) {
        dsp.setHostLatencyPadding(true);
        dsp.setMode(static_cast<int>(MultiCompMode::Digital));
        dsp.setOversampling(kOversampling2xSetting);
        dsp.setParameter(Parameter::DigitalThreshold, -20.0f);
        dsp.setParameter(Parameter::DigitalRatio, 4.0f);
        dsp.setParameter(Parameter::AutoMakeup, autoMakeup ? 1.0f : 0.0f);
    };
    const auto tone = [](int total, int onset, float before, float after) {
        std::vector<float> x(static_cast<size_t>(total));
        for (int n = 0; n < total; ++n)
            x[static_cast<size_t>(n)] = (n < onset ? before : after)
                * static_cast<float>(std::sin(2.0 * 3.141592653589793 * 1000.0 * n / kRate));
        return x;
    };
    // C: the steady tone's dry-to-output level with Auto Makeup off, over the last half of 1.5 s.
    double correctionDb = 0.0;
    {
        MultiCompDSP dsp;
        configure(dsp, false);
        dsp.prepare(kRate, 256);
        const int total = static_cast<int>(kRate * 1.5);
        const std::vector<float> input = tone(total, 0, 0.25f, 0.25f);
        std::vector<float> left(input.size()), right(input.size());
        for (int position = 0; position < total; position += 256)
        {
            const int count = std::min(256, total - position);
            const float* inputs[] = {input.data() + position, input.data() + position};
            float* outputs[] = {left.data() + position, right.data() + position};
            dsp.processBlock(inputs, outputs, 2, count);
        }
        double inPower = 0.0, outPower = 0.0;
        for (int n = total / 2; n < total; ++n)
        {
            inPower += static_cast<double>(input[static_cast<size_t>(n)]) * input[static_cast<size_t>(n)];
            outPower += static_cast<double>(left[static_cast<size_t>(n)]) * left[static_cast<size_t>(n)];
        }
        correctionDb = 10.0 * std::log10(inPower / outPower);
    }
    // The gain the output takes after each host block (dB), held over the block's samples.
    const auto renderGain = [&](const std::vector<float>& input, int block, int requestAt) {
        MultiCompDSP dsp;
        configure(dsp, true);
        dsp.prepare(kRate, block);
        const int total = static_cast<int>(input.size());
        std::vector<float> left(input.size()), right(input.size()), gain(input.size());
        for (int position = 0; position < total;)
        {
            if (position == requestAt) dsp.setOversampling(kOversampling4xSetting);
            int count = std::min(block - position % block, total - position);
            if (requestAt > position) count = std::min(count, requestAt - position);
            const float* inputs[] = {input.data() + position, input.data() + position};
            float* outputs[] = {left.data() + position, right.data() + position};
            dsp.processBlock(inputs, outputs, 2, count);
            std::fill_n(gain.begin() + position, count, duskaudio::MultiCompDSPTestAccess::autoGainDb(dsp));
            position += count;
        }
        return gain;
    };
    struct Scenario { const char* name; int onset; float before; std::vector<int> offsets; };
    const int second = static_cast<int>(kRate);
    const Scenario scenarios[] = {
        {"steady", 0, 0.25f, {second}},
        {"38 dB down, then the tone", second, 0.25f * 0.0125f, {-100, -40, 0, 24, 60}},
        {"silence since prepare, then the tone", second / 2, 0.0f, {-200, -100, -40, 0, 24}}};
    const int total = 3 * second;
    float worstOvershoot = -std::numeric_limits<float>::infinity();
    for (const Scenario& scenario : scenarios)
    {
        const std::vector<float> input = tone(total, scenario.onset, scenario.before, 0.25f);
        for (const int block : {32, 256})
        {
            const std::vector<float> control = renderGain(input, block, -1);
            for (const int offset : scenario.offsets)
            {
                const int request = scenario.onset + offset;
                const std::vector<float> gain = renderGain(input, block, request);
                const float peak = *std::max_element(gain.begin() + request, gain.end());
                const float controlPeak = *std::max_element(control.begin() + request, control.end());
                const float overshoot = peak - static_cast<float>(correctionDb);
                const auto at = [&](double ms) {
                    return static_cast<size_t>(std::min<double>(total - 1, request + ms * 0.001 * kRate));
                };
                std::printf("auto gain switch: %-38s block %3d, Oversampling 2x>4x at %+4d: peak %+.2f dB (no change "
                            "%+.2f, C %+.2f, over C by %+.2f); vs no change %+.3f dB at 100 ms, %+.3f at 1 s\n",
                            scenario.name, block, offset, static_cast<double>(peak),
                            static_cast<double>(controlPeak), correctionDb, static_cast<double>(overshoot),
                            static_cast<double>(gain[at(100.0)] - control[at(100.0)]),
                            static_cast<double>(gain[at(1000.0)] - control[at(1000.0)]));
                worstOvershoot = std::max(worstOvershoot, overshoot);
            }
        }
    }
    std::printf("auto gain switch: the gain the output takes after an Oversampling change exceeds the compressor's own "
                "correction by at most %+.2f dB (bound %.1f)\n", static_cast<double>(worstOvershoot),
                static_cast<double>(kOvershootBoundDb));
    require(worstOvershoot <= kOvershootBoundDb,
            "Auto Makeup never learns the switch duck: the gain stays within the compressor's own correction");
}

// Sidechain Listen plays the sidechain through each mode's own chain (VCA: its coupling and PULL/SC response; Opto
// and Digital: the SC HP; BUS: its SC FILTER; the others none; True Peak but on Multiband's internal key), delayed to
// the host latency. A switch between two chains splices them in the listen delay line, and the splice reaches the
// output that delay after the switch at full level: the listen path was faded only where the latency moved, and then
// only for the 128-sample mute (PR #344 review). Padded, Listen on from the start, SC HP at 100 Hz (VCA's PULL/SC
// engaged), 48 and 96 kHz 2x, host blocks of 32 and 256: VCA > Opto > VCA > BUS > VCA > FET BLACK > Opto (one latency),
// Digital > Multiband > Digital at Global Lookahead 5.3 ms (one latency, a listen delay past the mute) and Opto >
// Multiband > Opto at 5.3 ms (the latency moves): no step over kModeSwitchClickBound times the larger of the two modes'
// own listen renders' steps, and each switch completes into the entered mode's own listen render. Then the same for a
// chain change that a retarget arms part-way through a fade.
void testListenFadesAcrossSidechainChainChange()
{
    using duskaudio::MultiCompMode;
    using Parameter = MultiCompDSP::Parameter;
    struct Chain { std::vector<MultiCompMode> modes; float globalMs; };
    const Chain chains[] = {
        {{MultiCompMode::VCA, MultiCompMode::Opto, MultiCompMode::VCA, MultiCompMode::Bus, MultiCompMode::VCA,
          MultiCompMode::FET, MultiCompMode::Opto}, 0.0f},
        {{MultiCompMode::Digital, MultiCompMode::Multiband, MultiCompMode::Digital}, 5.3f},
        {{MultiCompMode::Opto, MultiCompMode::Multiband, MultiCompMode::Opto}, 5.3f}};
    float worstClick = 0.0f, worstSettled = 0.0f;
    int switches = 0;
    for (const double sampleRate : {48000.0, 96000.0})
    {
        const int segment = switchTestSegment(sampleRate);
        for (const Chain& chain : chains)
        {
            const float globalMs = chain.globalMs;
            const std::function<void(MultiCompDSP&)> setup = [globalMs](MultiCompDSP& dsp) {
                dsp.setParameter(Parameter::SidechainHP, 100.0f);
                dsp.setParameter(Parameter::GlobalLookahead, globalMs);
            };
            const int total = segment * static_cast<int>(chain.modes.size());
            const std::vector<float> input = modeSwitchTone(sampleRate, total);
            std::array<std::vector<float>, duskaudio::kMultiCompModes> own;
            std::array<float, duskaudio::kMultiCompModes> ownStep{};
            for (const MultiCompMode mode : chain.modes)
            {
                std::vector<float>& listened = own[static_cast<size_t>(mode)];
                if (!listened.empty()) continue;
                listened = renderParameterRequests(sampleRate, kOversampling2xSetting, 256, mode, {}, input, -20.0f,
                                                   ModeRenderHost::Plugin, ModeRenderPath::Listen, {}, setup);
                ownStep[static_cast<size_t>(mode)] = largestStepBetween(listened, segment, total);
            }
            std::vector<ParameterRequest> requests;
            std::string chainName = kModeSwitchModeNames[static_cast<size_t>(chain.modes.front())];
            for (size_t k = 1; k < chain.modes.size(); ++k)
            {
                const int mode = static_cast<int>(chain.modes[k]);
                requests.push_back({static_cast<int>(k) * segment, [mode](MultiCompDSP& dsp) { dsp.setMode(mode); }});
                chainName = chainName + ">" + kModeSwitchModeNames[static_cast<size_t>(mode)];
            }
            for (const int block : {32, 256})
            {
                const std::vector<float> out = renderParameterRequests(
                    sampleRate, kOversampling2xSetting, block, chain.modes.front(), requests, input, -20.0f,
                    ModeRenderHost::Plugin, ModeRenderPath::Listen, {}, setup);
                float chainClick = 0.0f, chainSettled = 0.0f;
                size_t worstSwitch = 1;
                for (size_t k = 1; k < chain.modes.size(); ++k)
                {
                    const size_t from = static_cast<size_t>(chain.modes[k - 1]);
                    const size_t to = static_cast<size_t>(chain.modes[k]);
                    const int request = static_cast<int>(k) * segment;
                    const float click = largestStepBetween(out, request, request + segment)
                        / std::max(ownStep[from], ownStep[to]);
                    if (click > chainClick)
                    {
                        chainClick = click;
                        worstSwitch = k;
                    }
                    chainSettled = std::max(chainSettled, largestDifferenceBetween(
                        out, own[to], request + segment / 2, request + segment));
                    ++switches;
                }
                std::printf("listen chain switch: %3.0f kHz block %3d, Global Lookahead %.1f ms, %s: click worst "
                            "%.2fx (%s>%s), settled %.1e\n", sampleRate / 1000.0, block,
                            static_cast<double>(globalMs), chainName.c_str(), static_cast<double>(chainClick),
                            kModeSwitchModeNames[static_cast<size_t>(chain.modes[worstSwitch - 1])],
                            kModeSwitchModeNames[static_cast<size_t>(chain.modes[worstSwitch])],
                            static_cast<double>(chainSettled));
                worstClick = std::max(worstClick, chainClick);
                worstSettled = std::max(worstSettled, chainSettled);
            }
        }
    }
    // Armed by a retarget: OPTO > FET BLACK (one chain at the SC HP's default, off) retargeted k = 12, 24 and 36 samples
    // into its fade by VCA, whose chain is its own. The key's fade starts there from full gain; taking the wet fade's
    // gain at once, it stepped the listen output a listen delay later.
    {
        constexpr double kRate = 48000.0;
        const int segment = switchTestSegment(kRate);
        const int request = segment, total = 3 * segment;
        const std::vector<float> input = modeSwitchTone(kRate, total);
        float ownStep = 0.0f;
        std::vector<float> vcaListen;
        for (const MultiCompMode mode : {MultiCompMode::Opto, MultiCompMode::FET, MultiCompMode::VCA})
        {
            std::vector<float> listened = renderParameterRequests(kRate, kOversampling2xSetting, 256, mode, {}, input,
                                                                  -20.0f, ModeRenderHost::Plugin,
                                                                  ModeRenderPath::Listen);
            ownStep = std::max(ownStep, largestStepBetween(listened, segment, total));
            if (mode == MultiCompMode::VCA) vcaListen = std::move(listened);
        }
        for (const int retarget : {12, 24, 36})
        {
            const std::vector<ParameterRequest> requests{
                {request, [](MultiCompDSP& dsp) { dsp.setMode(static_cast<int>(MultiCompMode::FET)); }},
                {request + retarget, [](MultiCompDSP& dsp) { dsp.setMode(static_cast<int>(MultiCompMode::VCA)); }}};
            for (const int block : {32, 256})
            {
                const std::vector<float> out = renderParameterRequests(
                    kRate, kOversampling2xSetting, block, MultiCompMode::Opto, requests, input, -20.0f,
                    ModeRenderHost::Plugin, ModeRenderPath::Listen);
                const float click = largestStepBetween(out, request, total) / ownStep;
                const float settled = largestDifferenceBetween(out, vcaListen, request + segment, total);
                std::printf("listen chain switch:  48 kHz block %3d, OPTO>FET BLACK retargeted %2d samples in by VCA: "
                            "click %.2fx, settled %.1e\n", block, retarget, static_cast<double>(click),
                            static_cast<double>(settled));
                worstClick = std::max(worstClick, click);
                worstSettled = std::max(worstSettled, settled);
                ++switches;
            }
        }
    }
    require(worstSettled < kModeSwitchSettledTolerance,
            "with Listen on, a switch between sidechain chains completes into the entered mode's listen render");
    require(worstClick < kModeSwitchClickBound, "with Listen on, a switch between sidechain chains does not click");
    std::printf("listen chain switch: %d switches step at most %.2fx, settled within %.1e\n", switches,
                static_cast<double>(worstClick), static_cast<double>(worstSettled));
}

// Sidechain Listen hears the chain the sidechain takes, not the mode: it keeps playing through a switch that keeps
// that chain, and fades only through one that changes it. Two modes take one chain exactly when their own listen
// renders are identical, bit for bit (with the SC HP at its default, off, every mode but VCA; with it on, OPTO and
// Digital share one, BUS has its own and the unfiltered modes theirs; with True Peak on, Multiband's internal key
// leaves it out). The other switch tests check that only for OPTO, FET BLACK, Multiband, Digital and Studio VCA at the
// defaults (testModeSwitchKeepsDryPathsAtHostLatency), so a duck that told FET BLUE or BUS from the other unfiltered
// modes passed them (PR #344 pre-push review). Padded, Listen on, 48 kHz 2x, no lookahead (one latency in every mode),
// host blocks of 32 and 256, all 56 ordered pairs (everyModeSwitchChain()), with the SC HP off, at 100 Hz, and with
// True Peak on. The render must be, bit for bit, the same chain played with every mode replaced by the first mode of
// its chain: a switch between two modes of one chain is then no switch at all, and one between two chains switches
// between the same two chains (an own render from rest is no reference there, since the SC HP keeps its state from
// whatever mode ran it last). Each switch between chains goes quiet, steps at most kModeSwitchClickBound times the
// larger of the two modes' own listen steps and settles into the entered mode's render.
void testListenFollowsEveryModeSwitch()
{
    using duskaudio::MultiCompMode;
    using Parameter = MultiCompDSP::Parameter;
    constexpr double kRate = 48000.0;
    const std::vector<MultiCompMode> chain = everyModeSwitchChain();
    const int segment = switchTestSegment(kRate);
    const int total = segment * static_cast<int>(chain.size());
    const std::vector<float> input = modeSwitchTone(kRate, total);
    const auto requestsFor = [segment](const std::vector<int>& modes) {
        std::vector<ParameterRequest> requests;
        for (size_t k = 1; k < modes.size(); ++k)
        {
            const int mode = modes[k];
            requests.push_back({static_cast<int>(k) * segment, [mode](MultiCompDSP& dsp) { dsp.setMode(mode); }});
        }
        return requests;
    };
    std::vector<int> modes;
    for (const MultiCompMode mode : chain) modes.push_back(static_cast<int>(mode));
    const std::vector<ParameterRequest> requests = requestsFor(modes);
    struct Setting { const char* name; float sidechainHP; bool truePeak; };
    const Setting settings[] = {{"SC HP off", 0.0f, false}, {"SC HP 100 Hz", 100.0f, false},
                                {"True Peak on", 0.0f, true}};
    int kept = 0, changed = 0, changedNotQuiet = 0, rendersOff = 0;
    float worstClick = 0.0f, worstSettled = 0.0f;
    for (const Setting& setting : settings)
    {
        const float sidechainHP = setting.sidechainHP;
        const bool truePeak = setting.truePeak;
        const std::function<void(MultiCompDSP&)> setup = [sidechainHP, truePeak](MultiCompDSP& dsp) {
            dsp.setParameter(Parameter::SidechainHP, sidechainHP);
            dsp.setParameter(Parameter::TruePeakEnable, truePeak ? 1.0f : 0.0f);
        };
        std::array<std::vector<float>, duskaudio::kMultiCompModes> own;
        std::array<float, duskaudio::kMultiCompModes> ownStep{};
        std::array<int, duskaudio::kMultiCompModes> first{};   // the first mode of each mode's chain
        for (int mode = 0; mode < duskaudio::kMultiCompModes; ++mode)
        {
            own[static_cast<size_t>(mode)] = renderParameterRequests(
                kRate, kOversampling2xSetting, 256, static_cast<MultiCompMode>(mode), {}, input, -20.0f,
                ModeRenderHost::Plugin, ModeRenderPath::Listen, {}, setup);
            ownStep[static_cast<size_t>(mode)] = largestStepBetween(own[static_cast<size_t>(mode)], segment, total);
            first[static_cast<size_t>(mode)] = mode;
            for (int earlier = 0; earlier < mode; ++earlier)
                if (own[static_cast<size_t>(earlier)] == own[static_cast<size_t>(mode)])
                {
                    first[static_cast<size_t>(mode)] = earlier;
                    break;
                }
        }
        std::vector<int> firsts;
        for (const int mode : modes) firsts.push_back(first[static_cast<size_t>(mode)]);
        const std::vector<ParameterRequest> chainRequests = requestsFor(firsts);
        for (const int block : {32, 256})
        {
            const std::vector<float> out = renderParameterRequests(
                kRate, kOversampling2xSetting, block, chain.front(), requests, input, -20.0f, ModeRenderHost::Plugin,
                ModeRenderPath::Listen, {}, setup);
            const std::vector<float> byChain = renderParameterRequests(
                kRate, kOversampling2xSetting, block, static_cast<MultiCompMode>(firsts.front()), chainRequests, input,
                -20.0f, ModeRenderHost::Plugin, ModeRenderPath::Listen, {}, setup);
            int off = 0, runKept = 0, runChanged = 0;
            for (int n = 0; n < total; ++n)
                if (out[static_cast<size_t>(n)] != byChain[static_cast<size_t>(n)]) ++off;
            float runClick = 0.0f, runSettled = 0.0f;
            for (size_t k = 1; k < chain.size(); ++k)
            {
                const size_t from = static_cast<size_t>(chain[k - 1]), to = static_cast<size_t>(chain[k]);
                const int request = static_cast<int>(k) * segment;
                if (first[from] == first[to])
                {
                    ++runKept;
                    continue;
                }
                ++runChanged;
                if (!wentQuietBetween(out, request, request + segment / 2))
                {
                    ++changedNotQuiet;
                    std::printf("listen every switch: %-12s block %3d, %s>%s changes the chain, but never goes quiet\n",
                                setting.name, block, kModeSwitchModeNames[from], kModeSwitchModeNames[to]);
                }
                runClick = std::max(runClick, largestStepBetween(out, request, request + segment)
                    / std::max(ownStep[from], ownStep[to]));
                runSettled = std::max(runSettled, largestDifferenceBetween(out, own[to], request + segment / 2,
                                                                           request + segment));
            }
            std::printf("listen every switch: %-12s block %3d, %d switches keep the chain, %d change it: %d samples "
                        "off the chain's own render, click worst %.2fx, settled %.1e\n", setting.name, block, runKept,
                        runChanged, off, static_cast<double>(runClick), static_cast<double>(runSettled));
            rendersOff += off > 0 ? 1 : 0;
            kept += runKept;
            changed += runChanged;
            worstClick = std::max(worstClick, runClick);
            worstSettled = std::max(worstSettled, runSettled);
        }
    }
    require(kept > 0 && changed > 0, "the listen switch chain both keeps and changes the sidechain chain");
    require(rendersOff == 0, "with Listen on, Listen plays the chain the sidechain takes, through every mode switch");
    require(changedNotQuiet == 0, "with Listen on, a switch between sidechain chains fades Listen through silence");
    require(worstClick < kModeSwitchClickBound, "with Listen on, no mode switch clicks");
    require(worstSettled < kModeSwitchSettledTolerance, "with Listen on, every mode switch settles into the entered mode");
}

// A request that moves the latency while a switch's fade is under way arms the bypass and listen paths there. Where
// the Mix dry was already fading (into or out of Multiband at one latency), they took the dry fade's gain at once:
// bypassed, the output stepped from the input to about half of it in one sample (PR #344 review). Padded, 48 kHz 2x,
// host blocks of 32 and 256: VCA > Multiband (no lookahead: one latency, the Mix dry fades), retargeted k = 1, 12, 24,
// 36 and 47 samples into its 48-sample fade by Digital at Global Lookahead 5.3 ms (the latency moves). Bypassed: no step
// over kModeSwitchClickBound times the tone's own step, and then exactly the input delayed by Digital's latency. Listen
// on: no step over the bound times the larger of VCA's and Digital's own listen steps, and then Digital's own render.
void testLatencyPathsArmedMidFadeStartAtUnity()
{
    using duskaudio::MultiCompMode;
    using Parameter = MultiCompDSP::Parameter;
    constexpr double kRate = 48000.0;
    static constexpr float kLookaheadMs = 5.3f;   // static: lambdas below read it uncaptured (MSVC C3493)
    const int segment = switchTestSegment(kRate);
    const int request = segment, total = 3 * segment;
    const std::vector<float> input = modeSwitchTone(kRate, total);
    const float toneStep = largestStepBetween(input, 1, total);
    MultiCompDSP probe;
    probe.setHostLatencyPadding(true);
    probe.setOversampling(kOversampling2xSetting);
    probe.setMode(static_cast<int>(MultiCompMode::Digital));
    probe.setParameter(Parameter::GlobalLookahead, kLookaheadMs);
    probe.prepare(kRate, 256);
    const int digitalLatency = probe.getHostLatencySamples();
    const std::function<void(MultiCompDSP&)> atLookahead = [](MultiCompDSP& dsp) {
        dsp.setParameter(Parameter::GlobalLookahead, kLookaheadMs);
    };
    const std::vector<float> vcaListen = renderParameterRequests(
        kRate, kOversampling2xSetting, 256, MultiCompMode::VCA, {}, input, -20.0f, ModeRenderHost::Plugin,
        ModeRenderPath::Listen);
    const std::vector<float> digitalListen = renderParameterRequests(
        kRate, kOversampling2xSetting, 256, MultiCompMode::Digital, {}, input, -20.0f, ModeRenderHost::Plugin,
        ModeRenderPath::Listen, {}, atLookahead);
    const float listenStep = std::max(largestStepBetween(vcaListen, segment, total),
                                      largestStepBetween(digitalListen, segment, total));
    float worstBypassClick = 0.0f, worstListenClick = 0.0f, worstListenSettled = 0.0f;
    int bypassOff = 0;
    for (const int retarget : {1, 12, 24, 36, 47})
    {
        const std::vector<ParameterRequest> requests{
            {request, [](MultiCompDSP& dsp) { dsp.setMode(static_cast<int>(MultiCompMode::Multiband)); }},
            {request + retarget, [](MultiCompDSP& dsp) {
                dsp.setMode(static_cast<int>(MultiCompMode::Digital));
                dsp.setParameter(Parameter::GlobalLookahead, kLookaheadMs);
            }}};
        for (const int block : {32, 256})
        {
            const std::vector<float> bypassed = renderParameterRequests(
                kRate, kOversampling2xSetting, block, MultiCompMode::VCA, requests, input, -20.0f,
                ModeRenderHost::Plugin, ModeRenderPath::Bypass);
            const std::vector<float> listened = renderParameterRequests(
                kRate, kOversampling2xSetting, block, MultiCompMode::VCA, requests, input, -20.0f,
                ModeRenderHost::Plugin, ModeRenderPath::Listen);
            const float bypassClick = largestStepBetween(bypassed, request, total) / toneStep;
            const float listenClick = largestStepBetween(listened, request, total) / listenStep;
            const float listenSettled = largestDifferenceBetween(listened, digitalListen, request + segment, total);
            int off = 0;
            for (int n = request + segment; n < total; ++n)
                if (bypassed[static_cast<size_t>(n)] != input[static_cast<size_t>(n - digitalLatency)]) ++off;
            std::printf("latency retarget: block %3d, VCA>Multiband retargeted %2d samples in by Digital at %.1f ms: "
                        "bypassed step %.2fx, %d off; Listen step %.2fx, settled %.1e\n", block, retarget,
                        static_cast<double>(kLookaheadMs), static_cast<double>(bypassClick), off,
                        static_cast<double>(listenClick), static_cast<double>(listenSettled));
            worstBypassClick = std::max(worstBypassClick, bypassClick);
            worstListenClick = std::max(worstListenClick, listenClick);
            worstListenSettled = std::max(worstListenSettled, listenSettled);
            bypassOff += off;
        }
    }
    require(bypassOff == 0, "after a retargeted switch, a settled bypass is the input delayed by the entered latency");
    require(worstListenSettled < kModeSwitchSettledTolerance,
            "after a retargeted switch, Listen plays the entered mode's listen render");
    require(worstBypassClick < kModeSwitchClickBound,
            "a latency-moving request inside a Mix-only fade does not click bypassed");
    require(worstListenClick < kModeSwitchClickBound,
            "a latency-moving request inside a Mix-only fade does not click the listen path");
}

float renderMultibandTone(float mix, float frequency)
{
    MultiCompDSP dsp;
    dsp.prepare(48000.0, 256);
    dsp.setMode(static_cast<int>(duskaudio::MultiCompMode::Multiband));
    dsp.setParameter(MultiCompDSP::Parameter::MbMix, mix);
    dsp.setParameter(MultiCompDSP::Parameter::MbOutput, 0.0f);
    dsp.setParameter(MultiCompDSP::Parameter::Distortion, 0.0f);
    for (int band = 0; band < duskaudio::kMultiCompBands; ++band)
    {
        dsp.setMultibandParameter(band, MultiCompDSP::MultibandParameter::Threshold, 0.0f);
        dsp.setMultibandParameter(band, MultiCompDSP::MultibandParameter::Ratio, 1.0f);
    }
    std::vector<float> in(256), out(256);
    float sum = 0.0f;
    for (int block = 0; block < 200; ++block)
    {
        for (int i = 0; i < 256; ++i)
            in[static_cast<size_t>(i)] = 0.25f * std::sin(2.0f * kPi * frequency * static_cast<float>(block * 256 + i) / 48000.0f);
        const float* ip[] = {in.data()}; float* op[] = {out.data()};
        dsp.processBlock(ip, op, 1, 256);
        if (block == 199) for (float x : out) sum += x * x;
    }
    return std::sqrt(sum / 256.0f);
}

void testMultibandMixAlignment()
{
    float worstRippleDb = 0.0f;
    for (float frequency : {50.0f, 500.0f, 3000.0f, 10000.0f, 18000.0f})
    {
        const float fullWet = renderMultibandTone(100.0f, frequency);
        const float halfMix = renderMultibandTone(50.0f, frequency);
        const float ratio = halfMix / std::max(fullWet, 1.0e-9f);
        // A phase-misaligned dry path creates frequency-dependent combing. The
        // latency-aligned Phase-2 path must remain within 0.1 dB of full wet.
        worstRippleDb = std::max(worstRippleDb, std::abs(duskaudio::gainToDecibels(ratio)));
    }
    require(worstRippleDb < 0.1f, "multiband 50% mix has no comb ripple");
    std::printf("multiband mix alignment: max ripple %.5f dB\n", worstRippleDb);
}

struct StereoRms
{
    float left;
    float right;
};

StereoRms renderNeutralMultibandMidSide(float mix, bool autoMakeup)
{
    constexpr int blockSize = 256;
    MultiCompDSP dsp;
    dsp.setMode(static_cast<int>(duskaudio::MultiCompMode::Multiband));
    dsp.setParameter(MultiCompDSP::Parameter::StereoLinkMode, 1.0f);
    dsp.setParameter(MultiCompDSP::Parameter::MbMix, mix);
    dsp.setParameter(MultiCompDSP::Parameter::MbOutput, 0.0f);
    dsp.setParameter(MultiCompDSP::Parameter::Distortion, 0.0f);
    dsp.setParameter(MultiCompDSP::Parameter::NoiseEnable, 0.0f);
    dsp.setParameter(MultiCompDSP::Parameter::AutoMakeup, autoMakeup ? 1.0f : 0.0f);
    for (int band = 0; band < duskaudio::kMultiCompBands; ++band)
    {
        dsp.setMultibandParameter(band, MultiCompDSP::MultibandParameter::Threshold, 0.0f);
        dsp.setMultibandParameter(band, MultiCompDSP::MultibandParameter::Ratio, 1.0f);
        dsp.setMultibandParameter(band, MultiCompDSP::MultibandParameter::Makeup, 0.0f);
    }
    dsp.prepare(48000.0, blockSize);

    std::array<float, blockSize> inputLeft{}, inputRight{}, outputLeft{}, outputRight{};
    const float* input[] = {inputLeft.data(), inputRight.data()};
    float* output[] = {outputLeft.data(), outputRight.data()};
    double leftSum = 0.0, rightSum = 0.0;
    constexpr int totalBlocks = 240;
    constexpr int measuredBlocks = 16;
    for (int block = 0; block < totalBlocks; ++block)
    {
        for (int i = 0; i < blockSize; ++i)
        {
            const int sample = block * blockSize + i;
            inputLeft[static_cast<size_t>(i)] = 0.6f * std::sin(
                2.0f * kPi * 997.0f * static_cast<float>(sample) / 48000.0f);
            inputRight[static_cast<size_t>(i)] = 0.25f * std::sin(
                2.0f * kPi * 431.0f * static_cast<float>(sample) / 48000.0f);
        }
        dsp.processBlock(input, output, 2, blockSize);
        if (block >= totalBlocks - measuredBlocks)
            for (int i = 0; i < blockSize; ++i)
            {
                leftSum += static_cast<double>(outputLeft[static_cast<size_t>(i)])
                         * outputLeft[static_cast<size_t>(i)];
                rightSum += static_cast<double>(outputRight[static_cast<size_t>(i)])
                          * outputRight[static_cast<size_t>(i)];
            }
    }
    constexpr double measuredSamples = measuredBlocks * blockSize;
    return {static_cast<float>(std::sqrt(leftSum / measuredSamples)),
            static_cast<float>(std::sqrt(rightSum / measuredSamples))};
}

void testMultibandMidSideMixAndAutoMakeupDomains()
{
    const StereoRms fullWet = renderNeutralMultibandMidSide(100.0f, false);
    const StereoRms halfMix = renderNeutralMultibandMidSide(50.0f, false);
    const StereoRms autoMakeup = renderNeutralMultibandMidSide(100.0f, true);
    const float halfLeftDb = duskaudio::gainToDecibels(halfMix.left / std::max(fullWet.left, 1.0e-9f));
    const float halfRightDb = duskaudio::gainToDecibels(halfMix.right / std::max(fullWet.right, 1.0e-9f));
    const float fullCombined = std::sqrt((fullWet.left * fullWet.left + fullWet.right * fullWet.right) * 0.5f);
    const float autoCombined = std::sqrt((autoMakeup.left * autoMakeup.left + autoMakeup.right * autoMakeup.right) * 0.5f);
    const float autoShiftDb = duskaudio::gainToDecibels(autoCombined / std::max(fullCombined, 1.0e-9f));
    std::printf("multiband M/S domains: 50%% L %.4f dB R %.4f dB vs wet; auto-makeup %.4f dB\n",
                halfLeftDb, halfRightDb, autoShiftDb);
    require(std::abs(halfLeftDb) < 0.15f && std::abs(halfRightDb) < 0.15f
                && std::abs(autoShiftDb) < 0.25f,
            "multiband M/S mix and auto-makeup use an L/R split-dry reference");
}

float renderSidechainEqGR(float highGain)
{
    MultiCompDSP dsp;
    dsp.prepare(48000.0, 256);
    dsp.setMode(static_cast<int>(duskaudio::MultiCompMode::Digital));
    dsp.setParameter(MultiCompDSP::Parameter::DigitalThreshold, -30.0f);
    dsp.setParameter(MultiCompDSP::Parameter::DigitalRatio, 10.0f);
    dsp.setParameter(MultiCompDSP::Parameter::ExternalSidechain, 1.0f);
    dsp.setParameter(MultiCompDSP::Parameter::SidechainHP, 0.0f);
    dsp.setParameter(MultiCompDSP::Parameter::ScHighFreq, 8000.0f);
    dsp.setParameter(MultiCompDSP::Parameter::ScHighGain, highGain);
    std::vector<float> input(256, 0.02f), sidechain(256), output(256);
    float gr = 0.0f;
    for (int block = 0; block < 120; ++block)
    {
        for (int i = 0; i < 256; ++i)
            sidechain[static_cast<size_t>(i)] = 0.25f * std::sin(2.0f * kPi * 12000.0f * static_cast<float>(block * 256 + i) / 48000.0f);
        const float* ip[] = {input.data()}; const float* sc[] = {sidechain.data()}; float* op[] = {output.data()};
        dsp.processBlockExternal(ip, sc, op, 1, 256);
        if (block == 119) gr = dsp.getGainReduction();
    }
    return gr;
}

void testSidechainEq()
{
    const float flat = renderSidechainEqGR(0.0f);
    const float boosted = renderSidechainEqGR(12.0f);
    require(std::isfinite(flat) && std::isfinite(boosted), "sidechain EQ meter finite");
    require(boosted < flat - 0.2f, "sidechain high shelf increases HF compression");
    std::printf("sidechain EQ: GR %.4f dB -> %.4f dB with +12 dB HF shelf\n", flat, boosted);
}

// The RBJ S = 1 low shelf the sidechain EQ implements, designed and evaluated in long double: its gain (dB) at `hz`.
double exactSidechainLowShelfDb(double fs, double corner, double gainDb, double hz)
{
    const long double pi = 3.141592653589793238462643383279502884L;
    const long double A = std::pow(10.0L, static_cast<long double>(gainDb) / 40.0L);
    const long double w0 = 2.0L * pi * corner / fs;
    const long double c = std::cos(w0), q = 2.0L * std::sqrt(A) * 0.5L * std::sin(w0) * std::sqrt(2.0L);
    const long double b0 = A * ((A + 1) - (A - 1) * c + q), b1 = 2 * A * ((A - 1) - (A + 1) * c);
    const long double b2 = A * ((A + 1) - (A - 1) * c - q), a0 = (A + 1) + (A - 1) * c + q;
    const long double a1 = -2 * ((A - 1) + (A + 1) * c), a2 = (A + 1) + (A - 1) * c - q;
    const long double w = 2.0L * pi * hz / fs;
    const long double nr = b0 + b1 * std::cos(w) + b2 * std::cos(2 * w), ni = -(b1 * std::sin(w) + b2 * std::sin(2 * w));
    const long double dr = a0 + a1 * std::cos(w) + a2 * std::cos(2 * w), di = -(a1 * std::sin(w) + a2 * std::sin(2 * w));
    return static_cast<double>(10.0L * std::log10((nr * nr + ni * ni) / (dr * dr + di * di)));
}

// The FET factory presets set the dials their names call for (2026-11-06). Their attack and release are knob positions
// in the legacy plain domains, read through the DSP's own laws; copied as times from the JUCE table, every one of them
// sat at about Attack 2 and Release 1 to 2, the slow end (Room Nuke at Release 1.6, EDM Pump at 2.1).
void testFetPresetsSetTheirDials()
{
    struct Dials { const char* name; float attack, release; };
    constexpr std::array<Dials, 6> expected{{{"Vocal Presence", 3.0f, 7.0f}, {"Modern Pop Control", 4.0f, 5.0f},
                                             {"Room Nuke (FET All)", 6.0f, 7.0f}, {"Rock Bass Anchor", 3.0f, 4.0f},
                                             {"Funk Rhythm Guitar", 4.0f, 7.0f}, {"EDM Pump (115-130 BPM)", 6.0f, 4.0f}}};
    int fetPresets = 0;
    for (const auto& preset : duskaudio::kMultiCompPresets)
    {
        if (preset.mode != 1 && preset.mode != 4) continue;
        ++fetPresets;
        const auto found = std::find_if(expected.begin(), expected.end(),
                                        [&](const Dials& d) { return std::strcmp(d.name, preset.name) == 0; });
        require(found != expected.end(), "every FET factory preset has its dials pinned");
        const float attack = 1.0f + 6.0f * duskaudio::fetAttackPositionFromMilliseconds(preset.attack);
        const float release = 1.0f + 6.0f * duskaudio::fetReleasePositionFromMilliseconds(preset.release);
        std::printf("FET preset %-24s Attack %.3f (want %.0f)  Release %.3f (want %.0f)\n", preset.name,
                    static_cast<double>(attack), static_cast<double>(found->attack), static_cast<double>(release),
                    static_cast<double>(found->release));
        require(std::abs(attack - found->attack) < 1e-3f && std::abs(release - found->release) < 1e-3f,
                "a FET factory preset sets the Attack and Release dials its name calls for");
    }
    require(fetPresets == static_cast<int>(expected.size()), "the six FET factory presets are all checked");
}

// The sidechain EQ's low shelf holds its own response at every rate it is designed at: the host rate here, Bus's mode
// rate (host x oversampling, to 768 kHz) in testBusSidechainLowShelfAtEveryModeRate. Its corner sits far below those
// rates, where a float design and float coefficients cannot hold the plateau: measured off its response by 0.03 dB at
// 48 kHz, 0.17 at 192, 0.77 at 384 and 8.9 at 768 (designed in double and rounded to float: 0.56 and 3.98 dB). With
// the double section the EQ holds it within 1.2e-6 dB (most of it the 0 dB float high shelf at 48 kHz, whose b0 is
// one float step below 1); the bound is 1e-3 dB. Also: processPair is process(), bit for bit.
void testSidechainLowShelfHoldsItsResponse()
{
    struct Setting { float corner, gainDb; };
    constexpr std::array<Setting, 6> settings{{{60.0f, 12.0f}, {60.0f, -12.0f}, {100.0f, 6.0f},
                                               {120.0f, -6.0f}, {250.0f, 12.0f}, {500.0f, -12.0f}}};
    constexpr double kToneHz = 20.0, kBoundDb = 1.0e-3;
    double worst = 0.0;
    for (double rate : {48000.0, 96000.0, 192000.0, 384000.0, 768000.0})
    {
        double rateWorst = 0.0;
        for (const auto& setting : settings)
        {
            duskaudio::MultiCompSidechainEQ eq;
            eq.prepare(rate);
            eq.setLowShelf(setting.corner, setting.gainDb);   // the high shelf stays at its 0 dB default
            const int settle = static_cast<int>(rate), measure = static_cast<int>(rate * 0.5);
            double inPower = 0.0, outPower = 0.0;
            for (int n = 0; n < settle + measure; ++n)
            {
                const float x = static_cast<float>(0.25 * std::sin(2.0 * 3.14159265358979323846 * kToneHz * n / rate));
                const float y = eq.process(x);
                if (n < settle) continue;
                inPower += static_cast<double>(x) * x;
                outPower += static_cast<double>(y) * y;
            }
            const double error = 10.0 * std::log10(outPower / inPower)
                - exactSidechainLowShelfDb(rate, setting.corner, setting.gainDb, kToneHz);
            // A response that is not finite is infinitely far off: std::max would drop a NaN and pass it.
            rateWorst = std::isfinite(error) ? std::max(rateWorst, std::abs(error))
                                             : std::numeric_limits<double>::infinity();
        }
        worst = std::max(worst, rateWorst);
        std::printf("sidechain low shelf: %6.0f Hz worst |gain - designed| at %.0f Hz %.3e dB\n", rate, kToneHz,
                    rateWorst);
    }
    require(worst < kBoundDb, "the sidechain EQ's low shelf holds its designed response at every rate to 768 kHz");

    // The stereo block path against the per-channel one, with both shelves away from 0 dB.
    std::array<duskaudio::MultiCompSidechainEQ, 2> pair, single;
    for (auto* eqs : {&pair, &single})
        for (auto& eq : *eqs)
        {
            eq.prepare(48000.0);
            eq.setLowShelf(150.0f, -9.0f);
            eq.setHighShelf(5000.0f, 6.0f);
        }
    constexpr int kBlock = 61, kBlocks = 40;
    std::array<float, kBlock> left{}, right{};
    bool identical = true;
    for (int block = 0; block < kBlocks; ++block)
    {
        for (int i = 0; i < kBlock; ++i)
        {
            const double t = static_cast<double>(block * kBlock + i) / 48000.0;
            left[static_cast<size_t>(i)] = static_cast<float>(0.4 * std::sin(2.0 * 3.14159265358979323846 * 90.0 * t)
                + 0.1 * std::sin(2.0 * 3.14159265358979323846 * 7000.0 * t));
            right[static_cast<size_t>(i)] = static_cast<float>(0.3 * std::sin(2.0 * 3.14159265358979323846 * 210.0 * t));
        }
        std::array<float, kBlock> pairLeft = left, pairRight = right;
        duskaudio::MultiCompSidechainEQ::processPair(pair[0], pair[1], pairLeft.data(), pairRight.data(), kBlock);
        for (int i = 0; i < kBlock; ++i)
        {
            const float l = single[0].process(left[static_cast<size_t>(i)]);
            const float r = single[1].process(right[static_cast<size_t>(i)]);
            identical = identical && std::memcmp(&l, &pairLeft[static_cast<size_t>(i)], sizeof l) == 0
                && std::memcmp(&r, &pairRight[static_cast<size_t>(i)], sizeof r) == 0;
        }
    }
    require(identical, "the sidechain EQ's stereo block path is its per-channel path, bit for bit");
    std::printf("sidechain low shelf: worst %.3e dB (bound %.0e); stereo block path bit-identical\n", worst, kBoundDb);
}

// The sidechain EQ's high shelf against the analogue S = 1 shelf it stands for, up to 20 kHz: a bilinear one is
// squeezed against Nyquist, 3.6 dB off with its corner at 16 kHz in a 44.1 kHz session.
void testSidechainHighShelfHoldsItsResponse()
{
    constexpr double pi = 3.14159265358979323846, kBoundDb = 1.3;
    const auto analogueDb = [](double corner, double gainDb, double hz) {
        const double A = std::pow(10.0, gainDb / 40.0), x = hz / corner, middle = 2.0 * A * x * x;
        const double top = (1.0 - A * x * x) * (1.0 - A * x * x) + middle, bottom = (A - x * x) * (A - x * x) + middle;
        return 10.0 * std::log10(A * A * top / bottom);
    };
    double worst = 0.0;
    for (const double rate : {44100.0, 48000.0, 96000.0, 192000.0, 768000.0})
    {
        double rateWorst = 0.0;
        for (const float corner : {2000.0f, 8000.0f, 16000.0f})
            for (const float gainDb : {12.0f, -12.0f})
                for (const double hz : {200.0, 2000.0, 5000.0, 10000.0, 15000.0, 20000.0})
                {
                    duskaudio::MultiCompSidechainEQ eq;
                    eq.prepare(rate);
                    eq.setHighShelf(corner, gainDb);   // the low shelf stays at its 0 dB default
                    const int settle = static_cast<int>(rate * 0.01), measure = static_cast<int>(rate * 0.1);
                    double inPower = 0.0, outPower = 0.0;
                    for (int n = 0; n < settle + measure; ++n)
                    {
                        const float x = static_cast<float>(0.25 * std::sin(2.0 * pi * hz * n / rate + 0.3));
                        const float y = eq.process(x);
                        if (n < settle) continue;
                        inPower += static_cast<double>(x) * x;
                        outPower += static_cast<double>(y) * y;
                    }
                    const double error = 10.0 * std::log10(outPower / inPower) - analogueDb(corner, gainDb, hz);
                    rateWorst = std::isfinite(error) ? std::max(rateWorst, std::abs(error))
                                                     : std::numeric_limits<double>::infinity();
                }
        worst = std::max(worst, rateWorst);
        std::printf("sidechain high shelf: %6.0f Hz worst %.3f dB off the analogue shelf\n", rate, rateWorst);
    }
    require(worst < kBoundDb, "the sidechain EQ's high shelf holds its response up to 20 kHz at every rate");
}

// Bus's own sidechain shelves run at the mode rate, in its feedback detector. The low shelf's effect on a 30 Hz tone
// (the output level at +/-12 dB re the same render at 0 dB, where the shelf is bypassed) must not depend on the mode
// rate it runs at: 48 kHz (48 kHz Off) and 192 / 384 / 768 kHz (192 kHz Off / 2x / 4x). The 0 dB renders themselves
// span 0.007 dB over those rates, the BUS law's own rate dependence; a shelf that holds its gain adds nothing to it
// (measured: 0.007 dB at +12, 0.006 at -12). The float shelf moved the +12 dB effect from -10.28 dB at 48 kHz to
// -10.70 at 384 and -4.27 at 768. Bound: 0.02 dB. The spread alone passes a shelf that never runs (every effect 0),
// so each effect must also move the level the way its gain asks, by at least kShelfActsDb: the shelf moves it by
// about 10 dB, and only a shelf that does not act falls under 1.
// The high shelf's 16 kHz corner on a 20 kHz tone, which moves the level by about 7.5 dB: a bilinear shelf at 48 kHz
// was up to 2.8 dB off the effect it has at 768 kHz, the matched one 0.9 dB.
void checkBusSidechainShelfAtEveryModeRate(const char* name, MultiCompDSP::Parameter frequency,
                                           MultiCompDSP::Parameter gain, float cornerHz, double toneHz, double kBoundDb)
{
    constexpr double kShelfActsDb = 1.0;
    using Parameter = MultiCompDSP::Parameter;
    const auto levelDb = [=](double rate, int setting, float shelfGainDb) {
        constexpr int kBlock = 512;
        MultiCompDSP dsp;
        dsp.setMode(static_cast<int>(duskaudio::MultiCompMode::Bus));
        dsp.setOversampling(setting);
        dsp.setMix(100.0f);
        dsp.setParameter(Parameter::AutoMakeup, 0.0f);
        dsp.setParameter(Parameter::SidechainHP, 0.0f);
        configureStrongCompression(dsp, static_cast<int>(duskaudio::MultiCompMode::Bus));
        dsp.setParameter(frequency, cornerHz);
        dsp.setParameter(gain, shelfGainDb);
        dsp.prepare(rate, kBlock);
        const int total = static_cast<int>(rate * 1.5), measureFrom = static_cast<int>(rate);
        std::array<float, kBlock> input{}, output{};
        const float* in[] = {input.data()};
        float* out[] = {output.data()};
        double inPower = 0.0, outPower = 0.0;
        for (int start = 0; start < total; start += kBlock)
        {
            const int n = std::min(kBlock, total - start);
            for (int i = 0; i < n; ++i)
                input[static_cast<size_t>(i)] = static_cast<float>(
                    0.25 * std::sin(2.0 * 3.14159265358979323846 * toneHz * (start + i) / rate));
            dsp.processBlock(in, out, 1, n);
            for (int i = 0; i < n; ++i)
                if (start + i >= measureFrom)
                {
                    inPower += static_cast<double>(input[static_cast<size_t>(i)]) * input[static_cast<size_t>(i)];
                    outPower += static_cast<double>(output[static_cast<size_t>(i)]) * output[static_cast<size_t>(i)];
                }
        }
        return 10.0 * std::log10(outPower / inPower);
    };
    struct ModeRate { double hostRate; int setting; };
    constexpr std::array<ModeRate, 4> modeRates{{{48000.0, kOversamplingOffSetting}, {192000.0, kOversamplingOffSetting},
                                                {192000.0, kOversampling2xSetting}, {192000.0, kOversampling4xSetting}}};
    int idle = 0;
    for (float gainDb : {12.0f, -12.0f})
    {
        double lowest = 1.0e9, highest = -1.0e9;
        for (const auto& modeRate : modeRates)
        {
            const double effect = levelDb(modeRate.hostRate, modeRate.setting, gainDb)
                - levelDb(modeRate.hostRate, modeRate.setting, 0.0f);
            const int factor = modeRate.setting == kOversampling4xSetting ? 4
                : modeRate.setting == kOversampling2xSetting ? 2 : 1;
            // A boost into the detector compresses the tone harder (the level falls), a cut softer.
            const bool acts = gainDb > 0.0f ? effect <= -kShelfActsDb : effect >= kShelfActsDb;
            if (!acts) ++idle;
            std::printf("bus sidechain %s shelf %+.0f dB @ %.0f Hz: mode rate %6.0f Hz, %.0f Hz level %+.4f dB re 0 dB%s\n",
                        name, static_cast<double>(gainDb), static_cast<double>(cornerHz), modeRate.hostRate * factor, toneHz,
                        effect, acts ? "" : " (the shelf does not act)");
            lowest = std::min(lowest, effect);
            highest = std::max(highest, effect);
        }
        std::printf("bus sidechain %s shelf %+.0f dB: spread over the mode rates %.4f dB (bound %.2f)\n",
                    name, static_cast<double>(gainDb), highest - lowest, kBoundDb);
        require(highest - lowest < kBoundDb, "Bus's sidechain shelves act the same at every mode rate to 768 kHz");
    }
    require(idle == 0, "Bus's sidechain shelves move the level the way their gain asks at every mode rate");
}

void testBusSidechainLowShelfAtEveryModeRate()
{
    checkBusSidechainShelfAtEveryModeRate("low", MultiCompDSP::Parameter::ScLowFreq, MultiCompDSP::Parameter::ScLowGain,
                                          60.0f, 30.0, 0.02);
}

void testBusSidechainHighShelfAtEveryModeRate()
{
    checkBusSidechainShelfAtEveryModeRate("high", MultiCompDSP::Parameter::ScHighFreq, MultiCompDSP::Parameter::ScHighGain,
                                          16000.0f, 20000.0, 1.0);
}

// The host sees one latency in every mode: each block's output is padded to the
// deepest mode's latency, so switching modes never moves PDC (VST3 and CLAP hosts
// restarted the plugin on every change, AU hosts never heard of one). Bypass
// emits the latency-aligned input, so the padded output must be exactly the
// input delayed by the reported latency.
void testHostLatencyIsConstantAcrossModes()
{
    constexpr int kBlock = 256;
    for (const double sampleRate : {48000.0, 96000.0})
    {
        for (const float digitalLookaheadMs : {0.0f, 2.0f})
        {
            int expected = -1;
            for (int mode = 0; mode < 8; ++mode)
            {
                MultiCompDSP dsp;
                dsp.setHostLatencyPadding(true);   // as the plugin runs it
                dsp.setParameter(MultiCompDSP::Parameter::Oversampling, sampleRate > 50000.0 ? 2.0f : 1.0f);
                dsp.prepare(sampleRate, kBlock);
                dsp.setMode(mode);
                dsp.setParameter(MultiCompDSP::Parameter::DigitalLookahead, digitalLookaheadMs);
                dsp.setBypass(true);
                const int host = dsp.getHostLatencySamples();
                if (mode != 6 && expected < 0) expected = host;
                const int lookahead = mode == 6
                    ? static_cast<int>(std::round(digitalLookaheadMs * 0.001f * static_cast<float>(sampleRate))) : 0;
                std::printf("host latency: %.0f Hz lookahead %.0f ms mode %d core %d padding %d host %d\n",
                            sampleRate, static_cast<double>(digitalLookaheadMs), mode,
                            dsp.getLatencySamples(), host - dsp.getLatencySamples(), host);
                require(host == expected + lookahead,
                        "every mode reports the same host latency, plus Digital's own lookahead");

                std::vector<float> input, output;
                std::array<float, kBlock> left{}, outLeft{}, outRight{};
                const float* in[] = {left.data(), left.data()};
                float* out[] = {outLeft.data(), outRight.data()};
                for (int block = 0; block < 200; ++block)
                {
                    for (int i = 0; i < kBlock; ++i)
                    {
                        const int n = block * kBlock + i;
                        left[static_cast<size_t>(i)] = 0.25f * std::sin(0.031f * static_cast<float>(n))
                            + 0.1f * std::sin(0.0071f * static_cast<float>(n));
                    }
                    dsp.processBlock(in, out, 2, kBlock);
                    input.insert(input.end(), left.begin(), left.end());
                    output.insert(output.end(), outLeft.begin(), outLeft.end());
                }
                bool aligned = true;
                for (size_t n = static_cast<size_t>(sampleRate * 0.5); n < output.size() && aligned; ++n)
                    aligned = output[n] == input[n - static_cast<size_t>(host)];
                require(aligned, "bypassed output is the input delayed by exactly the host latency");
            }
        }
    }
}

// The stereo input of the host latency tests below: noise from an LCG, so every platform renders the same samples,
// with the right channel half the left plus noise of its own, so that link M/S carries both a mid and a side.
void fillHostLatencyNoise(std::vector<float>& left, std::vector<float>& right)
{
    uint32_t seed = 0x2545f4u;
    const auto next = [&seed] {
        seed = seed * 1664525u + 1013904223u;
        return static_cast<float>(seed >> 8) / 8388608.0f - 1.0f;
    };
    for (size_t n = 0; n < left.size() && n < right.size(); ++n)
    {
        left[n] = 0.3f * next();
        right[n] = 0.5f * left[n] + 0.15f * next();
    }
}

// `left` and `right` through `dsp` in host blocks on a fixed grid of `block` samples; returns both output channels.
// A request for `switchMode` at sample `switchAt` (none if negative) splits the block it falls in, as a host with
// sample-accurate automation does.
std::array<std::vector<float>, 2> renderHostLatencyStereo(MultiCompDSP& dsp, const std::vector<float>& left,
                                                          const std::vector<float>& right, int block,
                                                          int switchAt = -1, int switchMode = 0)
{
    const int total = static_cast<int>(std::min(left.size(), right.size()));
    std::array<std::vector<float>, 2> out{{std::vector<float>(static_cast<size_t>(total)),
                                            std::vector<float>(static_cast<size_t>(total))}};
    for (int position = 0; position < total;)
    {
        if (position == switchAt) dsp.setMode(switchMode);
        int count = std::min(block - position % block, total - position);
        if (switchAt > position) count = std::min(count, switchAt - position);
        const float* inputs[] = {left.data() + position, right.data() + position};
        float* outputs[] = {out[0].data() + position, out[1].data() + position};
        dsp.processBlock(inputs, outputs, 2, count);
        position += count;
    }
    return out;
}

// Padded, Multiband's dry is its crossover's split-band sum, built after the dry delay line, so it gets the wet
// path's padding in a pad of its own, which the other modes keep fed with their dry input. Left unpadded, the sum
// met the padded wet a padding apart below MB Mix 100 %: a comb, its first notch at fs / (2 * 73), 329 Hz at
// 48 kHz. With auto makeup off (its measurement windows stay put while the signals it measures move by the padding)
// nothing else in Multiband depends on the padding, so the padded output must be the unpadded one delayed by the
// padding exactly, silent before it, on both channels: at MB Mix 50 % (100 %, the wet alone, is the control),
// compressing (every band 4:1 from -30 dB) and at 1:1, link L/R and M/S, at 48 and 96 kHz. Entering Multiband
// mid-block from VCA with Mix and MB Mix at 0 (the dry alone; noise off, which would add to it): the dry changes
// signal there, from the input delayed to the host latency to the split-band sum, so the switch duck fades it out
// first (switchDuckDryMix, since 2026-11-05; until then the plain dry ran on through the pad and the sum was
// spliced onto it a padding after the switch). The output must be exactly the delayed input up to the request,
// then only that input attenuated (0 <= gain <= 1, never another signal) until it is silent, go silent for the
// duck's mute (the sum arrives inside it: the pad plays what VCA fed it, which in link M/S holds only if the sum is
// decoded to L/R, the domain it is fed in, before its pad), and step at most kModeSwitchClickBound times the
// input's own largest step from the request on.
void testMultibandDryPaddedToHostLatency()
{
    using duskaudio::MultiCompMode;
    using Parameter = MultiCompDSP::Parameter;
    constexpr int kBlock = 256;
    const auto configure = [](MultiCompDSP& dsp, bool padded, float ratio, int linkMode) {
        dsp.setHostLatencyPadding(padded);
        dsp.setParameter(Parameter::NoiseEnable, 0.0f);
        dsp.setParameter(Parameter::AutoMakeup, 0.0f);
        dsp.setParameter(Parameter::StereoLinkMode, static_cast<float>(linkMode));
        for (int band = 0; band < duskaudio::kMultiCompBands; ++band)
        {
            dsp.setMultibandParameter(band, MultiCompDSP::MultibandParameter::Threshold, -30.0f);
            dsp.setMultibandParameter(band, MultiCompDSP::MultibandParameter::Ratio, ratio);
        }
    };
    int steadyOff = 0, entryOff = 0;
    // The 4:1 render that compressed least (its deepest band reduction over the last block), and the quietest
    // unpadded output peak: the exact match below must not be one of silence.
    float weakestCompressionDb = -std::numeric_limits<float>::infinity();
    float quietestPeak = std::numeric_limits<float>::infinity();
    // Entering Multiband: the furthest the settled dry is from Multiband's own render, and that render's quietest
    // channel peak.
    float worstEntrySettled = 0.0f, quietestEntryReference = std::numeric_limits<float>::infinity();
    for (const double sampleRate : {48000.0, 96000.0})
    {
        const size_t total = static_cast<size_t>(sampleRate * 0.1);
        std::vector<float> left(total), right(total);
        fillHostLatencyNoise(left, right);
        for (const float mbMix : {50.0f, 100.0f})
            for (const float ratio : {4.0f, 1.0f})
                for (const int linkMode : {0, 1})
                {
                    std::array<std::array<std::vector<float>, 2>, 2> out;   // unpadded, padded
                    int padding = 0;
                    float reductionDb = 0.0f;
                    for (const bool padded : {false, true})
                    {
                        MultiCompDSP dsp;
                        configure(dsp, padded, ratio, linkMode);
                        dsp.setMode(static_cast<int>(MultiCompMode::Multiband));
                        dsp.setParameter(Parameter::MbMix, mbMix);
                        dsp.prepare(sampleRate, kBlock);
                        out[padded ? 1 : 0] = renderHostLatencyStereo(dsp, left, right, kBlock);
                        if (padded) padding = dsp.getMaximumLatencyPaddingSamples();
                        else reductionDb = dsp.getGainReduction();
                    }
                    if (ratio > 1.0f) weakestCompressionDb = std::max(weakestCompressionDb, reductionDb);
                    int off = 0;
                    float worst = 0.0f, peak = 0.0f;
                    for (size_t ch = 0; ch < 2; ++ch)
                        for (size_t n = 0; n < total; ++n)
                        {
                            const float expected = n < static_cast<size_t>(padding)
                                ? 0.0f : out[0][ch][n - static_cast<size_t>(padding)];
                            if (out[1][ch][n] != expected) ++off;
                            worst = std::max(worst, std::abs(out[1][ch][n] - expected));
                            peak = std::max(peak, std::abs(out[0][ch][n]));
                        }
                    quietestPeak = std::min(quietestPeak, peak);
                    std::printf("host latency: %.0f kHz Multiband MB Mix %3.0f%% %.0f:1 (GR %5.1f dB) link %s padded "
                                "by %d: %d samples off the unpadded output delayed, worst %.3g\n",
                                sampleRate / 1000.0, static_cast<double>(mbMix), static_cast<double>(ratio),
                                static_cast<double>(reductionDb), linkMode == 1 ? "M/S" : "L/R", padding, off,
                                static_cast<double>(worst));
                    steadyOff += off;
                }
        for (const int linkMode : {0, 1})
        {
            MultiCompDSP dsp;
            configure(dsp, true, 4.0f, linkMode);
            dsp.setMode(static_cast<int>(MultiCompMode::VCA));
            dsp.setMix(0.0f);
            dsp.setParameter(Parameter::MbMix, 0.0f);
            dsp.prepare(sampleRate, kBlock);
            const int hostLatency = dsp.getHostLatencySamples();
            const auto out = renderHostLatencyStereo(dsp, left, right, kBlock, kModeSwitchSegment,
                                                     static_cast<int>(MultiCompMode::Multiband));
            const size_t request = static_cast<size_t>(kModeSwitchSegment);
            int off = 0;
            bool silent = true;
            float worstStep = 0.0f, inputStep = 0.0f;
            for (size_t ch = 0; ch < 2; ++ch)
            {
                const std::vector<float>& input = ch == 0 ? left : right;
                const auto delayed = [&](size_t n) {
                    return n < static_cast<size_t>(hostLatency) ? 0.0f : input[n - static_cast<size_t>(hostLatency)];
                };
                size_t quietRun = 0, n = 0;
                for (; n < request; ++n)
                    if (out[ch][n] != delayed(n)) ++off;
                for (; n < total && quietRun < 32; ++n)
                {
                    const float x = delayed(n), y = out[ch][n];
                    if (y * x < 0.0f || std::abs(y) > std::abs(x)) ++off;   // the delayed input, attenuated
                    quietRun = y == 0.0f ? quietRun + 1 : 0;
                }
                silent = silent && quietRun >= 32;   // every channel
                for (size_t m = request; m < total; ++m)
                {
                    worstStep = std::max(worstStep, std::abs(out[ch][m] - out[ch][m - 1]));
                    inputStep = std::max(inputStep, std::abs(delayed(m) - delayed(m - 1)));
                }
            }
            if (!silent) ++off;
            const float click = worstStep / std::max(inputStep, 1.0e-9f);
            if (click >= kModeSwitchClickBound) ++off;
            std::printf("host latency: %.0f kHz VCA>Multiband at sample %d, Mix 0, link %s: %d samples off the input "
                        "delayed by the host latency (%d), then faded%s; step %.2fx the input's\n",
                        sampleRate / 1000.0, kModeSwitchSegment, linkMode == 1 ? "M/S" : "L/R", off, hostLatency,
                        silent ? " to silence" : ", NEVER silent", static_cast<double>(click));
            entryOff += off;
            // The dry fades back in after the switch: over the second half after the request, both channels play what
            // Multiband alone plays (the same input, Mix and MB Mix at 0, padded) to kModeSwitchSettledTolerance, and
            // that render carries signal on both. A dry left muted had no step left to fail the checks above.
            MultiCompDSP alone;
            configure(alone, true, 4.0f, linkMode);
            alone.setMode(static_cast<int>(MultiCompMode::Multiband));
            alone.setMix(0.0f);
            alone.setParameter(Parameter::MbMix, 0.0f);
            alone.prepare(sampleRate, kBlock);
            const auto multiband = renderHostLatencyStereo(alone, left, right, kBlock);
            const int settledFrom = (static_cast<int>(request) + static_cast<int>(total)) / 2;
            float settled = 0.0f, alonePeak = std::numeric_limits<float>::infinity();
            for (size_t ch = 0; ch < 2; ++ch)
            {
                settled = std::max(settled, largestDifferenceBetween(out[ch], multiband[ch], settledFrom,
                                                                     static_cast<int>(total)));
                alonePeak = std::min(alonePeak, peakBetween(multiband[ch], settledFrom, static_cast<int>(total)));
            }
            std::printf("host latency: %.0f kHz VCA>Multiband, Mix 0, link %s: settled %.1e off Multiband's own render "
                        "(its quieter channel peaks %.2f)\n", sampleRate / 1000.0, linkMode == 1 ? "M/S" : "L/R",
                        static_cast<double>(settled), static_cast<double>(alonePeak));
            worstEntrySettled = std::max(worstEntrySettled, settled);
            quietestEntryReference = std::min(quietestEntryReference, alonePeak);
        }
    }
    require(weakestCompressionDb < -1.0f && quietestPeak > 0.05f,
            "the Multiband renders carry signal, and 4:1 compresses");
    require(steadyOff == 0,
            "padded, Multiband's output is its unpadded output delayed by the padding, at every MB Mix");
    require(entryOff == 0,
            "padded, entering Multiband holds the dry at the host latency, then fades it out before the split-band sum");
    require(quietestEntryReference > 0.05f, "Multiband's own Mix 0 render carries signal on both channels");
    require(worstEntrySettled < kModeSwitchSettledTolerance,
            "padded, entering Multiband at Mix 0 fades the split-band sum back in on both channels");
    std::printf("host latency: padded Multiband is its unpadded output delayed exactly (output peaks %.2f or more, "
                "4:1 reducing %.1f dB or more)\n",
                static_cast<double>(quietestPeak), static_cast<double>(-weakestCompressionDb));
}

// A VCA block in mono clears what the absent right channel held, so a later stereo block starts it from rest. That
// clear left out the latency pads: padded, the right channel replayed stale wet on its return to stereo, for the VCA
// padding (6 samples at 48 kHz), and for Multiband's (73) when it returned in Multiband, whose dry pad, fed by VCA,
// holds stale input the same way. A loud right channel in stereo, then mono, then stereo silence, at Mix and MB Mix
// 50 % (wet and dry both heard, and no mix ramp at the switch), back in VCA and in Multiband: the right channel must
// be exactly silent, padded and, as the control, unpadded.
void testVcaMonoToStereoClearsLatencyPads()
{
    using duskaudio::MultiCompMode;
    using Parameter = MultiCompDSP::Parameter;
    constexpr int kBlock = 256;
    int notSilent = 0;
    float quietestBefore = std::numeric_limits<float>::infinity();   // the right channel's peak before mono
    for (const bool padded : {false, true})
        for (const MultiCompMode stereoMode : {MultiCompMode::VCA, MultiCompMode::Multiband})
        {
            MultiCompDSP dsp;
            dsp.setHostLatencyPadding(padded);
            dsp.setMode(static_cast<int>(MultiCompMode::VCA));
            dsp.setMix(50.0f);
            dsp.setParameter(Parameter::MbMix, 50.0f);
            dsp.setParameter(Parameter::NoiseEnable, 0.0f);
            dsp.prepare(48000.0, kBlock);
            std::array<float, kBlock> left{}, right{}, outLeft{}, outRight{};
            const float* in[] = {left.data(), right.data()};
            float* out[] = {outLeft.data(), outRight.data()};
            for (int block = 0; block < 20; ++block)
            {
                for (int i = 0; i < kBlock; ++i)
                    right[static_cast<size_t>(i)] = 0.8f * std::sin(0.05f * static_cast<float>(block * kBlock + i));
                dsp.processBlock(in, out, 2, kBlock);
            }
            float before = 0.0f;
            for (const float sample : outRight) before = std::max(before, std::abs(sample));
            quietestBefore = std::min(quietestBefore, before);
            right.fill(0.0f);
            for (int block = 0; block < 4; ++block)
                dsp.processBlock(in, out, 1, kBlock);
            dsp.setMode(static_cast<int>(stereoMode));
            int stale = 0;
            float peak = 0.0f;
            for (int block = 0; block < 2; ++block)
            {
                dsp.processBlock(in, out, 2, kBlock);
                for (const float sample : outRight)
                {
                    if (sample != 0.0f) ++stale;
                    peak = std::max(peak, std::abs(sample));
                }
            }
            std::printf("host latency: VCA stereo>mono>stereo %s, %s padded: right channel %d samples not silent, "
                        "peak %.4f (%.2f before mono)\n",
                        stereoMode == MultiCompMode::VCA ? "in VCA" : "into Multiband", padded ? "   " : "not",
                        stale, static_cast<double>(peak), static_cast<double>(before));
            notSilent += stale;
        }
    require(quietestBefore > 0.1f, "the right channel is loud before the mono blocks");
    require(notSilent == 0, "after VCA in mono the right channel returns silent, with no stale padded samples");
}

// The bypass and Listen delay lines must reach the host latency at its deepest, Digital with both lookaheads at
// 10 ms. Each lookahead is rounded to samples on its own, so together they can come to more than 20 ms rounded up,
// which the lines were sized for: 221 + 221 = 442 against 441 at 22.05 kHz (and at every rate 50 Hz past a
// multiple of 100 Hz, no other standard one), so both lines clamped their delay a sample short. Padded, Digital,
// both lookaheads at 10 ms, at 22.05 kHz and, as the control, 48 kHz (where 20 ms is a whole number of samples): a
// settled bypass must be exactly the input delayed by the host latency, and Listen exactly the Listen at no
// lookahead delayed by the lookaheads (it plays the sidechain after its EQ, an identity only to float rounding, so
// it is held to itself).
void testBypassAndListenLinesHoldBothLookaheads()
{
    using duskaudio::MultiCompMode;
    using Parameter = MultiCompDSP::Parameter;
    constexpr int kBlock = 256;
    int bypassOff = 0, listenOff = 0;
    float quietestListen = std::numeric_limits<float>::infinity();   // Listen at no lookahead must carry signal
    for (const double sampleRate : {22050.0, 48000.0})
    {
        const size_t total = static_cast<size_t>(sampleRate * 0.15);
        std::vector<float> left(total), right(total);
        fillHostLatencyNoise(left, right);
        // Padded Digital with both lookaheads at `lookaheadMs`: bypassed from the start, or listening.
        const auto render = [&](bool listen, float lookaheadMs, int& hostLatency) {
            MultiCompDSP dsp;
            dsp.setHostLatencyPadding(true);
            dsp.setMode(static_cast<int>(MultiCompMode::Digital));
            dsp.setParameter(Parameter::NoiseEnable, 0.0f);
            dsp.setParameter(Parameter::GlobalLookahead, lookaheadMs);
            dsp.setParameter(Parameter::DigitalLookahead, lookaheadMs);
            dsp.setBypass(!listen);
            dsp.setParameter(Parameter::GlobalSidechainListen, listen ? 1.0f : 0.0f);
            dsp.prepare(sampleRate, kBlock);
            hostLatency = dsp.getHostLatencySamples();
            return renderHostLatencyStereo(dsp, left, right, kBlock);
        };
        int hostLatency = 0, noLookaheadLatency = 0;
        const auto bypassed = render(false, 10.0f, hostLatency);
        const auto listening = render(true, 10.0f, hostLatency);
        const auto reference = render(true, 0.0f, noLookaheadLatency);
        const size_t delay = static_cast<size_t>(hostLatency);
        const size_t lookahead = static_cast<size_t>(hostLatency - noLookaheadLatency);
        // Bypass has settled by 30 ms.
        const size_t settled = static_cast<size_t>(sampleRate * 0.05);
        int rateBypassOff = 0, rateListenOff = 0;
        float listenPeak = 0.0f;
        for (size_t ch = 0; ch < 2; ++ch)
        {
            const std::vector<float>& input = ch == 0 ? left : right;
            for (size_t n = settled; n < total; ++n)
                if (bypassed[ch][n] != (n < delay ? 0.0f : input[n - delay])) ++rateBypassOff;
            for (size_t n = 0; n < total; ++n)
            {
                if (listening[ch][n] != (n < lookahead ? 0.0f : reference[ch][n - lookahead])) ++rateListenOff;
                listenPeak = std::max(listenPeak, std::abs(reference[ch][n]));
            }
        }
        quietestListen = std::min(quietestListen, listenPeak);
        std::printf("host latency: %.2f kHz Digital, both lookaheads 10 ms, host latency %d (%d over none): settled "
                    "bypass %d samples off the input delayed, Listen %d off its own at no lookahead delayed\n",
                    sampleRate / 1000.0, hostLatency, static_cast<int>(lookahead), rateBypassOff, rateListenOff);
        bypassOff += rateBypassOff;
        listenOff += rateListenOff;
    }
    require(quietestListen > 0.05f, "Listen carries the sidechain");
    require(bypassOff == 0,
            "padded, a settled bypass is the input delayed by the host latency at both full lookaheads");
    require(listenOff == 0, "padded, Listen is delayed to the host latency at both full lookaheads");
}

void testMultibandBypassAndZeroLatency()
{
    MultiCompDSP reference, bypassed;
    for (MultiCompDSP* dsp : {&reference, &bypassed})
    {
        dsp->prepare(48000.0, 256);
        dsp->setMode(static_cast<int>(duskaudio::MultiCompMode::Multiband));
        dsp->setParameter(MultiCompDSP::Parameter::MbMix, 100.0f);
        dsp->setParameter(MultiCompDSP::Parameter::MbOutput, 0.0f);
        dsp->setParameter(MultiCompDSP::Parameter::NoiseEnable, 0.0f);
    }
    bypassed.setMultibandParameter(0, MultiCompDSP::MultibandParameter::Bypass, 1.0f);
    bypassed.setMultibandParameter(0, MultiCompDSP::MultibandParameter::Makeup, 12.0f);
    std::vector<float> input(256), referenceOut(256), bypassedOut(256);
    const float* ip[] = {input.data()};
    float* referenceOp[] = {referenceOut.data()};
    float* bypassedOp[] = {bypassedOut.data()};
    float worst = 0.0f, referencePeak = 0.0f;
    for (int block = 0; block < 20; ++block)
    {
        for (int i = 0; i < 256; ++i)
            input[static_cast<size_t>(i)] = 0.25f * std::sin(2.0f * kPi * 997.0f * static_cast<float>(block * 256 + i) / 48000.0f);
        reference.processBlock(ip, referenceOp, 1, 256);
        bypassed.processBlock(ip, bypassedOp, 1, 256);
        if (block >= 16)
            for (int i = 0; i < 256; ++i)
            {
                referencePeak = std::max(referencePeak, std::abs(referenceOut[static_cast<size_t>(i)]));
                worst = std::max(worst, std::abs(referenceOut[static_cast<size_t>(i)] - bypassedOut[static_cast<size_t>(i)]));
            }
    }
    require(referencePeak > 1.0e-4f, "multiband bypass comparison produces output");
    require(worst < 1.0e-6f, "disabled multiband band skips envelope and makeup");

    MultiCompDSP zeroDelay;
    zeroDelay.prepare(48000.0, 256);
    zeroDelay.setMode(static_cast<int>(duskaudio::MultiCompMode::Multiband));
    zeroDelay.setBypass(true);
    zeroDelay.reset();
    require(zeroDelay.getLatencySamples() == 0, "multiband bypass has zero latency");
    std::vector<float> zeroIn(256), zeroOut(256);
    for (int i = 0; i < 256; ++i)
        zeroIn[static_cast<size_t>(i)] = 0.1f + 0.0003f * static_cast<float>(i);
    const float* zeroIp[] = {zeroIn.data()}; float* zeroOp[] = {zeroOut.data()};
    zeroDelay.processBlock(zeroIp, zeroOp, 1, 256);
    for (int i = 0; i < 256; ++i)
        require(zeroOut[static_cast<size_t>(i)] == zeroIn[static_cast<size_t>(i)], "zero-delay bypass is current-input bit-exact");
    std::printf("multiband bypass/makeup: worst difference %.9g; zero-delay bypass: bit-exact\n", worst);
}

float renderDigitalDucking(bool autoMakeup, bool provideSidechain)
{
    MultiCompDSP dsp;
    dsp.prepare(48000.0, 256);
    dsp.setOversampling(0);
    dsp.setMode(static_cast<int>(duskaudio::MultiCompMode::Digital));
    dsp.setParameter(MultiCompDSP::Parameter::DigitalThreshold, -30.0f);
    dsp.setParameter(MultiCompDSP::Parameter::DigitalRatio, 20.0f);
    dsp.setParameter(MultiCompDSP::Parameter::DigitalAttack, 0.1f);
    dsp.setParameter(MultiCompDSP::Parameter::NoiseEnable, 0.0f);
    dsp.setParameter(MultiCompDSP::Parameter::ExternalSidechain, 1.0f);
    dsp.setParameter(MultiCompDSP::Parameter::AutoMakeup, autoMakeup ? 1.0f : 0.0f);
    std::vector<float> input(256, 0.2f), sidechain(256, 1.0f), output(256);
    const float* ip[] = {input.data()};
    const float* sc[] = {sidechain.data()};
    float* op[] = {output.data()};
    for (int block = 0; block < 240; ++block)
    {
        if (provideSidechain) dsp.processBlockExternal(ip, sc, op, 1, 256);
        else dsp.processBlock(ip, op, 1, 256);
    }
    return rms(output);
}

void testAutoGainEffectiveExternalSidechain()
{
    const float ducked = renderDigitalDucking(false, true);
    const float duckedAuto = renderDigitalDucking(true, true);
    const float internal = renderDigitalDucking(false, false);
    const float internalAuto = renderDigitalDucking(true, false);
    const float duckingDeltaDb = duskaudio::gainToDecibels(duckedAuto / std::max(ducked, 1.0e-9f));
    const float internalLiftDb = duskaudio::gainToDecibels(internalAuto / std::max(internal, 1.0e-9f));
    std::printf("auto gain external sidechain: ducking delta %.4f dB; armed/no-bus lift %.4f dB\n",
                duckingDeltaDb, internalLiftDb);
    require(std::abs(duckingDeltaDb) < 0.2f, "auto gain does not counteract effective external-sidechain ducking");
    require(internalLiftDb > 3.0f, "armed sidechain without a host bus leaves auto gain active");
}

void testAutoGainBypassSettleBoundary()
{
    MultiCompDSP dsp;
    dsp.prepare(48000.0, 256);
    dsp.setOversampling(0);
    dsp.setMode(static_cast<int>(duskaudio::MultiCompMode::Digital));
    dsp.setParameter(MultiCompDSP::Parameter::DigitalThreshold, -40.0f);
    dsp.setParameter(MultiCompDSP::Parameter::DigitalRatio, 20.0f);
    dsp.setParameter(MultiCompDSP::Parameter::DigitalAttack, 0.1f);
    dsp.setParameter(MultiCompDSP::Parameter::NoiseEnable, 0.0f);
    dsp.setParameter(MultiCompDSP::Parameter::AutoMakeup, 1.0f);
    std::vector<float> input(256, 0.25f), output(256);
    const float* ip[] = {input.data()}; float* op[] = {output.data()};
    for (int block = 0; block < 240; ++block) dsp.processBlock(ip, op, 1, 256);
    dsp.setBypass(true);
    for (int block = 0; block < 6; ++block) dsp.processBlock(ip, op, 1, 256);
    const float lastTransitionSample = output.back();
    dsp.processBlock(ip, op, 1, 256);
    const float firstSettledSample = output.front();
    const float boundaryStep = std::abs(firstSettledSample - lastTransitionSample);
    std::printf("auto gain bypass boundary: last=%.9g first=%.9g step=%.9g\n",
                lastTransitionSample, firstSettledSample, boundaryStep);
    require(std::abs(lastTransitionSample) > 1.0e-4f && std::abs(firstSettledSample) > 1.0e-4f,
            "auto-gain bypass boundary produces output on both sides");
    require(boundaryStep < 1.0e-5f, "auto-gained bypass transition and settled bypass share one endpoint");
}

void setModeOutput(MultiCompDSP& dsp, int mode, bool high)
{
    const float db = high ? 20.0f : 0.0f;
    switch (static_cast<duskaudio::MultiCompMode>(mode))
    {
        case duskaudio::MultiCompMode::Opto:
            dsp.setParameter(MultiCompDSP::Parameter::OptoGain,
                             duskaudio::optoGainDbToKnob(db)); break;
        case duskaudio::MultiCompMode::FET:
        case duskaudio::MultiCompMode::FetBlue:
            dsp.setParameter(MultiCompDSP::Parameter::FetOutput, db); break;
        case duskaudio::MultiCompMode::VCA:
            dsp.setParameter(MultiCompDSP::Parameter::VcaOutput, db); break;
        case duskaudio::MultiCompMode::Bus:
            dsp.setParameter(MultiCompDSP::Parameter::BusMakeup, db); break;
        case duskaudio::MultiCompMode::StudioVCA:
            dsp.setParameter(MultiCompDSP::Parameter::StudioVcaOutput, db); break;
        case duskaudio::MultiCompMode::Digital:
            dsp.setParameter(MultiCompDSP::Parameter::DigitalOutput, db); break;
        case duskaudio::MultiCompMode::Multiband: break;
    }
}

void testAutoGainNeutralisesManualOutput()
{
    float worstDelta = 0.0f, fetPeakRatio = 0.0f;
    for (int mode = 0; mode < static_cast<int>(duskaudio::MultiCompMode::Multiband); ++mode)
    {
        MultiCompDSP neutral, high;
        for (MultiCompDSP* dsp : {&neutral, &high})
        {
            dsp->prepare(48000.0, 256);
            dsp->setOversampling(0);
            dsp->setMode(mode);
            dsp->setParameter(MultiCompDSP::Parameter::NoiseEnable, 0.0f);
            dsp->setParameter(MultiCompDSP::Parameter::AutoMakeup, 1.0f);
        }
        setModeOutput(neutral, mode, false);
        setModeOutput(high, mode, true);
        std::vector<float> input(256), neutralOut(256), highOut(256);
        for (int i = 0; i < 256; ++i)
            input[static_cast<size_t>(i)] = 0.02f * std::sin(2.0f * kPi * 997.0f * static_cast<float>(i) / 48000.0f);
        const float* ip[] = {input.data()}; float* neutralOp[] = {neutralOut.data()}; float* highOp[] = {highOut.data()};
        neutral.processBlock(ip, neutralOp, 1, 256);
        high.processBlock(ip, highOp, 1, 256);
        float neutralPeak = 0.0f, highPeak = 0.0f;
        for (int i = 0; i < 256; ++i)
        {
            worstDelta = std::max(worstDelta, std::abs(highOut[static_cast<size_t>(i)] - neutralOut[static_cast<size_t>(i)]));
            neutralPeak = std::max(neutralPeak, std::abs(neutralOut[static_cast<size_t>(i)]));
            highPeak = std::max(highPeak, std::abs(highOut[static_cast<size_t>(i)]));
        }
        require(neutralPeak > 1.0e-5f && highPeak > 1.0e-5f,
                "auto-gain manual-output comparison produces output");
        if (mode == static_cast<int>(duskaudio::MultiCompMode::FET))
            fetPeakRatio = highPeak / std::max(neutralPeak, 1.0e-9f);
    }
    std::printf("auto gain manual output: FET +20dB peak ratio %.6f; seven-mode max delta %.9g\n",
                fetPeakRatio, worstDelta);
    require(worstDelta < 1.0e-7f, "auto gain supplies unity manual output to every single-band mode");
}

void testAutoGainResetsOnModeChange()
{
    MultiCompDSP dsp;
    dsp.prepare(48000.0, 256);
    dsp.setOversampling(0);
    dsp.setMode(static_cast<int>(duskaudio::MultiCompMode::FET));
    dsp.setParameter(MultiCompDSP::Parameter::FetInput, 20.0f);
    dsp.setParameter(MultiCompDSP::Parameter::FetThreshold, 0.0f);
    dsp.setParameter(MultiCompDSP::Parameter::NoiseEnable, 0.0f);
    dsp.setParameter(MultiCompDSP::Parameter::AutoMakeup, 1.0f);
    std::vector<float> input(256), output(256);
    const float* ip[] = {input.data()}; float* op[] = {output.data()};
    auto fillInput = [&](int block) {
        for (int i = 0; i < 256; ++i)
            input[static_cast<size_t>(i)] = 0.02f * std::sin(2.0f * kPi * 997.0f * static_cast<float>(block * 256 + i) / 48000.0f);
    };
    for (int block = 0; block < 240; ++block) { fillInput(block); dsp.processBlock(ip, op, 1, 256); }
    dsp.setMode(static_cast<int>(duskaudio::MultiCompMode::Digital));
    dsp.setParameter(MultiCompDSP::Parameter::DigitalThreshold, 0.0f);
    dsp.setParameter(MultiCompDSP::Parameter::DigitalRatio, 1.0f);
    fillInput(240); dsp.processBlock(ip, op, 1, 256);
    const float immediateRatio = rms(output) / std::max(rms(input), 1.0e-9f);
    for (int block = 241; block < 305; ++block) { fillInput(block); dsp.processBlock(ip, op, 1, 256); }
    const float settledRatio = rms(output) / std::max(rms(input), 1.0e-9f);
    std::printf("auto gain mode change: immediate ratio %.6f; after 341ms %.6f\n",
                immediateRatio, settledRatio);
    require(settledRatio > 0.9f, "mode change discards old auto-gain history and returns toward unity");
}

void testBypassCompletesDuringSidechainListen()
{
    struct Result { float maxDryError; float minimumListenTail; };
    auto exercise = [](int channels) {
        MultiCompDSP dsp;
        dsp.prepare(48000.0, 256);
        dsp.setOversampling(2);
        dsp.setMode(static_cast<int>(duskaudio::MultiCompMode::Digital));
        dsp.setParameter(MultiCompDSP::Parameter::GlobalLookahead, 10.0f);
        dsp.setParameter(MultiCompDSP::Parameter::DigitalLookahead, 10.0f);
        dsp.setParameter(MultiCompDSP::Parameter::DigitalThreshold, 0.0f);
        dsp.setParameter(MultiCompDSP::Parameter::DigitalRatio, 1.0f);
        dsp.setParameter(MultiCompDSP::Parameter::SidechainHP, 0.0f);
        dsp.setParameter(MultiCompDSP::Parameter::NoiseEnable, 0.0f);
        dsp.setParameter(MultiCompDSP::Parameter::ExternalSidechain, 1.0f);
        std::array<std::vector<float>, 2> input{
            std::vector<float>(256, 0.1f), std::vector<float>(256, 0.1f)};
        std::array<std::vector<float>, 2> sidechain{
            std::vector<float>(256, 0.2f), std::vector<float>(256, 0.2f)};
        std::array<std::vector<float>, 2> output{
            std::vector<float>(256), std::vector<float>(256)};
        const float* ip[] = {input[0].data(), input[1].data()};
        const float* sc[] = {sidechain[0].data(), sidechain[1].data()};
        float* op[] = {output[0].data(), output[1].data()};
        for (int block = 0; block < 8; ++block)
            dsp.processBlockExternal(ip, sc, op, channels, 256);
        dsp.setBypass(true);
        for (int block = 0; block < 10; ++block)
            dsp.processBlockExternal(ip, sc, op, channels, 256);
        dsp.setParameter(MultiCompDSP::Parameter::GlobalSidechainListen, 1.0f);
        for (auto& channel : sidechain) channel.assign(channel.size(), 0.8f);
        for (int block = 0; block < 10; ++block)
            dsp.processBlockExternal(ip, sc, op, channels, 256);
        float maxDryError = 0.0f;
        for (int ch = 0; ch < channels; ++ch)
            for (float sample : output[static_cast<size_t>(ch)])
                maxDryError = std::max(maxDryError, std::abs(sample - 0.1f));

        dsp.setBypass(false);
        dsp.processBlockExternal(ip, sc, op, channels, 256);
        float minimumListenTail = output[0].back();
        for (int ch = 1; ch < channels; ++ch)
            minimumListenTail = std::min(minimumListenTail, output[static_cast<size_t>(ch)].back());
        return Result{maxDryError, minimumListenTail};
    };
    const Result mono = exercise(1);
    const Result stereo = exercise(2);
    std::printf("bypass during Listen: mono/stereo dry errors %.9g/%.9g; current-sidechain tails %.9g/%.9g\n",
                mono.maxDryError, stereo.maxDryError,
                mono.minimumListenTail, stereo.minimumListenTail);
    require(std::max(mono.maxDryError, stereo.maxDryError) < 1.0e-7f,
            "mono and stereo bypass reach settled dry output while sidechain Listen remains on");
    require(std::min(mono.minimumListenTail, stereo.minimumListenTail) > 0.18f,
            "settled mono and stereo bypass advance the Listen ramp and latency delay together");
}

void testSidechainListenClearsGainReductionMeters()
{
    MultiCompDSP dsp;
    dsp.prepare(48000.0, 256);
    dsp.setMode(static_cast<int>(duskaudio::MultiCompMode::Multiband));
    configureStrongCompression(dsp, static_cast<int>(duskaudio::MultiCompMode::Multiband));
    std::array<float, 256> input{}, output{};
    input.fill(0.8f);
    const float* ip[] = {input.data()}; float* op[] = {output.data()};
    for (int block = 0; block < 16; ++block) dsp.processBlock(ip, op, 1, 256);
    const float activeMaster = dsp.getGainReduction();
    float activeBand = 0.0f;
    for (int band = 0; band < duskaudio::kMultiCompBands; ++band)
        activeBand = std::min(activeBand, dsp.getBandGainReduction(band));
    require(activeMaster < -1.0f && activeBand < -1.0f,
            "Listen meter test establishes active multiband compression");

    dsp.setParameter(MultiCompDSP::Parameter::GlobalSidechainListen, 1.0f);
    dsp.processBlock(ip, op, 1, 256);
    float listenBandMagnitude = 0.0f;
    for (int band = 0; band < duskaudio::kMultiCompBands; ++band)
        listenBandMagnitude = std::max(listenBandMagnitude, std::abs(dsp.getBandGainReduction(band)));
    std::printf("Listen GR meters: active master %.4f max-band %.4f; Listen master %.4f max-band %.4f\n",
                activeMaster, activeBand, dsp.getGainReduction(), listenBandMagnitude);
    require(dsp.getGainReduction() == 0.0f && listenBandMagnitude == 0.0f,
            "sidechain Listen clears master and per-band gain-reduction meters");
}

void testSingleBandModeClearsMultibandGainReductionMeters()
{
    MultiCompDSP dsp;
    dsp.prepare(48000.0, 256);
    dsp.setMode(static_cast<int>(duskaudio::MultiCompMode::Multiband));
    configureStrongCompression(dsp, static_cast<int>(duskaudio::MultiCompMode::Multiband));
    std::array<float, 256> input{}, output{};
    input.fill(0.8f);
    const float* ip[] = {input.data()};
    float* op[] = {output.data()};
    for (int block = 0; block < 32; ++block) dsp.processBlock(ip, op, 1, 256);
    float activeBand = 0.0f;
    for (int band = 0; band < duskaudio::kMultiCompBands; ++band)
        activeBand = std::min(activeBand, dsp.getBandGainReduction(band));
    require(activeBand < -1.0f, "single-band meter test establishes multiband gain reduction");

    dsp.setMode(static_cast<int>(duskaudio::MultiCompMode::Digital));
    dsp.setParameter(MultiCompDSP::Parameter::DigitalThreshold, 0.0f);
    dsp.setParameter(MultiCompDSP::Parameter::DigitalRatio, 1.0f);
    dsp.processBlock(ip, op, 1, 256);
    float singleBandMagnitude = 0.0f;
    for (int band = 0; band < duskaudio::kMultiCompBands; ++band)
        singleBandMagnitude = std::max(singleBandMagnitude, std::abs(dsp.getBandGainReduction(band)));
    std::printf("single-band GR meters: prior multiband %.4f dB; max stale band %.4f dB\n",
                activeBand, singleBandMagnitude);
    require(singleBandMagnitude == 0.0f,
            "single-band processing clears per-band gain-reduction meters");
}

void testInputMeterWithAliasedBuffers()
{
    MultiCompDSP dsp;
    dsp.setMode(static_cast<int>(duskaudio::MultiCompMode::Digital));
    dsp.setOversampling(0);
    dsp.setParameter(MultiCompDSP::Parameter::DigitalThreshold, 0.0f);
    dsp.setParameter(MultiCompDSP::Parameter::DigitalRatio, 1.0f);
    dsp.setParameter(MultiCompDSP::Parameter::DigitalOutput, 6.0f);
    dsp.setParameter(MultiCompDSP::Parameter::NoiseEnable, 0.0f);
    dsp.prepare(48000.0, 256);

    std::array<float, 256> inOut{};
    const float* input[] = {inOut.data()};
    float* output[] = {inOut.data()};
    for (int block = 0; block < 16; ++block)
    {
        inOut.fill(0.25f);
        dsp.processBlock(input, output, 1, 256);
    }
    const float expectedInputDb = duskaudio::gainToDecibels(0.25f);
    const float inputMeterDb = dsp.getInputLevel();
    const float outputMeterDb = dsp.getOutputLevel();
    std::printf("aliased meters: input %.4f dB (expected %.4f); output %.4f dB\n",
                inputMeterDb, expectedInputDb, outputMeterDb);
    require(std::abs(inputMeterDb - expectedInputDb) < 0.05f
                && outputMeterDb > inputMeterDb + 5.5f,
            "input meter captures aliased input before output is written");
}

void testSidechainListenSwitchIsSmoothed()
{
    MultiCompDSP dsp;
    dsp.prepare(48000.0, 256);
    dsp.setOversampling(0);
    dsp.setMode(static_cast<int>(duskaudio::MultiCompMode::Digital));
    dsp.setParameter(MultiCompDSP::Parameter::DigitalThreshold, 0.0f);
    dsp.setParameter(MultiCompDSP::Parameter::DigitalRatio, 1.0f);
    dsp.setParameter(MultiCompDSP::Parameter::NoiseEnable, 0.0f);
    dsp.setParameter(MultiCompDSP::Parameter::ExternalSidechain, 1.0f);
    std::array<float, 256> input{}, sidechain{}, output{};
    input.fill(0.1f);
    sidechain.fill(0.8f);
    const float* ip[] = {input.data()}; const float* sc[] = {sidechain.data()}; float* op[] = {output.data()};
    for (int block = 0; block < 16; ++block) dsp.processBlockExternal(ip, sc, op, 1, 256);
    float previous = output.back();
    struct TransitionResult
    {
        float largestStep;
        float endpoint;
    };
    auto measureTransition = [&](float target) {
        float largestStep = 0.0f;
        dsp.setParameter(MultiCompDSP::Parameter::GlobalSidechainListen, target);
        for (int block = 0; block < 6; ++block)
        {
            dsp.processBlockExternal(ip, sc, op, 1, 256);
            largestStep = std::max(largestStep, std::abs(output.front() - previous));
            for (int i = 1; i < 256; ++i)
                largestStep = std::max(largestStep, std::abs(output[static_cast<size_t>(i)] - output[static_cast<size_t>(i - 1)]));
            previous = output.back();
        }
        return TransitionResult{largestStep, output.back()};
    };
    const TransitionResult listenOn = measureTransition(1.0f);
    const TransitionResult listenOff = measureTransition(0.0f);
    // The sidechain monitor includes its configured filtering, so allow the
    // small steady-state offset from the raw 0.8 test signal.
    constexpr float endpointTolerance = 2.0e-4f;
    std::printf("Listen switch maximum adjacent-sample step: on %.6f; off %.6f; "
                "endpoints on %.6f off %.6f (tolerance %.1e)\n",
                listenOn.largestStep, listenOff.largestStep,
                listenOn.endpoint, listenOff.endpoint, endpointTolerance);
    require(listenOn.largestStep < 0.01f, "sidechain Listen on uses a short monitor ramp");
    require(listenOff.largestStep < 0.01f, "sidechain Listen off uses a short monitor ramp");
    require(std::abs(listenOn.endpoint - sidechain.back()) <= endpointTolerance,
            "sidechain Listen on reaches the listened signal");
    require(std::abs(listenOff.endpoint - input.back()) <= endpointTolerance,
            "sidechain Listen off reaches the non-listened signal");

    // A host can restore the monitor switch after reset, before any audio.
    bool restored = true;
    for (bool listen : {true, false})
    {
        dsp.reset();
        dsp.processBlockExternal(ip, sc, op, 1, 0);
        dsp.setParameter(MultiCompDSP::Parameter::GlobalSidechainListen, listen ? 1.0f : 0.0f);
        dsp.processBlockExternal(ip, sc, op, 1, 256);
        const float expected = listen ? sidechain.back() : input.back();
        std::printf("Listen restored %d, first block %.6f expected %.6f\n",
                    listen, output.back(), expected);
        restored &= std::abs(output.back() - expected) <= endpointTolerance;
    }
    require(restored, "restored Listen starts on the selected signal");
}

void testSidechainListenCrossfadeIsLatencyAligned()
{
    constexpr double sampleRate = 48000.0;
    constexpr int blockSize = 256;
    constexpr float amplitude = 0.5f;
    constexpr float frequency = 121.6f;
    MultiCompDSP dsp;
    dsp.setMode(static_cast<int>(duskaudio::MultiCompMode::Digital));
    dsp.setOversampling(2);
    dsp.setMix(100.0f);
    dsp.setParameter(MultiCompDSP::Parameter::GlobalLookahead, 10.0f);
    dsp.setParameter(MultiCompDSP::Parameter::DigitalLookahead, 10.0f);
    dsp.setParameter(MultiCompDSP::Parameter::DigitalThreshold, 0.0f);
    dsp.setParameter(MultiCompDSP::Parameter::DigitalRatio, 1.0f);
    dsp.setParameter(MultiCompDSP::Parameter::DigitalOutput, 0.0f);
    dsp.setParameter(MultiCompDSP::Parameter::NoiseEnable, 0.0f);
    dsp.prepare(sampleRate, blockSize);

    std::array<float, blockSize> input{}, output{};
    const float* inputs[] = {input.data()};
    float* outputs[] = {output.data()};
    int64_t sample = 0;
    auto renderBlock = [&]() {
        for (int i = 0; i < blockSize; ++i, ++sample)
            input[static_cast<size_t>(i)] = amplitude * std::sin(
                2.0 * static_cast<double>(kPi) * frequency * static_cast<double>(sample) / sampleRate);
        dsp.processBlock(inputs, outputs, 1, blockSize);
    };

    for (int block = 0; block < 32; ++block) renderBlock();
    float beforePeak = 0.0f;
    for (float value : output) beforePeak = std::max(beforePeak, std::abs(value));

    dsp.setParameter(MultiCompDSP::Parameter::GlobalSidechainListen, 1.0f);
    constexpr int rampSamples = 1440;
    std::array<float, 6 * blockSize> transition{};
    for (int block = 0; block < 6; ++block)
    {
        renderBlock();
        std::copy(output.begin(), output.end(), transition.begin() + block * blockSize);
    }
    float midRampPeak = 0.0f;
    constexpr int halfWindow = blockSize / 2;
    for (int i = rampSamples / 2 - halfWindow; i < rampSamples / 2 + halfWindow; ++i)
        midRampPeak = std::max(midRampPeak, std::abs(transition[static_cast<size_t>(i)]));

    renderBlock();
    float afterPeak = 0.0f;
    for (float value : output) afterPeak = std::max(afterPeak, std::abs(value));
    const float endpointPeak = std::min(beforePeak, afterPeak);
    std::printf("Listen latency crossfade: before %.6f; mid-ramp %.6f; after %.6f; ratio %.3f\n",
                beforePeak, midRampPeak, afterPeak, midRampPeak / endpointPeak);
    require(endpointPeak > 0.45f, "Listen latency test establishes full-level endpoints");
    require(midRampPeak >= endpointPeak * 0.8f,
            "Listen crossfade does not collapse when lookahead and oversampling latency are engaged");
}

void testMultibandGainCurve()
{
    // Compare the linear shortcut to the full dB-domain detector near both
    // knee boundaries, in the guard interval and well outside the knee. The
    // full curve uses the curve's own conversions (testMultibandGainConversions
    // holds those to exact values).
    duskaudio::MultibandGainCurve curve;
    int checked = 0, mismatches = 0;
    for (float threshold : {-60.0f, -37.25f, -12.0f, 0.0f})
        for (float ratio : {1.0f, 1.1f, 4.0f, 20.0f})
        {
            curve.set(threshold, ratio);
            for (float offset : {-120.0f, -12.0f, -3.02f, -3.01f, -3.005f, -3.0f, -2.995f,
                                 -2.98f, -1.5f, 0.0f, 2.995f, 3.0f, 3.005f, 12.0f})
            {
                const float centre = duskaudio::decibelsToGain(threshold + offset);
                for (float level : {std::nextafter(centre, 0.0f), centre, std::nextafter(centre, 10.0f)})
                {
                    const float db = duskaudio::MultibandGainCurve::decibels(std::max(level, 1.0e-5f));
                    const float x = db - (threshold - 3.0f);
                    float reduction = 0.0f;
                    if (x > 0.0f)
                        reduction = db < threshold + 3.0f
                            ? (1.0f - 1.0f / ratio) * (x * x) / 12.0f
                            : (db - threshold) * (1.0f - 1.0f / ratio);
                    const float expected = duskaudio::MultibandGainCurve::gain(reduction);
                    if (curve.target(level) != expected) ++mismatches;
                    ++checked;
                }
            }
        }
    curve.set(-30.0f, 4.0f);
    require(curve.target(std::numeric_limits<float>::quiet_NaN()) == 1.0f,
            "unordered multiband detector keeps a finite unity target");
    std::printf("multiband target mismatches %d / %d\n", mismatches, checked);
    require(checked == 672 && mismatches == 0, "multiband gain targets match the full dB curve");
}

void testMultibandGainConversions()
{
    // The curve's dB conversions against exact (double) values and the
    // library's float path they replace. Bounds from float precision: the
    // logarithm's result is rounded once more than the library's (about
    // half an ulp of the dB value, 3.8e-6 dB at 100 dB), and the power's
    // argument carries the rounding of r log2(10) / 20 (about 1e-6 relative at
    // 120 dB). Outside them: any series term but the last dropped, the low
    // part of 20 log10(2) dropped, or its high part, 20 / ln(10), ln(2) or
    // log2(10) / 20 wrong in the fifth significant digit.
    using Curve = duskaudio::MultibandGainCurve;
    double worstDb = 0.0, worstLibraryDb = 0.0;
    int levels = 0;
    for (double db = -100.0; db <= 100.0; db += 0.0137)
    {
        const float centre = static_cast<float>(std::pow(10.0, db / 20.0));
        for (float level : {std::nextafter(centre, 0.0f), centre, std::nextafter(centre, 1.0e9f)})
        {
            const double exact = 20.0 * std::log10(static_cast<double>(level));
            worstDb = std::max(worstDb, std::abs(static_cast<double>(Curve::decibels(level)) - exact));
            worstLibraryDb = std::max(worstLibraryDb, std::abs(static_cast<double>(duskaudio::gainToDecibels(level)) - exact));
            ++levels;
        }
    }
    for (int k = -16; k <= 16; ++k)
    {
        const float power = std::ldexp(1.0f, k);
        worstDb = std::max(worstDb, std::abs(static_cast<double>(Curve::decibels(power)) - 20.0 * std::log10(static_cast<double>(power))));
    }
    double worstGain = 0.0, worstLibraryGain = 0.0;
    int reductions = 0;
    for (double r = 0.0; r <= 120.0; r += 0.00731)
    {
        const float reduction = static_cast<float>(r);
        const double exact = std::pow(10.0, -static_cast<double>(reduction) / 20.0);
        worstGain = std::max(worstGain, std::abs(static_cast<double>(Curve::gain(reduction)) / exact - 1.0));
        worstLibraryGain = std::max(worstLibraryGain, std::abs(static_cast<double>(duskaudio::decibelsToGain(-reduction)) / exact - 1.0));
        ++reductions;
    }
    std::printf("multiband conversions: dB worst %.3g (library %.3g) over %d levels, gain worst %.3g (library %.3g) over %d reductions\n",
                worstDb, worstLibraryDb, levels, worstGain, worstLibraryGain, reductions);
    require(levels > 40000 && worstDb <= 1.0e-5, "multiband dB conversion within 1e-5 dB of exact over +-100 dB");
    require(reductions > 16000 && worstGain <= 2.0e-6, "multiband gain conversion within 2e-6 of exact over 120 dB");
    require(Curve::gain(0.0f) == 1.0f && Curve::decibels(1.0f) == 0.0f, "unity maps to 0 dB and back exactly");
    // Far past audibility the gain holds at the smallest normal float; an infinite detector reads as a finite level.
    require(Curve::gain(1.0e6f) == std::ldexp(1.0f, -126) && Curve::gain(760.0f) == std::ldexp(1.0f, -126),
            "deep reductions hold at the smallest normal gain");
    require(std::isfinite(Curve::decibels(std::numeric_limits<float>::infinity()))
                && Curve::decibels(std::numeric_limits<float>::max()) <= Curve::decibels(std::numeric_limits<float>::infinity()),
            "an infinite detector reads as a finite, highest level");
}

void testMultibandTargetsBlock()
{
    // The block form gives the one-sample targets bit for bit at every length,
    // input alignment and output alignment, so the host's block size cannot
    // move Multiband's gain. Each special value and knee edge also sits in
    // every lane of a group of four, beside loud levels and beside quiet ones,
    // so the lanes meet it both computed and masked. A dense sweep in level
    // then catches a lane fault that moves only an occasional rounding.
    duskaudio::MultibandGainCurve curve;
    const float specials[] = {0.0f, -0.0f, 1.0e-5f, std::nextafter(1.0e-5f, 0.0f), 1.0e-40f, 1.0f, -1.0f,
                              std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity(),
                              -std::numeric_limits<float>::infinity(), std::numeric_limits<float>::max(), 1.0e30f};
    constexpr int kSpecials = static_cast<int>(sizeof(specials) / sizeof(specials[0]));
    constexpr int kFixed = kSpecials + 12;   // the specials, then three levels at each of four knee edges
    // Eight windows of 45 samples, back to back (45 = 1 mod 4: every input alignment, twice). The specials
    // and knee edges open the first; random levels fill the rest.
    std::vector<float> input(8 * 45), buffer(64);
    // About every 956th float from -140 to +40 dB, in one block.
    constexpr int kSweep = 1 << 18;
    std::vector<float> sweep(static_cast<size_t>(kSweep)), sweepOut(static_cast<size_t>(kSweep));
    {
        std::uint32_t low = 0, high = 0;
        const float lowLevel = 1.0e-7f, highLevel = 100.0f;
        std::memcpy(&low, &lowLevel, sizeof(low));
        std::memcpy(&high, &highLevel, sizeof(high));
        for (int i = 0; i < kSweep; ++i)
        {
            const auto bits = static_cast<std::uint32_t>(low + static_cast<std::uint64_t>(high - low) * static_cast<std::uint64_t>(i) / kSweep);
            std::memcpy(&sweep[static_cast<size_t>(i)], &bits, sizeof(float));
        }
    }
    std::uint32_t seed = 0x2468ace1u;
    int checked = 0, laneChecked = 0, probedChecked = 0, swept = 0, mismatches = 0, outOfRange = 0;
    int computed = 0, laneComputed = 0, probedComputed = 0, sweptComputed = 0;
    const auto check = [&](float x, float got, int& reduced) {
        const float expected = curve.target(std::abs(x));
        if (std::memcmp(&expected, &got, sizeof(float)) != 0) ++mismatches;
        if (!(got > 0.0f && got <= 1.0f)) ++outOfRange;
        if (got < 1.0f) ++reduced;
    };
    for (float threshold : {-60.0f, -36.0f, -12.0f, 0.0f})
        for (float ratio : {1.0f, 1.5f, 4.0f, 20.0f})
        {
            curve.set(threshold, ratio);
            int k = 0;
            for (float special : specials) input[static_cast<size_t>(k++)] = special;
            // The knee's guard and its edges.
            for (float offset : {-3.01f, -3.0f, -2.99f, 3.0f})
            {
                const float edge = duskaudio::decibelsToGain(threshold + offset);
                input[static_cast<size_t>(k++)] = std::nextafter(edge, 0.0f);
                input[static_cast<size_t>(k++)] = edge;
                input[static_cast<size_t>(k++)] = std::nextafter(edge, 2.0f);
            }
            // Then levels from -130 to +30 dB of either sign.
            for (; k < static_cast<int>(input.size()); ++k)
            {
                seed = seed * 1664525u + 1013904223u;
                const float unit = static_cast<float>(seed >> 8) * (1.0f / 16777216.0f);
                input[static_cast<size_t>(k)] = ((seed & 1u) ? -1.0f : 1.0f) * duskaudio::decibelsToGain(-130.0f + 160.0f * unit);
            }
            for (int start = 0; start < 8; ++start)
                for (int shift = 0; shift < 4; ++shift)       // every output alignment
                    for (int n = 0; n <= 45; ++n)
                    {
                        const float* x = input.data() + start * 45;
                        float* out = buffer.data() + 4 + shift;   // four guard values before the output
                        std::fill(buffer.begin(), buffer.end(), -7.0f);
                        curve.targets(x, out, n);
                        for (int i = 0; i < n; ++i, ++checked)
                            check(x[i], out[i], computed);
                        for (int j = 0; j < static_cast<int>(buffer.size()); ++j)
                            if ((j < 4 + shift || j >= 4 + shift + n) && buffer[static_cast<size_t>(j)] != -7.0f) ++mismatches;
                    }
            const float loud = duskaudio::decibelsToGain(threshold + 12.0f);
            for (int f = 0; f < kFixed; ++f)
                for (float other : {loud, 1.0e-7f})
                    for (int lane = 0; lane < 4; ++lane)
                    {
                        float group[4] = {other, -other, other, -other};
                        group[lane] = input[static_cast<size_t>(f)];
                        float out[4] = {};
                        curve.targets(group, out, 4);
                        for (int i = 0; i < 4; ++i, ++laneChecked)
                            check(group[i], out[i], laneComputed);
                        ++probedChecked;
                        if (out[lane] < 1.0f) ++probedComputed;
                    }
            curve.targets(sweep.data(), sweepOut.data(), kSweep);
            for (int i = 0; i < kSweep; ++i, ++swept)
                check(sweep[static_cast<size_t>(i)], sweepOut[static_cast<size_t>(i)], sweptComputed);
        }
    std::printf("multiband block targets: %d checked, %d reduced; %d in lane groups, %d reduced (probed %d of %d); %d swept, %d reduced;"
                " %d mismatches, %d out of range\n",
                checked, computed, laneChecked, laneComputed, probedComputed, probedChecked, swept, sweptComputed, mismatches, outOfRange);
    require(checked == 16 * 8 * 4 * 1035 && laneChecked == 16 * kFixed * 2 * 4 * 4 && probedChecked == 16 * kFixed * 2 * 4
                && swept == 16 * kSweep && computed > checked / 8 && laneComputed > laneChecked / 8
                && probedComputed > probedChecked / 8 && sweptComputed > swept / 8,
            "the block test reaches the reduced branch");
    require(mismatches == 0 && outOfRange == 0, "block targets equal the one-sample targets at every length, alignment and lane");
}

void testMultibandBlockPeakMeters()
{
    // A burst on just one side, followed by enough silence to recover. Read
    // the raw envelope one sample at a time as an independent meter oracle.
    constexpr int frames = 2048;
    using Band = MultiCompDSP::MultibandParameter;
    for (int driven : {0, 1})
    {
        MultiCompDSP dsp;
        dsp.setMode(static_cast<int>(duskaudio::MultiCompMode::Multiband));
        for (int b = 0; b < duskaudio::kMultiCompBands; ++b)
        {
            dsp.setMultibandParameter(b, Band::Threshold, -48.0f);
            dsp.setMultibandParameter(b, Band::Ratio, 8.0f);
            dsp.setMultibandParameter(b, Band::Attack, 0.1f);
            dsp.setMultibandParameter(b, Band::Release, 10.0f);
        }
        dsp.prepare(48000.0, frames);
        float input[2][frames]{}, output[2][frames]{};
        for (int i = 0; i < 256; ++i)
            input[driven][i] = (i % 3 == 0 ? -0.5f : 0.5f) + 0.3f * std::sin(0.13f * i);
        std::array<float, duskaudio::kMultiCompBands> peaks{};
        for (int i = 0; i < frames; ++i)
        {
            const float* in[]{input[0] + i, input[1] + i};
            float* out[]{output[0] + i, output[1] + i};
            dsp.processBlock(in, out, 2, 1);
            for (int b = 0; b < duskaudio::kMultiCompBands; ++b)
            {
                const float env = duskaudio::MultiCompDSPTestAccess::bandEnvelope(dsp, b, driven);
                peaks[b] = std::min(peaks[b], duskaudio::gainToDecibels(env));
            }
        }
        dsp.reset();
        const float* in[]{input[0], input[1]};
        float* out[]{output[0], output[1]};
        dsp.processBlock(in, out, 2, frames);
        for (int b = 0; b < duskaudio::kMultiCompBands; ++b)
        {
            const float tail = duskaudio::MultiCompDSPTestAccess::bandEnvelope(dsp, b, driven);
            std::printf("multiband ch %d band %d peak %.5f meter %.5f tail %.5f\n",
                        driven, b, peaks[b], dsp.getBandGainReduction(b), duskaudio::gainToDecibels(tail));
            require(peaks[b] < -1.0f && duskaudio::gainToDecibels(tail) > peaks[b] + 1.0f,
                    "each band compresses and recovers within the block");
            require(std::abs(dsp.getBandGainReduction(b) - peaks[b]) < 1.0e-4f,
                    "band meter retains the strongest reduction on either channel");
        }
        require(std::abs(dsp.getGainReduction() - *std::min_element(peaks.begin(), peaks.end())) < 1.0e-4f,
                "master meter retains the strongest reduction across all bands");
    }
}

void testMultibandDetectorHistory()
{
    using Access = duskaudio::MultiCompDSPTestAccess;
    using Band = MultiCompDSP::MultibandParameter;
    MultiCompDSP shared, reference;
    constexpr int frames = 127;
    // At 48 kHz, reciprocal multiplication can round the default 0 dB
    // high shelf one ulp below unity and split the detector immediately.
    for (auto* dsp : {&shared, &reference})
    {
        dsp->setMode(static_cast<int>(duskaudio::MultiCompMode::Multiband));
        for (int b = 0; b < duskaudio::kMultiCompBands; ++b)
        {
            dsp->setMultibandParameter(b, Band::Threshold, -38.0f);
            dsp->setMultibandParameter(b, Band::Attack, 0.1f);
        }
        dsp->prepare(48000.0, frames);
    }
    float left[frames], right[frames], key[frames], a[2][frames], b[2][frames];
    const float* input[]{left, right};
    const float* external[]{left, key};
    float* outA[]{a[0], a[1]};
    float* outB[]{b[0], b[1]};
    for (int block = 0; block < 24; ++block)
    {
        if (block == 0 || block == 20)
        {
            shared.reset();
            reference.reset();
            Access::forceSeparateDetector(reference);
        }
        for (int i = 0; i < frames; ++i)
        {
            const int n = block * frames + i;
            left[i] = 0.4f * std::sin(0.14f * n);
            right[i] = 0.6f * std::sin(0.012f * n) + 0.1f * std::cos(0.65f * n);
            key[i] = 0.03f * std::cos(0.37f * n);
        }
        for (auto* dsp : {&shared, &reference})
        {
            dsp->setExternalSidechain(block >= 6 && block < 10);
            dsp->setParameter(MultiCompDSP::Parameter::Crossover1, block < 3 ? 90.0f : 220.0f);
        }
        shared.processBlockExternal(input, external, outA, 2, frames);
        reference.processBlockExternal(input, external, outB, 2, frames);
        const bool split = Access::separateDetector(shared);
        const float gr = shared.getGainReduction();
        const bool equal = std::memcmp(a, b, sizeof a) == 0 && gr == reference.getGainReduction();
        std::printf("multiband detector block %d separate %d GR %.6f equal %d\n", block, split, gr, equal);
        require(split == (block >= 6 && block < 20), "only a reset rejoins divergent detector histories");
        require(equal && (block != 5 || gr < -1.0f), "driven detector matches continuous independent filtering");
    }
}

// The first 0 dB side-chain high shelf corners from 8 kHz up, in 100 Hz steps, whose coefficients round short of
// unity and are exactly unity at this rate. The rounding depends on the platform's maths, so the tests find them.
struct FlatShelfCorners { float inexact, unity; };

FlatShelfCorners flatHighShelfCorners(double rate)
{
    const auto exact = [rate](float corner) {
        const auto c = duskaudio::Biquad::shelfSlope1(rate, corner, 0.0f, true);
        return c.b0 == 1.0f && c.b1 == c.a1 && c.b2 == c.a2;
    };
    FlatShelfCorners corners{8000.0f, 8000.0f};
    while (corners.inexact < 16000.0f && exact(corners.inexact))
        corners.inexact += 100.0f;
    while (corners.unity < 16000.0f && !exact(corners.unity))
        corners.unity += 100.0f;
    requireStructure(!exact(corners.inexact) && exact(corners.unity),
                     "the side-chain has a 0 dB high shelf of each kind at the test rate");
    return corners;
}

// The internal key skips its shelves while both are flat and at rest, except in Opto and at FET's Ratio All on the
// Measured curve (whose running outputs are unchanged) and on VCA's tilt path (which is unchanged). A 0 dB high shelf
// can round a0 * (1 / a0) one ulp short of unity (the default 8 kHz one usually does at 48 kHz), so it matches a 0 dB
// shelf whose coefficients are exactly unity only where the flat key is skipped. In their default settings FET, Bus and
// FET Blue detect without this key, so each mode then hands over to Digital, which reads it: a mode that ran the
// inexact shelf leaves a tail that Digital cannot skip. Each case runs in stereo (both channels' shelves at once)
// and in mono (the per-channel path). Only the internal key is skipped: with an external key every mode keeps both
// shelves, and with True Peak those it acts in (Digital, but not FET, Bus and FET Blue, which detect the track without
// it); each case turns either off at the handover.
void testFlatKeySkipsInexactShelf()
{
    using duskaudio::MultiCompMode;
    using P = MultiCompDSP::Parameter;
    constexpr double rate = 48000.0;
    constexpr int frames = 128;
    constexpr int handover = 64;
    const FlatShelfCorners corners = flatHighShelfCorners(rate);
    enum class Gate { None, ExternalKey, TruePeak };
    enum class All { Off, Modern, Measured };   // FET BLACK's Ratio All, and its Curve
    struct Case { MultiCompMode mode; const char* name; All all; Gate gate; bool skipsFlatKey; };
    const Case cases[]{
        {MultiCompMode::Opto, "Opto", All::Off, Gate::None, false},
        {MultiCompMode::FET, "FET", All::Off, Gate::None, true},
        {MultiCompMode::VCA, "VCA", All::Off, Gate::None, false},
        {MultiCompMode::Bus, "Bus", All::Off, Gate::None, true},
        {MultiCompMode::FetBlue, "FET Blue", All::Off, Gate::None, true},
        {MultiCompMode::StudioVCA, "Studio VCA", All::Off, Gate::None, true},
        {MultiCompMode::Digital, "Digital", All::Off, Gate::None, true},
        {MultiCompMode::Multiband, "Multiband", All::Off, Gate::None, true},
        {MultiCompMode::FET, "FET All", All::Modern, Gate::None, true},
        {MultiCompMode::FET, "FET All, Measured", All::Measured, Gate::None, false},
        {MultiCompMode::FET, "FET external key", All::Off, Gate::ExternalKey, false},
        {MultiCompMode::Bus, "Bus external key", All::Off, Gate::ExternalKey, false},
        {MultiCompMode::FetBlue, "FET Blue external key", All::Off, Gate::ExternalKey, false},
        {MultiCompMode::FET, "FET True Peak", All::Off, Gate::TruePeak, true},
        {MultiCompMode::Bus, "Bus True Peak", All::Off, Gate::TruePeak, true},
        {MultiCompMode::FetBlue, "FET Blue True Peak", All::Off, Gate::TruePeak, true},
        {MultiCompMode::Digital, "Digital True Peak", All::Off, Gate::TruePeak, false}};
    static_assert(std::size(cases) == duskaudio::kMultiCompModes + 9,
                  "every mode, then FET at Ratio All on both curves, both gates in FET, Bus and FET Blue, and True Peak "
                  "where the key reaches it");
    const auto compress = [](MultiCompDSP& dsp, MultiCompMode mode) {
        switch (mode)
        {
            case MultiCompMode::Opto: dsp.setParameter(P::OptoPeakReduction, 60.0f); break;
            case MultiCompMode::FET:
            case MultiCompMode::FetBlue: dsp.setParameter(P::FetInput, 20.0f); break;
            case MultiCompMode::Bus: dsp.setParameter(P::BusThreshold, -20.0f); break;
            case MultiCompMode::StudioVCA: dsp.setParameter(P::StudioVcaThreshold, -25.0f); break;
            case MultiCompMode::Digital: dsp.setParameter(P::DigitalThreshold, -30.0f); break;
            case MultiCompMode::Multiband:
                for (int band = 0; band < duskaudio::kMultiCompBands; ++band)
                    dsp.setMultibandParameter(band, MultiCompDSP::MultibandParameter::Threshold, -38.0f);
                break;
            case MultiCompMode::VCA: break;
        }
    };
    for (const auto& [mode, name, all, gate, skipsFlatKey] : cases)
        for (const int channels : {2, 1})
        {
            MultiCompDSP shelved, identity;
            for (auto* dsp : {&shelved, &identity})
            {
                compress(*dsp, MultiCompMode::Digital);
                compress(*dsp, mode);
                if (all != All::Off)
                {
                    dsp->setParameter(P::FetRatio, 4.0f);
                    dsp->setParameter(P::FetCurve, all == All::Measured ? 1.0f : 0.0f);
                    dsp->setParameter(P::StereoLink, 100.0f);
                    dsp->setParameter(P::StereoLinkMode, 0.0f);
                }
                dsp->setParameter(P::ExternalSidechain, gate == Gate::ExternalKey ? 1.0f : 0.0f);
                dsp->setParameter(P::TruePeakEnable, gate == Gate::TruePeak ? 1.0f : 0.0f);
                dsp->setMode(static_cast<int>(mode));
                dsp->prepare(rate, frames);
            }
            shelved.setParameter(P::ScHighFreq, corners.inexact);
            identity.setParameter(P::ScHighFreq, corners.unity);
            float left[frames], right[frames], key[frames], a[2][frames]{}, b[2][frames]{};
            const float* input[]{left, right};
            const float* sidechain[]{key, key};
            float* outA[]{a[0], a[1]};
            float* outB[]{b[0], b[1]};
            bool equal = true;
            float deepest = 0.0f, deepestDigital = 0.0f;
            for (int block = 0; block < 2 * handover; ++block)
            {
                if (block == handover)
                    for (auto* dsp : {&shelved, &identity})
                    {
                        dsp->setParameter(P::ExternalSidechain, 0.0f);
                        dsp->setParameter(P::TruePeakEnable, 0.0f);
                        dsp->setMode(static_cast<int>(MultiCompMode::Digital));
                    }
                for (int i = 0; i < frames; ++i)
                {
                    const int n = block * frames + i;
                    const float level = (n / 3000) % 2 == 0 ? 0.9f : 0.05f;
                    left[i] = level * std::sin(0.031f * static_cast<float>(n));
                    right[i] = level * std::sin(0.047f * static_cast<float>(n) + 0.4f);
                    key[i] = level * std::sin(0.023f * static_cast<float>(n) + 1.1f);
                }
                shelved.processBlockExternal(input, sidechain, outA, channels, frames);
                identity.processBlockExternal(input, sidechain, outB, channels, frames);
                equal = equal && std::memcmp(a, b, sizeof a[0] * static_cast<size_t>(channels)) == 0
                    && shelved.getGainReduction() == identity.getGainReduction();
                float& depth = block < handover ? deepest : deepestDigital;
                depth = std::min(depth, shelved.getGainReduction());
            }
            std::printf("flat key %s, %d ch, then Digital: shelves %.0f / %.0f Hz, equal %d, "
                        "deepest GR %.3f / %.3f dB\n",
                        name, channels, static_cast<double>(corners.inexact), static_cast<double>(corners.unity),
                        equal, static_cast<double>(deepest), static_cast<double>(deepestDigital));
            require(deepest < -1.0f && deepestDigital < -1.0f,
                    "the flat-key comparison compresses before and after the handover");
            require(equal == skipsFlatKey, skipsFlatKey
                        ? "a skipped flat internal key gives the same output whatever its shelf frequency"
                        : "Opto, VCA, FET at Ratio All on the Measured curve, an external key and Digital's True Peak keep "
                          "the flat shelves' response");
        }
}

// The flat key skips the shelves only from rest. After a boost returns to 0 dB, a section still holds the tail of
// what it last did: canBypass(true) must refuse, and the stereo block path must play the tail out as the
// per-channel path does. Each section is checked on its own, with both shelves at corners whose 0 dB coefficients
// are exact, so no section but the boosted one holds any state. A reset brings the skip back.
void testFlatKeyKeepsShelfTail()
{
    constexpr double rate = 48000.0, kTwoPi = 6.283185307179586476925286766559;
    constexpr int kBlock = 61, kBlocks = 10;
    constexpr float lowCorner = 100.0f;
    const float highCorner = flatHighShelfCorners(rate).unity;
    for (const bool lowSection : {true, false})
    {
        std::array<duskaudio::MultiCompSidechainEQ, 2> pair, single;
        const auto setGain = [&](float gainDb) {
            for (auto* eqs : {&pair, &single})
                for (auto& eq : *eqs)
                {
                    eq.setLowShelf(lowCorner, lowSection ? gainDb : 0.0f);
                    eq.setHighShelf(highCorner, lowSection ? 0.0f : gainDb);
                }
        };
        for (auto* eqs : {&pair, &single})
            for (auto& eq : *eqs)
                eq.prepare(rate);
        setGain(0.0f);
        requireStructure(pair[0].canBypass(false) && pair[1].canBypass(false),
                         "the tail test's shelves are exact identities at 0 dB");
        setGain(6.0f);
        std::array<float, kBlock> left{}, right{};
        for (int block = 0; block < kBlocks; ++block)
        {
            for (int i = 0; i < kBlock; ++i)
            {
                const double t = static_cast<double>(block * kBlock + i) / rate;
                const auto at = static_cast<size_t>(i);
                left[at] = static_cast<float>(0.4 * std::sin(kTwoPi * 90.0 * t) + 0.1 * std::sin(kTwoPi * 7000.0 * t));
                right[at] = static_cast<float>(0.3 * std::sin(kTwoPi * 210.0 * t));
            }
            std::array<float, kBlock> pairLeft = left, pairRight = right;
            duskaudio::MultiCompSidechainEQ::processPair(pair[0], pair[1], pairLeft.data(), pairRight.data(), kBlock,
                                                         true);
            for (int i = 0; i < kBlock; ++i)
            {
                single[0].process(left[static_cast<size_t>(i)]);
                single[1].process(right[static_cast<size_t>(i)]);
            }
        }
        setGain(0.0f);
        const bool tailRefused = !pair[0].canBypass(true) && !pair[1].canBypass(true);
        std::array<float, kBlock> pairLeft{}, pairRight{};
        duskaudio::MultiCompSidechainEQ::processPair(pair[0], pair[1], pairLeft.data(), pairRight.data(), kBlock, true);
        bool identical = true;
        float tail = 0.0f;
        for (int i = 0; i < kBlock; ++i)
        {
            const auto at = static_cast<size_t>(i);
            const float l = single[0].process(0.0f);
            const float r = single[1].process(0.0f);
            identical = identical && std::memcmp(&l, &pairLeft[at], sizeof l) == 0
                && std::memcmp(&r, &pairRight[at], sizeof r) == 0;
            tail = std::max({tail, std::abs(pairLeft[at]), std::abs(pairRight[at])});
        }
        for (auto& eq : pair)
            eq.reset();
        const bool resetSkips = pair[0].canBypass(true) && pair[1].canBypass(true);
        std::printf("flat key tail, %s shelf (%.0f / %.0f Hz): tail refused %d, tail peak %.3e, identical %d, "
                    "reset skips %d\n", lowSection ? "low" : "high", static_cast<double>(lowCorner),
                    static_cast<double>(highCorner), tailRefused, static_cast<double>(tail), identical, resetSkips);
        require(tailRefused, "a flat key keeps a shelf's tail after it returns to 0 dB");
        require(tail > 0.0f && identical, "the stereo block path plays that tail out as the per-channel path does");
        require(resetSkips, "a reset brings the flat key's skip back");
    }
}

void testSettledBypassClearsGainReductionMeters()
{
    MultiCompDSP dsp;
    dsp.prepare(48000.0, 256);
    dsp.setMode(static_cast<int>(duskaudio::MultiCompMode::Multiband));
    dsp.setParameter(MultiCompDSP::Parameter::NoiseEnable, 0.0f);
    for (int band = 0; band < duskaudio::kMultiCompBands; ++band)
    {
        dsp.setMultibandParameter(band, MultiCompDSP::MultibandParameter::Threshold, -40.0f);
        dsp.setMultibandParameter(band, MultiCompDSP::MultibandParameter::Ratio, 20.0f);
        dsp.setMultibandParameter(band, MultiCompDSP::MultibandParameter::Attack, 0.1f);
    }
    std::vector<float> input(256, 0.8f), output(256);
    const float* ip[] = {input.data()}; float* op[] = {output.data()};
    for (int block = 0; block < 80; ++block) dsp.processBlock(ip, op, 1, 256);
    const float activeMaster = dsp.getGainReduction();
    const float activeBand = dsp.getBandGainReduction(0);
    dsp.setBypass(true);
    for (int block = 0; block < 10; ++block) dsp.processBlock(ip, op, 1, 256);
    float bypassBandMagnitude = 0.0f;
    for (int band = 0; band < duskaudio::kMultiCompBands; ++band)
        bypassBandMagnitude = std::max(bypassBandMagnitude, std::abs(dsp.getBandGainReduction(band)));
    std::printf("settled bypass GR: active master %.4f band0 %.4f; bypass master %.4f max-band %.4f\n",
                activeMaster, activeBand, dsp.getGainReduction(), bypassBandMagnitude);
    require(activeMaster < -1.0f && activeBand < -1.0f, "meter test establishes active multiband compression");
    require(dsp.getGainReduction() == 0.0f && bypassBandMagnitude == 0.0f,
            "settled bypass clears master and per-band gain-reduction meters");
}
}

// A first prepare whose arguments match the member defaults (48 kHz, factor 1)
// must still do the one-time setup. It previously returned early, leaving the
// Digital lookahead ring buffer empty, and the first Digital block then wrote
// past the end of it and divided by its zero size.
void testPrepareAtDefaultRateAndFactor()
{
    MultiCompDSP dsp;
    dsp.setOversampling(0);                     // factor 1, the member default
    dsp.prepare(48000.0, 256);                  // 48 kHz, also the member default
    dsp.setMode(static_cast<int>(duskaudio::MultiCompMode::Digital));
    dsp.setParameter(MultiCompDSP::Parameter::DigitalLookahead, 5.0f);
    dsp.setParameter(MultiCompDSP::Parameter::DigitalThreshold, -30.0f);

    std::array<float, 256> left{}, right{};
    for (int i = 0; i < 256; ++i)
        left[static_cast<size_t>(i)] = right[static_cast<size_t>(i)]
            = 0.5f * std::sin(2.0f * kPi * 220.0f * static_cast<float>(i) / 48000.0f);

    float* io[2] = {left.data(), right.data()};
    const float* in[2] = {left.data(), right.data()};
    for (int block = 0; block < 8; ++block)
        dsp.processBlock(in, io, 2, 256);

    for (int i = 0; i < 256; ++i)
    {
        require(std::isfinite(left[static_cast<size_t>(i)]), "default-rate prepare left finite");
        require(std::isfinite(right[static_cast<size_t>(i)]), "default-rate prepare right finite");
    }
    std::puts("prepare at default rate/factor: initialised, Digital lookahead safe");
}

void testOptoExternalKeyRouting()
{
    using P = MultiCompDSP::Parameter;
    // The same centred signal sees a left-only key in Dual Mono, a
    // side-only key in M/S, then a mid-only key in a fresh M/S instance.
    const auto render = [](int route, float rightKey) {
        constexpr int frames = 127;
        MultiCompDSP dsp;
        dsp.setOversampling(2);
        dsp.prepare(48000.0, frames);
        dsp.setMode(static_cast<int>(duskaudio::MultiCompMode::Opto));
        dsp.setExternalSidechain(true);
        dsp.setParameter(P::StereoLinkMode, static_cast<float>(route));
        dsp.setParameter(P::OptoPeakReduction, 70.0f);
        dsp.setParameter(P::OptoGain, 25.0f);
        dsp.setParameter(P::NoiseEnable, 0.0f);
        float audio[frames], left[frames], right[frames], a[frames], b[frames];
        const float* inputs[]{audio, audio};
        const float* keys[]{left, right};
        float* outputs[]{a, b};
        std::array<double, 2> energy{};
        for (int block = 0; block < 32; ++block)
        {
            for (int i = 0; i < frames; ++i)
            {
                const float t = static_cast<float>(block * frames + i) / 48000.0f;
                audio[i] = 0.1f * std::sin(2.0f * kPi * 440.0f * t);
                left[i] = 0.7f * std::sin(2.0f * kPi * 997.0f * t);
                right[i] = rightKey * left[i];
            }
            dsp.processBlockExternal(inputs, keys, outputs, 2, frames);
            if (block >= 24)
                for (int i = 0; i < frames; ++i)
                {
                    energy[0] += a[i] * a[i];
                    energy[1] += b[i] * b[i];
                }
        }
        return energy;
    };
    const auto dual = render(2, 0.0f);
    const auto side = render(1, -1.0f);
    const auto mid = render(1, 1.0f);
    std::printf("Opto external energy dual %.6f/%.6f side %.6f/%.6f mid %.6f/%.6f\n",
                dual[0], dual[1], side[0], side[1], mid[0], mid[1]);
    require(dual[1] > 0.01 && dual[0] < dual[1] * 0.25,
            "left-only external key ducks only the left channel in Dual Mono");
    require(side[0] > 0.01 && side[1] > 0.01 && mid[0] < side[0] * 0.25 && mid[1] < side[1] * 0.25,
            "only a mid key ducks centred Opto audio in Mid-Side");
}

void testOptoStereoDetectorIsolation()
{
    duskaudio::MultiCompModes modes;
    require(optoStageMatchesSamples(modes), "Opto block filter matches individual samples");
    duskaudio::MultiCompParameterState parameters;
    modes.prepare(48000.0, 256, 1);
    parameters.optoPeakReduction.store(100.0f, std::memory_order_relaxed);

    for (int i = 0; i < 16384; ++i)
    {
        const float left = 0.8f * std::sin(2.0f * kPi * 997.0f * static_cast<float>(i) / 48000.0f);
        (void)modes.process(duskaudio::MultiCompMode::Opto, left, 0, left, parameters);
        (void)modes.process(duskaudio::MultiCompMode::Opto, 0.0f, 1, 0.0f, parameters);
    }

    const float leftGr = modes.gainReduction(duskaudio::MultiCompMode::Opto, 0);
    const float rightGr = modes.gainReduction(duskaudio::MultiCompMode::Opto, 1);
    std::printf("opto stereo isolation: active-left GR %.4f; silent-right GR %.9g dB\n", leftGr, rightGr);
    require(leftGr < -0.5f, "Opto isolation stimulus establishes left-channel gain reduction");
    require(std::abs(rightGr) < 1.0e-7f, "left-only Opto signal does not alter right detector gain reduction");

    // Compare the paired pre-stage against two independent detector steps.
    // At 192 kHz a single mono step puts the half-rate clocks out of phase.
    duskaudio::MultiCompModes pair, separate;
    int differences = 0;
    float peak = 0.0f;
    for (double rate : {48000.0, 192000.0})
        for (bool limit : {false, true})
            for (bool monoFirst : {false, true})
            {
                parameters.optoLimit.store(limit, std::memory_order_relaxed);
                for (auto* engine : {&pair, &separate})
                {
                    engine->prepare(rate, 256, 1);
                    engine->reset();
                    engine->setOptoLinkWeight(0.0f);
                    duskaudio::MultiCompModes::OptoStageFeed discard;
                    if (monoFirst)
                        engine->optoPreStage(0.5f, 0, 0.5f, parameters, discard);
                }
                for (int i = 0; i < 4096; ++i)
                {
                    const std::array<float, 2> x{{0.8f * std::sin(0.13f * i), 0.04f * std::sin(0.053f * i)}};
                    duskaudio::MultiCompModes::OptoStageFeed actual[2], expected;
                    pair.optoPreStagePair(x, x, parameters, actual[0], actual[1]);
                    for (int ch = 0; ch < 2; ++ch)
                    {
                        separate.optoPreStage(x[ch], ch, x[ch], parameters, expected);
                        peak = std::max(peak, std::abs(expected.input));
                        if (actual[ch].input != expected.input) ++differences;
                    }
                }
            }
    std::printf("Opto independent channels: reference peak %.6f, %d unequal samples\n", peak, differences);
    require(peak > 0.01f && differences == 0, "paired Opto follows separate channels after stereo and mono starts");

    // Compare all audio phases against the per-sample path. The detector
    // reads the second key of each pair, while makeup follows the host ramp.
    using Feed = decltype(pair)::OptoStageFeed;
    constexpr int frames = 37;
    float audio[2][4 * frames]{}, keys[2][4 * frames]{}, knobs[frames]{};
    Feed feeds[2][4 * frames];
    int mismatches = 0;
    float peakInput = 0.0f;
    for (int i = 0; i < frames; ++i)
        knobs[i] = i == 9 ? 0.0f : 10.0f + 0.5f * i;
    for (const int factor : {2, 4})
    {
        for (auto* engine : {&pair, &separate})
        {
            engine->prepare(192000.0 / factor, frames, factor);
            engine->setOptoLinkWeight(0.7f);
        }
        for (int block = 0; block < 3; ++block)
        {
            parameters.optoLimit.store(block == 1, std::memory_order_relaxed);
            for (int k = 0; k < frames * factor; ++k)
            {
                const int t = block * frames * factor + k;
                audio[0][k] = 0.2f * std::sin(0.03f * t);
                audio[1][k] = 0.3f * std::cos(0.07f * t);
                keys[0][k] = 0.8f * std::sin(0.19f * t);
                keys[1][k] = 0.4f * std::cos(0.11f * t);
            }
            const bool processed = pair.tryOptoPreStagePairBlock(audio[0], audio[1], keys[0], keys[1],
                parameters, knobs, frames, feeds[0], feeds[1]);
            if (!processed) { ++mismatches; continue; }
            for (int k = 0; k < frames * factor; ++k)
            {
                Feed expected[2];
                const std::array<float, 2> key{{keys[0][k], keys[1][k]}};
                parameters.optoGain.store(knobs[k / factor], std::memory_order_relaxed);
                separate.optoPreStagePair({{audio[0][k], audio[1][k]}}, key, parameters, expected[0], expected[1]);
                for (int ch = 0; ch < 2; ++ch)
                {
                    peakInput = std::max(peakInput, std::abs(expected[ch].input));
                    if (feeds[ch][k].input != expected[ch].input || feeds[ch][k].muted != expected[ch].muted)
                        ++mismatches;
                }
            }
        }
    }
    std::printf("Opto block phases peak %.6f, %d mismatches\n", peakInput, mismatches);
    require(peakInput > 0.01f && mismatches == 0, "Opto half-rate blocks match every individual audio phase");
}

void testHardwareRateRefreshAfterOversamplingChange()
{
    const duskaudio::MultiCompMode hardwareModes[] = {
        duskaudio::MultiCompMode::Opto, duskaudio::MultiCompMode::FET,
        duskaudio::MultiCompMode::Bus, duskaudio::MultiCompMode::FetBlue,
        duskaudio::MultiCompMode::StudioVCA};
    duskaudio::MultiCompParameterState parameters;
    parameters.optoPeakReduction.store(0.0f, std::memory_order_relaxed);
    parameters.fetInput.store(10.0f, std::memory_order_relaxed);
    parameters.studioVcaThreshold.store(-30.0f, std::memory_order_relaxed);

    static constexpr int frames = 8192, block = 256;
    std::vector<float> input(frames);
    for (int i = 0; i < frames; ++i)
        input[static_cast<size_t>(i)] = 0.2f * std::sin(2.0f * kPi * 997.0f * static_cast<float>(i) / 48000.0f);
    // One channel at the host rate, the way MultiCompDSP runs the mode: the FET modes and Studio VCA a block at a time,
    // the others sample by sample.
    const auto render = [&](duskaudio::MultiCompModes& engine, duskaudio::MultiCompMode mode) {
        std::vector<float> out(input);
        const std::array<float, block> outputDb{};
        std::array<float, block> easing{}, done{};
        std::array<float, block + duskaudio::MultiCompModes::kFetPast> follow{};
        const float late[4]{};
        for (int at = 0; at < frames; at += block)
        {
            float* audio[]{out.data() + at};
            if (mode == duskaudio::MultiCompMode::FET || mode == duskaudio::MultiCompMode::FetBlue)
            {
                float *ease[]{easing.data()}, *followed[]{follow.data()}, *results[]{done.data()};
                engine.reduceFetBlock(mode, 1, parameters, 0.0f, block, audio, nullptr, ease, followed);
                engine.finishFetBlock(mode, 1, block, 1, late, outputDb.data(), audio, followed, results);
                std::copy(done.begin(), done.end(), audio[0]);
            }
            else if (mode == duskaudio::MultiCompMode::StudioVCA)
            {
                for (int i = 0; i < block; ++i) easing[static_cast<size_t>(i)] = std::abs(audio[0][i]);
                engine.studioVcaGains(0, easing.data(), block, parameters, done.data());
                for (int i = 0; i < block; ++i) audio[0][i] *= done[static_cast<size_t>(i)];
            }
            else
                for (int i = 0; i < block; ++i)
                    audio[0][i] = engine.process(mode, audio[0][i], 0, audio[0][i], parameters);
        }
        return out;
    };

    for (const auto mode : hardwareModes)
    {
        duskaudio::MultiCompModes switched, fresh;
        switched.prepare(48000.0, block, 2);
        switched.setRate(48000.0, 1);
        switched.reset();
        fresh.prepare(48000.0, block, 1);
        fresh.reset();

        const std::vector<float> a = render(switched, mode), b = render(fresh, mode);
        float maxDelta = 0.0f, signalPeak = 0.0f, change = 0.0f;
        for (size_t i = 0; i < a.size(); ++i)
        {
            const float delta = std::abs(a[i] - b[i]);
            maxDelta = std::isfinite(delta) ? std::max(maxDelta, delta) : std::numeric_limits<float>::infinity();
            signalPeak = std::max(signalPeak, std::max(std::abs(a[i]), std::abs(b[i])));
            change = std::max(change, std::abs(b[i] - input[i]));
        }
        std::printf("hardware rate refresh: mode=%d max_delta=%.9g, %.3g off the input\n", static_cast<int>(mode), maxDelta,
                    change);
        require(signalPeak > 1.0e-4f && change > 1.0e-3f, "hardware rate-refresh comparison runs the mode");
        require(maxDelta < 1.0e-7f, "oversampling rate switch matches freshly prepared hardware coefficients");
    }
}

void testOptoExposureTimebaseSurvivesRateChange()
{
    duskaudio::MultiCompParameterState parameters;
    parameters.optoPeakReduction.store(70.0f, std::memory_order_relaxed);
    parameters.optoGain.store(duskaudio::optoGainDbToKnob(0.0f),
                              std::memory_order_relaxed);
    duskaudio::MultiCompModes switched;
    duskaudio::MultiCompModes reference;
    switched.prepare(48000.0, 256, 1);
    reference.prepare(48000.0, 256, 2);
    constexpr float kAmplitude = 0.6309573445f; // -4 dBFS
    constexpr double kFrequency = 997.0;
    double switchedTime = 0.0;
    auto processDuration = [&](duskaudio::MultiCompModes& modes,
                               double rate, double seconds, double& time) {
        const int samples = static_cast<int>(std::lround(rate * seconds));
        for (int sample = 0; sample < samples; ++sample)
        {
            const float input = kAmplitude * std::sin(
                2.0 * static_cast<double>(kPi) * kFrequency * time);
            (void)modes.process(duskaudio::MultiCompMode::Opto,
                                input, 0, input, parameters);
            time += 1.0 / rate;
        }
    };
    processDuration(switched, 48000.0, 0.010, switchedTime);
    switched.setRate(48000.0, 2);
    processDuration(switched, 96000.0, 0.015, switchedTime);

    double referenceTime = 0.0;
    processDuration(reference, 96000.0, 0.025, referenceTime);
    const float switchedGr = switched.gainReduction(
        duskaudio::MultiCompMode::Opto, 0);
    const float referenceGr = reference.gainReduction(
        duskaudio::MultiCompMode::Opto, 0);
    const float delta = switchedGr - referenceGr;
    std::printf("opto exposure rate switch: 10 ms@48 + 15 ms@96 %.6f dB; "
                "25 ms@96 %.6f dB; delta %+.6f dB\n",
                switchedGr, referenceGr, delta);
    require(std::abs(delta) < 0.20f,
            "Opto exposure keeps its physical time across an oversampling-rate change");
}

void testOptoFastChargeIsOversamplingInvariant()
{
    duskaudio::MultiCompParameterState parameters;
    parameters.optoPeakReduction.store(70.0f, std::memory_order_relaxed);
    parameters.optoGain.store(duskaudio::kOptoGainUnityKnob,
                              std::memory_order_relaxed);
    constexpr float kAmplitude = 0.6309573445f; // -4 dBFS peak
    std::array<float, 3> reductions{};
    size_t row = 0;
    for (const int factor : {1, 2, 4})
    {
        duskaudio::MultiCompModes modes;
        modes.prepare(48000.0, 1, factor);
        const int samples = static_cast<int>(
            std::lround(0.00025 * 48000.0 * factor));
        for (int sample = 0; sample < samples; ++sample)
        {
            const float input = kAmplitude * std::sin(
                2.0f * kPi * 1000.0f * static_cast<float>(sample)
                    / static_cast<float>(48000 * factor));
            modes.process(duskaudio::MultiCompMode::Opto,
                          input, 0, input, parameters);
        }
        reductions[row++] = -modes.gainReduction(
            duskaudio::MultiCompMode::Opto, 0);
    }
    const auto spread = std::minmax_element(reductions.begin(), reductions.end());
    const float difference = *spread.second - *spread.first;
    std::printf("opto fast-charge rate parity: 1x %.6f dB 2x %.6f dB "
                "4x %.6f dB spread %.6f dB\n",
                reductions[0], reductions[1], reductions[2], difference);
    require(*spread.first > 0.1f && difference < 0.25f,
            "Opto isolated fast charge preserves physical time across oversampling factors");
}

float renderSoloedHighFrequencyPeak(float mix)
{
    constexpr int blockSize = 256;
    MultiCompDSP dsp;
    dsp.setMode(static_cast<int>(duskaudio::MultiCompMode::Multiband));
    dsp.setParameter(MultiCompDSP::Parameter::MbMix, mix);
    dsp.setParameter(MultiCompDSP::Parameter::MbOutput, 0.0f);
    dsp.setParameter(MultiCompDSP::Parameter::Distortion, 0.0f);
    dsp.setParameter(MultiCompDSP::Parameter::NoiseEnable, 0.0f);
    dsp.setMultibandParameter(0, MultiCompDSP::MultibandParameter::Solo, 1.0f);
    for (int band = 0; band < duskaudio::kMultiCompBands; ++band)
    {
        dsp.setMultibandParameter(band, MultiCompDSP::MultibandParameter::Threshold, 0.0f);
        dsp.setMultibandParameter(band, MultiCompDSP::MultibandParameter::Ratio, 1.0f);
        dsp.setMultibandParameter(band, MultiCompDSP::MultibandParameter::Makeup, 0.0f);
    }
    dsp.prepare(48000.0, blockSize);

    std::array<float, blockSize> input{}, output{};
    const float* inputs[] = {input.data()};
    float* outputs[] = {output.data()};
    float peak = 0.0f;
    for (int block = 0; block < 100; ++block)
    {
        for (int i = 0; i < blockSize; ++i)
        {
            const int sample = block * blockSize + i;
            input[static_cast<size_t>(i)] = 0.5f * std::sin(
                2.0f * kPi * 12000.0f * static_cast<float>(sample) / 48000.0f);
        }
        dsp.processBlock(inputs, outputs, 1, blockSize);
        if (block == 99)
            for (float sample : output) peak = std::max(peak, std::abs(sample));
    }
    return peak;
}

void testMultibandSoloMasksDryReference()
{
    const float halfMixPeak = renderSoloedHighFrequencyPeak(50.0f);
    const float wetPeak = renderSoloedHighFrequencyPeak(100.0f);
    const float delta = std::abs(halfMixPeak - wetPeak);
    std::printf("multiband solo dry mask: 50%% peak %.9g; wet peak %.9g; delta %.9g\n",
                halfMixPeak, wetPeak, delta);
    require(wetPeak < 0.01f, "low solo rejects a 12 kHz signal on the wet path");
    require(delta < 1.0e-5f, "multiband dry reference obeys the same solo mask as wet recombination");
}

void requireMultibandOutputSnapshotIsSingleLoad();

void testMultibandAutomationUsesOneStereoSnapshot()
{
    constexpr int blockSize = 32768;
    MultiCompDSP dsp;
    dsp.setMode(static_cast<int>(duskaudio::MultiCompMode::Multiband));
    dsp.setMix(100.0f);
    dsp.setParameter(MultiCompDSP::Parameter::NoiseEnable, 0.0f);
    dsp.setParameter(MultiCompDSP::Parameter::Distortion, 0.0f);
    for (int band = 0; band < duskaudio::kMultiCompBands; ++band)
    {
        dsp.setMultibandParameter(band, MultiCompDSP::MultibandParameter::Threshold, 0.0f);
        dsp.setMultibandParameter(band, MultiCompDSP::MultibandParameter::Ratio, 1.0f);
        dsp.setMultibandParameter(band, MultiCompDSP::MultibandParameter::Makeup, 0.0f);
    }
    dsp.prepare(48000.0, blockSize);

    std::vector<float> input(static_cast<size_t>(blockSize));
    std::vector<float> left(static_cast<size_t>(blockSize));
    std::vector<float> right(static_cast<size_t>(blockSize));
    for (int i = 0; i < blockSize; ++i)
        input[static_cast<size_t>(i)] = 0.01f * std::sin(2.0f * kPi * 997.0f * i / 48000.0f);
    const float* inputs[] = {input.data(), input.data()};
    float* outputs[] = {left.data(), right.data()};

    std::atomic<bool> writerReady{false};
    std::atomic<bool> stopWriter{false};
    std::atomic<unsigned> writes{0};
    std::thread writer([&] {
        writerReady.store(true, std::memory_order_release);
        while (!stopWriter.load(std::memory_order_acquire))
        {
            const unsigned write = writes.fetch_add(1, std::memory_order_relaxed);
            const float gainDb = (write & 1u) != 0u ? 12.0f : -12.0f;
            dsp.setParameter(MultiCompDSP::Parameter::MbOutput, gainDb);
            dsp.setMultibandParameter(0, MultiCompDSP::MultibandParameter::Makeup, gainDb);
        }
    });
    while (!writerReady.load(std::memory_order_acquire)
           || writes.load(std::memory_order_relaxed) < 100u)
        std::this_thread::yield();

    float worstDelta = 0.0f;
    float signalPeak = 0.0f;
    for (int block = 0; block < 16 && worstDelta < 1.0e-6f; ++block)
    {
        dsp.processBlock(inputs, outputs, 2, blockSize);
        for (int i = 0; i < blockSize; ++i)
        {
            worstDelta = std::max(worstDelta, std::abs(left[static_cast<size_t>(i)] - right[static_cast<size_t>(i)]));
            signalPeak = std::max(signalPeak, std::abs(left[static_cast<size_t>(i)]));
            signalPeak = std::max(signalPeak, std::abs(right[static_cast<size_t>(i)]));
        }
    }
    stopWriter.store(true, std::memory_order_release);
    writer.join();

    std::printf("multiband concurrent output/makeup: writes %u; signal peak %.9g; max L/R delta %.9g\n",
                writes.load(std::memory_order_relaxed), signalPeak, worstDelta);
    require(signalPeak > 1.0e-4f, "multiband stereo snapshot test processes nonzero signal");
    requireMultibandOutputSnapshotIsSingleLoad();
    require(worstDelta < 1.0e-6f,
            "multiband parameter automation applies one parameter snapshot to both channels");
}

std::vector<float> renderWithBlockSize(int oversampling, int blockSize, bool autoMakeup)
{
    constexpr int totalSamples = 16384;
    MultiCompDSP dsp;
    dsp.setMode(static_cast<int>(duskaudio::MultiCompMode::Digital));
    dsp.setOversampling(oversampling);
    dsp.setParameter(MultiCompDSP::Parameter::NoiseEnable, 0.0f);
    dsp.setParameter(MultiCompDSP::Parameter::DigitalThreshold, -12.0f);
    dsp.setParameter(MultiCompDSP::Parameter::DigitalRatio, 4.0f);
    dsp.setParameter(MultiCompDSP::Parameter::DigitalKnee, 0.0f);
    dsp.setParameter(MultiCompDSP::Parameter::DigitalAttack, 0.1f);
    dsp.setParameter(MultiCompDSP::Parameter::DigitalRelease, 50.0f);
    dsp.setParameter(MultiCompDSP::Parameter::AutoMakeup, autoMakeup ? 1.0f : 0.0f);
    dsp.prepare(48000.0, 512);

    std::vector<float> input(totalSamples), output(totalSamples);
    for (int i = 0; i < totalSamples; ++i)
    {
        const float modulation = 0.55f + 0.4f * std::sin(2.0f * kPi * 3.7f * i / 48000.0f);
        input[static_cast<size_t>(i)] = modulation
            * std::sin(2.0f * kPi * 997.0f * static_cast<float>(i) / 48000.0f);
    }
    for (int offset = 0; offset < totalSamples; offset += blockSize)
    {
        const int count = std::min(blockSize, totalSamples - offset);
        const float* inputs[] = {input.data() + offset};
        float* outputs[] = {output.data() + offset};
        dsp.processBlock(inputs, outputs, 1, count);
    }
    return output;
}

void testOversamplingBlockSizeInvariance()
{
    bool invariant = true;
    for (bool autoMakeup : {false, true})
    for (int oversampling : {0, 1, 2})
    {
        const auto large = renderWithBlockSize(oversampling, 512, autoMakeup);
        const auto small = renderWithBlockSize(oversampling, 128, autoMakeup);
        float largePeak = 0.0f;
        float smallPeak = 0.0f;
        for (size_t i = 0; i < large.size(); ++i)
        {
            largePeak = std::max(largePeak, std::abs(large[i]));
            smallPeak = std::max(smallPeak, std::abs(small[i]));
        }
        const float signalPeak = std::min(largePeak, smallPeak);
        require(signalPeak > 1.0e-4f, "oversampling block-invariance comparison produces output");
        float maxDelta = 0.0f;
        for (size_t i = 0; i < large.size(); ++i)
            maxDelta = std::max(maxDelta, std::abs(large[i] - small[i]));
        std::printf("oversampling block invariance: auto=%d os=%d signal_peak=%.9g max_delta=%.9g\n",
                    autoMakeup ? 1 : 0, oversampling, signalPeak, maxDelta);
        invariant = invariant && maxDelta < 1.0e-7f;
    }
    require(invariant,
            "oversampled render with Auto Makeup on and off is invariant between 512- and 128-sample blocks");
}

void testAllModesAreMonoSafe()
{
    constexpr int blockSize = 127;
    for (int mode = 0; mode < 8; ++mode)
    {
        MultiCompDSP dsp;
        dsp.setMode(mode);
        dsp.setOversampling(2);
        dsp.setParameter(MultiCompDSP::Parameter::GlobalLookahead, 3.0f);
        dsp.setParameter(MultiCompDSP::Parameter::DigitalLookahead, 4.0f);
        dsp.setParameter(MultiCompDSP::Parameter::StereoLinkMode, 0.0f);
        dsp.setParameter(MultiCompDSP::Parameter::ExternalSidechain, 1.0f);
        dsp.setParameter(MultiCompDSP::Parameter::NoiseEnable, 0.0f);
        dsp.prepare(48000.0, blockSize);
        std::array<float, blockSize> input{}, sidechain{}, output{};
        for (int i = 0; i < blockSize; ++i)
        {
            input[static_cast<size_t>(i)] = 0.4f * std::sin(2.0f * kPi * 431.0f * i / 48000.0f);
            sidechain[static_cast<size_t>(i)] = 0.7f * std::sin(2.0f * kPi * 997.0f * i / 48000.0f);
        }
        const float* inputs[] = {input.data()};
        const float* sidechains[] = {sidechain.data()};
        float* outputs[] = {output.data()};
        for (int block = 0; block < 20; ++block)
            dsp.processBlockExternal(inputs, sidechains, outputs, 1, blockSize);
        for (float sample : output)
            require(std::isfinite(sample), "mono processing remains finite in every mode");
    }
    std::puts("mono safety: all modes exercised with 4x, lookahead, external sidechain and stereo-link state");
}

float fetAttackPlain(float position)
{
    return 0.02f + (80.0f - 0.02f) * std::pow(
        std::clamp(position, 0.0f, 1.0f), 1.0f / 0.3f);
}

float fetReleasePlain(float position)
{
    return 50.0f + (1100.0f - 50.0f)
        * std::clamp(position, 0.0f, 1.0f);
}

void prepareReferenceFet(MultiCompDSP& dsp, double sampleRate, int blockSize,
                         float inputPosition = 0.8f,
                         float outputPosition = 0.625915527f,
                         int ratio = 0, float curve = 0.0f)
{
    dsp.setMode(static_cast<int>(duskaudio::MultiCompMode::FET));
    dsp.setMix(100.0f);
    dsp.setStereoLink(100.0f);
    dsp.setOversampling(kOversampling2xSetting);
    dsp.setParameter(MultiCompDSP::Parameter::SidechainHP, 0.0f);
    dsp.setParameter(MultiCompDSP::Parameter::TruePeakEnable, 0.0f);
    dsp.setParameter(MultiCompDSP::Parameter::ExternalSidechain, 0.0f);
    dsp.setParameter(MultiCompDSP::Parameter::AutoMakeup, 0.0f);
    dsp.setParameter(MultiCompDSP::Parameter::Distortion, 0.0f);
    dsp.setParameter(MultiCompDSP::Parameter::GlobalLookahead, 0.0f);
    dsp.setParameter(MultiCompDSP::Parameter::NoiseEnable, 0.0f);
    dsp.setParameter(MultiCompDSP::Parameter::FetInput,
                     -20.0f + 60.0f * inputPosition);
    dsp.setParameter(MultiCompDSP::Parameter::FetOutput,
                     -20.0f + 40.0f * outputPosition);
    dsp.setParameter(MultiCompDSP::Parameter::FetAttack, fetAttackPlain(0.5f));
    dsp.setParameter(MultiCompDSP::Parameter::FetRelease, fetReleasePlain(0.5f));
    dsp.setParameter(MultiCompDSP::Parameter::FetRatio, static_cast<float>(ratio));
    dsp.setParameter(MultiCompDSP::Parameter::FetCurve, curve);
    dsp.setParameter(MultiCompDSP::Parameter::FetTransient, 0.0f);
    dsp.setParameter(MultiCompDSP::Parameter::FetThreshold, -10.0f);
    dsp.prepare(sampleRate, blockSize);
}

float renderReferenceFetRmsDb(float inputDbfs, float inputPosition,
                              float outputPosition, int ratio,
                              double sampleRate = 48000.0,
                              int blockSize = 256,
                              float curve = 0.0f)
{
    const int totalSamples = static_cast<int>(std::lround(5.0 * sampleRate));
    const int measureStart = static_cast<int>(std::lround(3.0 * sampleRate));
    const int measureStop = static_cast<int>(std::lround(4.5 * sampleRate));
    MultiCompDSP dsp;
    prepareReferenceFet(dsp, sampleRate, blockSize,
                        inputPosition, outputPosition, ratio, curve);
    std::vector<float> input(static_cast<size_t>(blockSize));
    std::vector<float> output(static_cast<size_t>(blockSize));
    const float amplitude = duskaudio::decibelsToGain(inputDbfs);
    double power = 0.0;
    int measured = 0;
    for (int offset = 0; offset < totalSamples; offset += blockSize)
    {
        const int count = std::min(blockSize, totalSamples - offset);
        for (int sample = 0; sample < count; ++sample)
            input[static_cast<size_t>(sample)] = amplitude * std::sin(
                2.0f * kPi * 1000.0f * static_cast<float>(offset + sample)
                / static_cast<float>(sampleRate));
        const float* inputs[] = {input.data()};
        float* outputs[] = {output.data()};
        dsp.processBlock(inputs, outputs, 1, count);
        for (int sample = 0; sample < count; ++sample)
            if (offset + sample >= measureStart
                && offset + sample < measureStop)
            {
                const float value = output[static_cast<size_t>(sample)];
                power += static_cast<double>(value) * value;
                ++measured;
            }
    }
    require(measured == measureStop - measureStart,
            "FET reference render measures exactly the reference 3.0-4.5 second window");
    return duskaudio::gainToDecibels(static_cast<float>(
        std::sqrt(power / static_cast<double>(measured))));
}

// ---------------------------------------------------------------------------
// Vintage-FET flat gain against sample rate.
//
// `fetHardwareGain` is calibrated by `calibrateFetHardwareGain`, which measures
// the RMS of `inputTransformerFet -> outputTransformerFet -> fetConvolution`
// and inverts it. The vintage audio path applies that scalar to the
// CONVOLUTION ALONE (`MultiCompModes.hpp`: `if (!studio) out =
// fetConvolution.processSample(out, ch) * fetHardwareGain;`) -- the two
// transformers are Studio-path stages and never run here. The normalisation
// therefore inverts a three-stage response and is applied to a one-stage one,
// and because each stage's response depends on the rate, the residual differs
// per rate rather than cancelling as a constant.
//
// This measures the observable CONSEQUENCE rather than the coefficient: a
// zero-reduction sine at a level far below the knee should come out at the same
// level whatever the rate, since nothing else in the path is rate dependent at
// 1 kHz. A constant part of the miscalibration is harmless -- it was absorbed
// into `fetInputGainDb` when the static grid was fitted at 48 kHz -- so what
// this guards is the part that cannot be absorbed, the RATE DEPENDENCE.
//
// Re-measured 2026-08-26 on plugin de386c39bdd9. A previous handoff recorded
// this as "-0.010 dB at 96 k"; that number does not reproduce on the current
// build, which reads -0.002266 dB there and worst 0.003448 dB at 88.2 kHz.
//
// The miscalibration is real but its consequence is NOT, and that was measured
// rather than argued. Two deliberate breaks were run against this assertion:
//
//   `cacheHardwareGains` pinned to 48 kHz regardless of host rate,
//   so 96 kHz uses a gain calibrated for the wrong rate   -> 0.004662 dB, PASSES
//   `calibrateFetHardwareGain` probed at twice the rate   -> 0.003723 dB, PASSES
//
// Neither can breach the campaign's 0.02 dB tolerance, because the transformer
// and convolution responses this coefficient normalises are all but flat around
// the 1 kHz calibration tone. The constant part of the error is harmless in any
// case -- it was absorbed into `fetInputGainDb` when the static grid was fitted
// at 48 kHz -- so the item is closed as measured-and-immaterial rather than
// fixed. What remains asserted here is the regression: a synthetic 1 %-per-rate
// error in `fetHardwareGains` reads 0.083313 dB and fails, which is what proves
// this assertion is wired to the quantity it names.
void testFetSampleRateFlatGain()
{
    constexpr float probeDbfs = -60.0f;      // far below any knee: zero reduction
    constexpr float inputPosition = 0.2f;
    const float at48 = renderReferenceFetRmsDb(
        probeDbfs, inputPosition, 0.625915527f, 0, 48000.0, 256);
    std::printf("FET sample-rate flat gain: reference 48000 Hz -> %.6f dBFS\n",
                at48);
    double worst = 0.0;
    for (const double rate : {44100.0, 48000.0, 88200.0, 96000.0})
    {
        const float measured = renderReferenceFetRmsDb(
            probeDbfs, inputPosition, 0.625915527f, 0, rate, 256);
        const double delta = static_cast<double>(measured) - at48;
        worst = std::max(worst, std::abs(delta));
        std::printf("FET sample-rate flat gain: %8.0f Hz -> %.6f dBFS "
                    "delta %+.6f dB\n", rate, measured, delta);
    }
    std::printf("FET sample-rate flat gain: worst absolute delta %.6f dB\n",
                worst);
    require(worst < 0.02,
            "vintage FET flat gain is sample-rate independent within the "
            "campaign's 0.02 dB tolerance");
}

void testFetMeasuredControlTapers()
{
    struct Point { float position; float relativeDb; };
    constexpr std::array<Point, 4> inputPoints{{
        {0.2f, -33.678216f}, {0.5f, -13.389983f},
        {0.8f, -1.246802f}, {1.0f, 0.0f}}};
    constexpr std::array<Point, 4> outputPoints{{
        {0.2f, -55.024575f}, {0.5f, -21.810000f},
        {0.8f, -4.012500f}, {1.0f, 0.0f}}};
    const float inputReference = renderReferenceFetRmsDb(
        -72.0f, 1.0f, 1.0f, 0);
    const float outputReference = inputReference;
    float worstInputError = 0.0f;
    float worstOutputError = 0.0f;
    for (const auto& point : inputPoints)
    {
        const float measured = renderReferenceFetRmsDb(
            -72.0f, point.position, 1.0f, 0) - inputReference;
        std::printf("FET Input taper: position %.1f reference %+.6f measured %+.6f error %+.6f dB\n",
                    point.position, point.relativeDb, measured,
                    measured - point.relativeDb);
        worstInputError = std::max(worstInputError,
                                   std::abs(measured - point.relativeDb));
    }
    for (const auto& point : outputPoints)
    {
        const float measured = renderReferenceFetRmsDb(
            -72.0f, 1.0f, point.position, 0) - outputReference;
        std::printf("FET Output taper: position %.1f reference %+.6f measured %+.6f error %+.6f dB\n",
                    point.position, point.relativeDb, measured,
                    measured - point.relativeDb);
        worstOutputError = std::max(worstOutputError,
                                    std::abs(measured - point.relativeDb));
    }
    std::printf("FET measured tapers: input worst %.6f dB output worst %.6f dB\n",
                worstInputError, worstOutputError);
    require(worstInputError < 0.02f && worstOutputError < 0.02f,
            "vintage FET Input and Output reproduce the measured pot tapers");
}

void testFetMeasuredStaticSurface()
{
    struct Point
    {
        float inputPosition;
        float inputDbfs;
        int ratio;
        float referenceOutputDbfs;
    };
    // referenceOutputDbfs: the reference unit at Release .5, the Release renderReferenceFetRmsDb drives, captured
    // 2026-11-03 (fet/fixture_truth/capture_release_half.py), replacing the Release .666 capture.
    constexpr std::array<Point, 5> points{{
        {0.8f, -24.0f, 0, -15.837827f},
        {0.8f, -6.0f, 0, -12.803393f},
        {0.8f, -12.0f, 1, -14.180103f},
        {0.6f, -12.0f, 3, -13.338784f},
        {0.8f, -6.0f, 4, -14.629725f}
    }};
    float worstError = 0.0f;
    for (const auto& point : points)
    {
        const float measured = renderReferenceFetRmsDb(
            point.inputDbfs, point.inputPosition, 0.625915527f, point.ratio);
        const float error = measured - point.referenceOutputDbfs;
        worstError = std::max(worstError, std::abs(error));
        std::printf("FET static reference: ratio %d input %.1f/%.1f reference %.6f measured %.6f error %+.6f dB\n",
                    point.ratio, point.inputPosition, point.inputDbfs,
                    point.referenceOutputDbfs, measured, error);
    }
    require(worstError < 0.20f,
            "vintage FET representative static points stay within 0.20 dB of the live reference");
}

double renderFetKneeFundamentalDb(double frequencyHz, float inputDbfs,
                                  float inputPosition)
{
    constexpr double sampleRate = 48000.0;
    constexpr int blockSize = 256;
    constexpr int totalSamples = 12 * static_cast<int>(sampleRate);
    constexpr int measureStart = 9 * static_cast<int>(sampleRate);
    constexpr int measureStop = measureStart
        + 3 * static_cast<int>(sampleRate) / 2;
    MultiCompDSP dsp;
    prepareReferenceFet(dsp, sampleRate, blockSize,
                        inputPosition, 0.625915527f, 0);
    std::array<float, blockSize> input{};
    std::array<float, blockSize> output{};
    const double amplitude = duskaudio::decibelsToGain(inputDbfs);
    double real = 0.0;
    double imaginary = 0.0;
    int measured = 0;
    for (int offset = 0; offset < totalSamples; offset += blockSize)
    {
        const int count = std::min(blockSize, totalSamples - offset);
        for (int sample = 0; sample < count; ++sample)
            input[static_cast<size_t>(sample)] = static_cast<float>(
                amplitude * std::sin(2.0 * duskaudio::kDuskPi * frequencyHz
                    * static_cast<double>(offset + sample) / sampleRate));
        const float* inputs[] = {input.data()};
        float* outputs[] = {output.data()};
        dsp.processBlock(inputs, outputs, 1, count);
        for (int sample = 0; sample < count; ++sample)
        {
            const int absolute = offset + sample;
            if (absolute < measureStart || absolute >= measureStop)
                continue;
            const double phase = 2.0 * duskaudio::kDuskPi * frequencyHz
                * static_cast<double>(absolute) / sampleRate;
            real += output[static_cast<size_t>(sample)] * std::cos(phase);
            imaginary -= output[static_cast<size_t>(sample)] * std::sin(phase);
            ++measured;
        }
    }
    const double magnitude = 2.0 * std::hypot(real, imaginary)
        / static_cast<double>(measured);
    return 20.0 * std::log10(std::max(magnitude, 1.0e-30));
}

void testFetKneeOnsetMatchesReference()
{
    // Wave 27's independently repeated 100 Hz and 1 kHz captures agree within
    // 0.00564 dB at every selected point (the 2026-11-03 captures below within
    // 0.005907 dB): this is a common static-knee shape,
    // not the deeper ratio/frequency detector surface that the joint LF shelf
    // experiment rejected. The old representative static grid skipped this
    // interval and therefore let the quadratic knee start up to 0.72 dB early.
    struct Point
    {
        float driveDb;
        double reference100HzDb;
        double reference1kHzDb;
    };
    // Reference reductions (here and heldOut below): the reference unit at Release .5, the Release
    // renderFetKneeFundamentalDb drives, captured 2026-11-03 (fet/fixture_truth/capture_release_half.py), replacing the
    // Release .666 capture.
    constexpr std::array<Point, 9> points{{
        {-14.00f, 0.004711683, 0.004711655},
        {-12.75f, 0.005054800, 0.005056311},
        {-11.00f, 0.005741572, 0.005741545},
        {-10.50f, 0.006103224, 0.005990560},
        {-10.00f, 0.061205434, 0.062041438},
        { -9.00f, 0.474184054, 0.468277469},
        { -8.00f, 1.039435331, 1.037149534},
        { -7.00f, 1.677899185, 1.677547148},
        { -6.00f, 2.354394745, 2.354901056},
    }};
    constexpr float controlInputPosition = 0.2f;
    constexpr float controlSourceDbfs = -36.0f;
    constexpr double controlDriveDb = -29.827545;
    constexpr float measuredInputPosition = 0.8f;
    constexpr double measuredInputGainDb = 38.603869;
    const auto outputOffset = [&](double frequencyHz) {
        return renderFetKneeFundamentalDb(
            frequencyHz, controlSourceDbfs, controlInputPosition)
            - controlDriveDb;
    };
    const double offset100 = outputOffset(100.0);
    const double offset1k = outputOffset(1000.0);
    double worstError = 0.0;
    double worstFrequencySplit = 0.0;
    double measured1kAtMinusSix = 0.0;
    for (const auto& point : points)
    {
        const double reduction100 = point.driveDb + offset100
            - renderFetKneeFundamentalDb(
                100.0, static_cast<float>(point.driveDb - measuredInputGainDb),
                measuredInputPosition);
        const double reduction1k = point.driveDb + offset1k
            - renderFetKneeFundamentalDb(
                1000.0, static_cast<float>(point.driveDb - measuredInputGainDb),
                measuredInputPosition);
        const double error100 = reduction100 - point.reference100HzDb;
        const double error1k = reduction1k - point.reference1kHzDb;
        worstError = std::max(
            worstError, std::max(std::abs(error100), std::abs(error1k)));
        worstFrequencySplit = std::max(
            worstFrequencySplit, std::abs(reduction100 - reduction1k));
        if (point.driveDb == -6.0f)
            measured1kAtMinusSix = reduction1k;
        std::printf("FET knee onset: drive %+.2f reference/measured/error "
                    "100 Hz %.6f/%.6f/%+.6f dB, 1 kHz %.6f/%.6f/%+.6f dB\n",
                    static_cast<double>(point.driveDb),
                    point.reference100HzDb, reduction100, error100,
                    point.reference1kHzDb, reduction1k, error1k);
    }
    // Wave 24 independently measured the same -6 dB endpoint at 40 and 60 Hz
    // (re-captured 2026-11-03 at Release .5 with the rows above).
    // Both are held out from the 1 kHz knee table, as is the 100 Hz curve above.
    struct HeldOutFrequency
    {
        double frequencyHz;
        double referenceReductionDb;
    };
    constexpr std::array<HeldOutFrequency, 2> heldOut{{
        {40.0, 2.354092094},
        {60.0, 2.355031025},
    }};
    for (const auto& point : heldOut)
    {
        const double offset = outputOffset(point.frequencyHz);
        const double reduction = -6.0 + offset
            - renderFetKneeFundamentalDb(
                point.frequencyHz,
                static_cast<float>(-6.0 - measuredInputGainDb),
                measuredInputPosition);
        const double error = reduction - point.referenceReductionDb;
        worstError = std::max(worstError, std::abs(error));
        worstFrequencySplit = std::max(
            worstFrequencySplit,
            std::abs(reduction - measured1kAtMinusSix));
        std::printf("FET knee onset held-out: %.0f Hz drive -6.00 "
                    "reference %.6f measured %.6f error %+.6f dB\n",
                    point.frequencyHz, point.referenceReductionDb,
                    reduction, error);
    }
    std::printf("FET knee onset: worst absolute error %.6f dB, "
                "worst 100 Hz/1 kHz split %.6f dB\n",
                worstError, worstFrequencySplit);
    require(worstError < 0.04 && worstFrequencySplit < 0.03,
            "vintage FET knee onset follows the measured reference curve and frequency collapse");
}

void testFetDeepReleaseThroughKnee()
{
    // Replaces testFetKneeCellDoesNotCancelDeepReleaseMemory (2026-10-16, approved by
    // the owner 2026-10-17). That test read the old feed-forward arm's auxiliary
    // knee cell (colour minus net reduction), which the C6 loop no longer has.
    // What it protected is that a deep reduction is let go at the unit's own pace
    // once the input falls to the knee; this reads that directly against the
    // installed unit: the reduction still held after 3 s at -6 dBFS steps down to
    // -48.603869 dBFS (-10 dB internal at Input .8), as the output power of the
    // shallow level alone minus the stepped render's, in 10 ms frames after the
    // step. Reference: the reference unit at this stimulus (1 kHz, Input .8,
    // Output .625915527, Attack .5, Release .5, 4:1), captured 2026-10-16 into
    // the FET campaign's local evidence (fet-colour-killtest-20261015, stale).
    // Bound: the campaign's 1.00 dB per cell.
    constexpr double sampleRate = 48000.0;
    static constexpr int blockSize = 256; // MSVC: array extent inside the lambda
    constexpr int stepSample = 3 * 48000;
    constexpr int totalSamples = 7 * 48000;
    constexpr int frameSamples = 480;
    constexpr float shallowSourceDbfs = -10.0f - 38.603869f;
    struct Point { double seconds; double referenceDb; };
    constexpr std::array<Point, 10> points{{
        {0.10, 31.268587}, {0.20, 29.092445}, {0.30, 27.101863},
        {0.50, 23.583716}, {0.75, 19.878426}, {1.00, 16.748066},
        {1.50, 11.661398}, {2.00, 7.735375}, {3.00, 3.285351},
        {3.90, 1.460007}}};
    const auto render = [&](bool stepped) {
        MultiCompDSP dsp;
        prepareReferenceFet(dsp, sampleRate, blockSize, 0.8f, 0.625915527f, 0);
        const int latency = dsp.getLatencySamples();
        std::vector<double> aligned(static_cast<size_t>(totalSamples), 0.0);
        std::array<float, blockSize> input{};
        std::array<float, blockSize> output{};
        const int renderSamples = totalSamples + latency;
        for (int offset = 0; offset < renderSamples; offset += blockSize)
        {
            const int count = std::min(blockSize, renderSamples - offset);
            for (int sample = 0; sample < count; ++sample)
            {
                const int absolute = offset + sample;
                const float levelDb = stepped && absolute < stepSample
                    ? -6.0f : shallowSourceDbfs;
                input[static_cast<size_t>(sample)] = absolute < totalSamples
                    ? duskaudio::decibelsToGain(levelDb) * static_cast<float>(std::sin(
                        2.0 * duskaudio::kDuskPi * 1000.0 * absolute / sampleRate))
                    : 0.0f;
            }
            const float* inputs[] = {input.data()};
            float* outputs[] = {output.data()};
            dsp.processBlock(inputs, outputs, 1, count);
            for (int sample = 0; sample < count; ++sample)
            {
                const int at = offset + sample - latency;
                if (at >= 0 && at < totalSamples)
                    aligned[static_cast<size_t>(at)] = output[static_cast<size_t>(sample)];
            }
        }
        return aligned;
    };
    const auto stepped = render(true);
    const auto shallow = render(false);
    const auto framePowerDb = [frameSamples](const std::vector<double>& y, int frame) {
        double sum = 0.0;
        for (int i = 0; i < frameSamples; ++i)
        {
            const double v = y[static_cast<size_t>(frame * frameSamples + i)];
            sum += v * v;
        }
        return 10.0 * std::log10(sum / frameSamples + 1.0e-30);
    };
    double worst = 0.0;
    for (const auto& point : points)
    {
        const int frame = static_cast<int>(std::lround((3.0 + point.seconds) * 100.0));
        const double held = framePowerDb(shallow, frame) - framePowerDb(stepped, frame);
        const double error = held - point.referenceDb;
        worst = std::max(worst, std::abs(error));
        std::printf("FET deep release through the knee: %.2f s after the step "
                    "reference %.6f measured %.6f error %+.6f dB\n",
                    point.seconds, point.referenceDb, held, error);
    }
    std::printf("FET deep release through the knee: worst %.6f dB (bound 1.00)\n", worst);
    require(worst <= 1.0,
            "vintage FET lets go of a deep reduction through the knee at the installed unit's pace");
}

void testFetMaximumReductionSaturation()
{
    // The ordinary static surface stops at about +34 dB internal level. With
    // Input and Output clockwise, the installed unit follows the same 4:1 law
    // through a -3 dBFS source, then stops adding reduction over the last
    // roughly 1.3 dB of detector level. Pin both directions: the 0 dBFS point
    // proves that the saturation exists, while -3 dBFS proves that its onset
    // does not narrow the already-fitted straight-law domain.
    struct Point
    {
        int ratio;
        float referenceMinusThreeDbfs;
        float referenceZeroDbfs;
    };
    // Live-reference 3.0--4.5 second windows. The All-buttons -3 dBFS point is
    // intentionally not replaced by its later asymptote: this helper and the
    // campaign ceiling gate both measure this practical five-second window.
    // The reference unit at Release .5, the Release renderReferenceFetRmsDb drives, captured 2026-11-03
    // (fet/fixture_truth/capture_release_half.py), replacing the Release .666 capture.
    constexpr std::array<Point, 5> points{{
        {0,  0.762884f,  2.250785f},
        {1, -0.365135f,  0.852764f},
        {2, -0.484583f,  0.502162f},
        {3,  0.064584f,  0.852961f},
        {4, -1.631302f, -0.562747f},
    }};
    float worstBelowError = 0.0f;
    float worstSaturatedError = 0.0f;
    for (const auto& point : points)
    {
        const float belowSaturation = renderReferenceFetRmsDb(
            -3.0f, 1.0f, 1.0f, point.ratio);
        const float saturated = renderReferenceFetRmsDb(
            0.0f, 1.0f, 1.0f, point.ratio);
        const float belowError = belowSaturation - point.referenceMinusThreeDbfs;
        const float saturatedError = saturated - point.referenceZeroDbfs;
        worstBelowError = std::max(worstBelowError, std::abs(belowError));
        worstSaturatedError = std::max(
            worstSaturatedError, std::abs(saturatedError));
        std::printf("FET maximum reduction ratio %d: -3 dBFS reference %.6f "
                    "measured %.6f error %+.6f; 0 dBFS reference %.6f "
                    "measured %.6f error %+.6f dB\n",
                    point.ratio, point.referenceMinusThreeDbfs,
                    belowSaturation, belowError, point.referenceZeroDbfs,
                    saturated, saturatedError);
    }
    require(worstBelowError < 0.15f,
            "vintage FET maximum-reduction onset preserves the lower straight-law point");
    require(worstSaturatedError < 0.15f,
            "vintage FET maximum reduction reproduces every ratio's 0 dBFS reference point");
}

void testFetAllButtonsSettlingWindows()
{
    // A five-second ceiling row alone can hide a wrong asymptote: before this
    // test, All-buttons crossed the reference around four seconds but kept
    // charging to a level 0.466 dB too low by nine seconds. 4:1 already follows
    // the reference's long population and is the opposite-path control.
    constexpr int sampleRate = 48000;
    constexpr int blockSize = 256;
    constexpr int totalSamples = 12 * sampleRate;
    struct Point
    {
        int ratio;
        float inputDbfs;
        float referenceEarlyDbfs;
        float referenceLateDbfs;
    };
    // Both windows: the reference unit at Release .5, the Release prepareReferenceFet drives, captured 2026-11-03
    // (fet/fixture_truth/capture_release_half.py), replacing the Release .666 capture.
    constexpr std::array<Point, 3> points{{
        {0,  0.0f,  2.250785f,  2.250509f},
        {4, -3.0f, -1.631302f, -2.329948f},
        {4,  0.0f, -0.562747f, -0.569839f},
    }};
    float worstEarlyError = 0.0f;
    float worstLateError = 0.0f;
    for (const auto& point : points)
    {
        MultiCompDSP dsp;
        prepareReferenceFet(dsp, sampleRate, blockSize, 1.0f, 1.0f, point.ratio);
        std::array<float, blockSize> input{}, output{};
        const float amplitude = duskaudio::decibelsToGain(point.inputDbfs);
        double earlyPower = 0.0;
        double latePower = 0.0;
        int earlySamples = 0;
        int lateSamples = 0;
        for (int offset = 0; offset < totalSamples; offset += blockSize)
        {
            const int count = std::min(blockSize, totalSamples - offset);
            for (int sample = 0; sample < count; ++sample)
                input[static_cast<size_t>(sample)] = amplitude * std::sin(
                    2.0f * kPi * 1000.0f * static_cast<float>(offset + sample)
                    / static_cast<float>(sampleRate));
            const float* inputs[] = {input.data()};
            float* outputs[] = {output.data()};
            dsp.processBlock(inputs, outputs, 1, count);
            for (int sample = 0; sample < count; ++sample)
            {
                const int absolute = offset + sample;
                const double value = output[static_cast<size_t>(sample)];
                if (absolute >= 3 * sampleRate
                    && absolute < 9 * sampleRate / 2)
                {
                    earlyPower += value * value;
                    ++earlySamples;
                }
                if (absolute >= 9 * sampleRate
                    && absolute < 23 * sampleRate / 2)
                {
                    latePower += value * value;
                    ++lateSamples;
                }
            }
        }
        require(earlySamples == 3 * sampleRate / 2
                    && lateSamples == 5 * sampleRate / 2,
                "FET settling windows contain every requested sample");
        const float earlyDbfs = duskaudio::gainToDecibels(static_cast<float>(
            std::sqrt(earlyPower / earlySamples)));
        const float lateDbfs = duskaudio::gainToDecibels(static_cast<float>(
            std::sqrt(latePower / lateSamples)));
        const float earlyError = earlyDbfs - point.referenceEarlyDbfs;
        const float lateError = lateDbfs - point.referenceLateDbfs;
        worstEarlyError = std::max(worstEarlyError, std::abs(earlyError));
        worstLateError = std::max(worstLateError, std::abs(lateError));
        std::printf("FET settling ratio %d input %+.0f: early reference %.6f measured %.6f "
                    "error %+.6f; late reference %.6f measured %.6f error %+.6f dB\n",
                    point.ratio, static_cast<double>(point.inputDbfs),
                    point.referenceEarlyDbfs, earlyDbfs, earlyError,
                    point.referenceLateDbfs, lateDbfs, lateError);
    }
    require(worstEarlyError < 0.15f,
            "vintage FET practical settling window remains reference-compatible");
    require(worstLateError < 0.15f,
            "vintage FET late settling window reaches the reference asymptote");
}

void testFetAbsoluteGainAnchors()
{
    // testFetMeasuredControlTapers above only ever compares knob positions with
    // each other, so a uniform scalar in the vintage chain cancels out of every
    // one of its assertions -- which is how a +0.149329 dB gain excess lived in
    // this code through several waves of taper work. These two anchors are
    // absolute and were measured on the reference unit itself.
    //
    // (a) Absolute output level at a proved zero-gain-reduction operating point:
    //     1 kHz at -72 dBFS, Input knob 0.2, Output knob 1.0. Zero reduction is
    //     not assumed -- the campaign's frequency sweep proves it by rendering a
    //     6 dB source step at this setting and getting 6.0000 dB back from both
    //     devices. With no reduction, no detector or ratio term can contribute,
    //     so this pins the product of every gain constant in the chain.
    constexpr float kReferenceZeroReductionDbfs = -64.488648f;
    const float measured = renderReferenceFetRmsDb(-72.0f, 0.2f, 1.0f, 0);
    const float error = measured - kReferenceZeroReductionDbfs;
    std::printf("FET absolute gain: zero-reduction reference %.6f measured %.6f error %+.6f dB\n",
                kReferenceZeroReductionDbfs, measured, error);

    // (b) All-buttons small-signal gain, expressed as All-buttons minus 4:1 at
    //     the same operating point (Input knob 0.4, 1 kHz at -36 dBFS, which is
    //     below BOTH laws' knees). Taking the difference of two ratio buttons
    //     cancels every gain constant common to them, so this reads the
    //     All-buttons correction alone and no output trim can mask it. It was
    //     1.046 dB here while the excess above was in place and the flat
    //     +0.15 dB fit constant was being added to the correction plateau.
    constexpr float kReferenceAllMinusFourToOneDb = 1.199919f;
    const float allButtons = renderReferenceFetRmsDb(-36.0f, 0.4f, 0.625915527f, 4);
    const float fourToOne = renderReferenceFetRmsDb(-36.0f, 0.4f, 0.625915527f, 0);
    const float smallSignal = allButtons - fourToOne;
    const float smallSignalError = smallSignal - kReferenceAllMinusFourToOneDb;
    std::printf("FET All-buttons small signal: reference %+.6f measured %+.6f error %+.6f dB\n",
                kReferenceAllMinusFourToOneDb, smallSignal, smallSignalError);

    require(std::abs(error) < 0.01f,
            "vintage FET absolute gain at zero reduction matches the measured reference");
    require(std::abs(smallSignalError) < 0.02f,
            "vintage FET All-buttons small-signal gain matches the measured reference");
}

void testFetMeasuredCurveAllButtons()
{
    // The feedback loop runs All only on the Modern curve. With Curve =
    // Measured and ratio ALL the mode runs FetMeasuredAll instead, on
    // `lookupTables.getAllButtonsReduction()`, a different law, and the
    // whole FET limiter campaign is pinned to Modern -- so nothing else in this file
    // or in the campaign exercises that arm. These are recorded regression
    // vectors, not reference parity: the reference unit was never rendered on
    // this arm.
    //
    // (a) Leak guard, and the open gap. Below the All-buttons detector
    //     threshold the Measured arm generates NO reduction at all, so its
    //     small-signal gain relative to 4:1 at the same operating point is
    //     exactly 0 dB. The reference's is +1.199919 dB (see
    //     testFetAbsoluteGainAnchors, where the Modern arm now reproduces it to
    //     0.004 dB). That -1.20 dB shortfall is a real, separate defect and is
    //     deliberately NOT fixed here; the assertion pins the current value so
    //     that a change to it -- including anything leaking out of the Modern
    //     correction table -- has to be deliberate.
    constexpr float kMeasuredCurveSmallSignalDb = 0.0f;
    const float measuredAll = renderReferenceFetRmsDb(
        -36.0f, 0.4f, 0.625915527f, 4, 48000.0, 256, 1.0f);
    const float fourToOne = renderReferenceFetRmsDb(
        -36.0f, 0.4f, 0.625915527f, 0, 48000.0, 256, 0.0f);
    const float smallSignal = measuredAll - fourToOne;
    std::printf("FET Measured-curve All-buttons small signal: recorded %+.6f measured %+.6f "
                "(reference wants +1.199919, i.e. a %+.6f dB gap this arm does not close)\n",
                kMeasuredCurveSmallSignalDb, smallSignal, smallSignal - 1.199919f);

    // (b) Four compressing points on the Measured arm, recorded from this
    //     build. They were re-recorded when the shared vintage broadband cubic
    //     became reduction-dependent: that colour path is deliberately common
    //     to both curve arms, while the small-signal assertion above still
    //     proves the Modern-only reduction correction does not leak here.
    //     Restoring the old constant -0.006 cubic reproduces the previous
    //     -27.010939/-26.974682/-27.533485/-14.744394 dBFS values and fails
    //     this assertion. The All-buttons detector threshold is -16.03 dBFS and the
    //     Input 0.4 law adds 19.209 dB, so these sources put the detector
    //     7.2 / 15.2 / 23.2 dB over threshold -- three different segments of
    //     `MultiCompHelpers::LookupTables`'s ten measured control points -- and
    //     the Input 0.8 row lands at 42.8 dB over, past the table's 30 dB clamp.
    //     Any change to that table moves at least one of them; the Modern-arm
    //     correction fold moves none, which is the leak guard.
    struct Point { float inputPosition; float inputDbfs; float recordedDbfs; };
    constexpr std::array<Point, 4> points{{
        {0.4f, -28.0f, -27.010859f}, {0.4f, -20.0f, -26.974270f},
        {0.4f, -12.0f, -27.532766f}, {0.8f, -12.0f, -14.729914f}}};
    float worstError = 0.0f;
    for (const auto& point : points)
    {
        const float measured = renderReferenceFetRmsDb(
            point.inputDbfs, point.inputPosition, 0.625915527f, 4, 48000.0, 256, 1.0f);
        const float error = measured - point.recordedDbfs;
        worstError = std::max(worstError, std::abs(error));
        std::printf("FET Measured-curve All-buttons: input %.1f/%.1f recorded %.6f measured %.6f error %+.6f dB\n",
                    point.inputPosition, point.inputDbfs, point.recordedDbfs, measured, error);
    }

    require(std::abs(smallSignal - kMeasuredCurveSmallSignalDb) < 0.002f,
            "Measured-curve All-buttons small-signal gain is unchanged and the Modern correction does not leak into it");
    require(worstError < 0.005f,
            "Measured-curve All-buttons compressing points are unchanged");
}

void testFetAllButtonsKneeTransition()
{
    // The All-buttons knee, against the reference unit's own 0.5 dB sweep at
    // Input 0.4 with Curve = Modern. `testFetAbsoluteGainAnchors` pins the
    // plateau far below the knee and `testFetMeasuredStaticSurface` pins one
    // point far above it; between them sits the whole transition. The
    // campaign's own All-buttons sweep steps 2 dB, which once was exactly the
    // knot spacing of the law, so it read one knot per row and could not see
    // the segment interiors either: it reported 0.167 dB of error where a
    // 0.5 dB sweep of the same operating point found 0.334 dB. The law is now
    // the feedback loop's own (fetCircuit::kBlackRatios, the last set).
    //
    // Levels are the internal level the Input 0.4 law produces under the
    // pre-Wave-5 40.0 dB absolute input constant, which is the campaign's
    // labelling convention; the sources are what that convention implies.
    //
    // The three `justBelowKnee` rows are the only in-process guard on the
    // last dB before the knee, which the campaign's 2 dB sweep steps over.
    // `probe_all_knee.py`'s 0.5 dB grid (and its --extra-levels, which
    // measured the -7.7 and -7.3 reference points below) is the VST3-level
    // guard for the same region; these are its in-process mirror.
    constexpr float kInputGainDb = 40.0f - 20.790574f;
    struct Point { float internalDb; float referenceOutputDbfs; bool justBelowKnee; };
    // referenceOutputDbfs and kReferenceSubKneeStepDb below: the reference unit at Release .5, the Release
    // renderReferenceFetRmsDb drives, captured 2026-11-03 (fet/fixture_truth/capture_release_half.py), replacing the
    // Release .666 capture.
    constexpr std::array<Point, 7> points{{
        {-8.0f, -18.460937f, false}, {-7.7f, -18.161231f, true},
        {-7.5f, -17.961440f, true}, {-7.3f, -17.761656f, true},
        {-7.0f, -17.462004f, false}, {-6.5f, -17.012848f, false},
        {-6.0f, -16.816740f, false}}};
    std::array<float, 7> measured{};
    float worstError = 0.0f;
    float worstBelowKneeError = 0.0f;
    for (size_t index = 0; index < points.size(); ++index)
    {
        measured[index] = renderReferenceFetRmsDb(
            points[index].internalDb - kInputGainDb, 0.4f, 0.625915527f, 4);
        const float error = measured[index] - points[index].referenceOutputDbfs;
        worstError = std::max(worstError, std::abs(error));
        if (points[index].justBelowKnee)
            worstBelowKneeError = std::max(worstBelowKneeError, std::abs(error));
        std::printf("FET All-buttons knee: internal %+.1f reference %.6f measured %.6f error %+.6f dB%s\n",
                    points[index].internalDb, points[index].referenceOutputDbfs,
                    measured[index], error,
                    points[index].justBelowKnee ? "  [just below the knee]" : "");
    }

    // The sub-knee step is the mechanism itself, and it is scalar-immune: the
    // reference generates no reduction at all up to -7.5 dB internal, so a
    // 0.5 dB source step must come back as 0.499496 dB (0.499412 at Release
    // .666). A law whose knee starts at -8.145 instead of at the measured
    // start returned 0.313541 here -- 0.186 dB of compression the reference
    // does not produce -- while every absolute level in the row stayed
    // plausible, which is how it survived. Both bounds are set by that defect:
    // 3.7x under it on the step and 4.2x under the 0.334 dB absolute error it
    // caused.
    constexpr float kReferenceSubKneeStepDb = 0.499496f;
    const float subKneeStep = measured[2] - measured[0];
    std::printf("FET All-buttons sub-knee 0.5 dB step: reference %+.6f measured %+.6f error %+.6f dB\n",
                kReferenceSubKneeStepDb, subKneeStep,
                subKneeStep - kReferenceSubKneeStepDb);
    std::printf("FET All-buttons just below the knee: worst %+.6f dB over 3 points\n", worstBelowKneeError);

    // Checked first, and on a tighter bound than the transition as a whole, so
    // that a knee that starts early fails on the rows that sample its start
    // rather than on the higher-leverage rows above it.
    require(worstBelowKneeError < 0.05f,
            "vintage FET All-buttons reduces nothing just below the knee, where no campaign sweep samples");
    require(worstError < 0.08f,
            "vintage FET All-buttons knee transition matches the measured reference");
    require(std::abs(subKneeStep - kReferenceSubKneeStepDb) < 0.05f,
            "vintage FET All-buttons generates no reduction below the reference's knee start");
}

// FET BLACK's All buttons over time, against the reference unit (Curve = Modern, 1 kHz, Input .5, Output .626, from
// rest; captured 2026-12-22 at 48 kHz): the gain over 5 ms from each of these times. Four 250 ms bursts at -6 dBFS over
// a -36 dBFS floor, half a second apart, and a 3 s hold at -6 dBFS let go to -36 dBFS, at the nominal Attack and
// Release and with each at its ends. The reduction lets go within milliseconds of a short burst at fast Release, and
// ever more slowly the longer the level stays up; the arm All ran before the loop carried its laws stood 5 to 15 dB
// lower 10 ms after the first burst. The gain moves by up to 0.7 dB a millisecond where it lets go, so those windows
// have the wider bound.
void testFetAllButtonsTimeCourse()
{
    constexpr double rate = 48000.0;
    static constexpr int blockSize = 256, windowSamples = 240;
    constexpr std::array<float, 10> burstTimes{{0.02f, 0.2f, 0.26f, 0.28f, 0.4f, 1.52f, 1.7f, 1.76f, 1.78f, 1.9f}};
    constexpr std::array<float, 7> holdTimes{{0.02f, 0.5f, 2.9f, 3.01f, 3.03f, 3.07f, 3.15f}};
    struct Setting
    {
        float attack, release;
        std::array<float, 10> bursts;   // at burstTimes
        std::array<float, 7> hold;      // at holdTimes
    };
    constexpr std::array<Setting, 5> settings{{
        {0.5f, 0.66595459f, {{-2.29f, -2.65f, 3.74f, 12.52f, 19.16f, -4.40f, -4.62f, 0.27f, 7.85f, 19.16f}},
            {{-2.30f, -3.25f, -5.94f, -1.91f, 4.45f, 14.14f, 19.16f}}},
        {0.5f, 0.0f, {{-1.91f, -2.26f, -0.39f, 2.72f, 16.35f, -4.25f, -4.43f, -3.03f, -0.73f, 11.55f}},
            {{-1.93f, -2.86f, -5.52f, -4.33f, -2.38f, 1.47f, 8.65f}}},
        {0.5f, 1.0f, {{-2.06f, -2.43f, 18.58f, 19.16f, 19.16f, -4.05f, -4.29f, 15.82f, 19.16f, 19.16f}},
            {{-2.06f, -3.04f, -5.80f, 12.16f, 19.12f, 19.11f, 19.10f}}},
        {0.0f, 0.66595459f, {{-1.91f, -2.27f, 4.15f, 12.79f, 19.16f, -4.04f, -4.27f, 0.65f, 8.18f, 19.16f}},
            {{-1.92f, -2.88f, -5.57f, -1.53f, 4.82f, 14.36f, 19.16f}}},
        {1.0f, 0.66595459f, {{-1.29f, -1.63f, 4.71f, 13.15f, 19.16f, -3.37f, -3.57f, 1.28f, 8.72f, 19.16f}},
            {{-1.29f, -2.21f, -4.90f, -0.91f, 5.42f, 14.70f, 19.16f}}},
    }};
    const auto isBurst = [](int sample) { return sample % 24000 < 12000; };
    const auto isHold = [](int sample) { return sample < 3 * 48000; };
    const auto gains = [&](const Setting& setting, double seconds, const auto& isHigh, const auto& times) {
        MultiCompDSP dsp;
        prepareReferenceFet(dsp, rate, blockSize, 0.5f, 0.625915527f, 4);
        dsp.setParameter(MultiCompDSP::Parameter::FetAttack, fetAttackPlain(setting.attack));
        dsp.setParameter(MultiCompDSP::Parameter::FetRelease, fetReleasePlain(setting.release));
        const int total = static_cast<int>(seconds * rate) / blockSize * blockSize;
        std::vector<float> input(static_cast<size_t>(total)), output(input.size());
        const float high = duskaudio::decibelsToGain(-6.0f), low = duskaudio::decibelsToGain(-36.0f);
        for (int n = 0; n < total; ++n)
            input[static_cast<size_t>(n)] = (isHigh(n) ? high : low)
                * static_cast<float>(std::sin(2.0 * duskaudio::kDuskPi * 1000.0 * (n % 48) / rate));
        for (int offset = 0; offset < total; offset += blockSize)
        {
            const float* inputs[] = {input.data() + offset};
            float* outputs[] = {output.data() + offset};
            dsp.processBlock(inputs, outputs, 1, blockSize);
        }
        const auto power = [](const std::vector<float>& x, int from) {
            double re = 0.0, im = 0.0;
            for (int n = from; n < from + windowSamples; ++n)
            {
                const double phase = 2.0 * duskaudio::kDuskPi * (n % 48) / 48.0;
                re += x[static_cast<size_t>(n)] * std::cos(phase);
                im += x[static_cast<size_t>(n)] * std::sin(phase);
            }
            return re * re + im * im;
        };
        std::vector<float> result;
        for (const float time : times)
        {
            const int from = static_cast<int>(std::lround(time * rate));
            result.push_back(static_cast<float>(
                10.0 * std::log10(power(output, from + dsp.getLatencySamples()) / power(input, from))));
        }
        return result;
    };
    float worstHeld = 0.0f, worstReleasing = 0.0f;
    for (const Setting& setting : settings)
    {
        const std::vector<float> bursts = gains(setting, 2.0, isBurst, burstTimes);
        const std::vector<float> hold = gains(setting, 3.2, isHold, holdTimes);
        const auto compare = [&](const char* name, const auto& times, const std::vector<float>& measured,
                                 const auto& reference, const auto& isHigh) {
            std::printf("FET All over time, Attack %.2f Release %.2f, %s:", static_cast<double>(setting.attack),
                        static_cast<double>(setting.release), name);
            for (size_t i = 0; i < times.size(); ++i)
            {
                const float error = measured[i] - reference[i];
                float& worst = isHigh(static_cast<int>(std::lround(times[i] * rate))) ? worstHeld : worstReleasing;
                worst = std::max(worst, std::abs(error));
                std::printf(" %.2f s %+.2f", static_cast<double>(times[i]), static_cast<double>(error));
            }
            std::printf(" dB off\n");
        };
        compare("bursts", burstTimes, bursts, setting.bursts, isBurst);
        compare("hold", holdTimes, hold, setting.hold, isHold);
    }
    std::printf("FET All over time: worst %.2f dB while the level is up, %.2f dB while the reduction lets go\n",
                static_cast<double>(worstHeld), static_cast<double>(worstReleasing));
    require(worstHeld < 0.5f, "FET All buttons follow the reference through bursts and a hold");
    require(worstReleasing < 1.0f, "FET All buttons let go as the reference does, after a burst and after a hold");
}

// All's law is one law, whatever TRANSIENT's first step: until the loop carried it, any TRANSIENT above 0 switched the
// measured release off, and with it several dB of level. A kick and a noise burst every half second, 10 s, Input 20 dB.
void testFetAllButtonsHoldTheirLawWithTransient()
{
    constexpr double rate = 48000.0;
    static constexpr int blockSize = 256, windowSamples = 4800, total = 480000 / blockSize * blockSize;
    std::vector<float> loop(static_cast<size_t>(total));
    std::uint32_t seed = 1;
    for (int i = 0; i < total; ++i)
    {
        seed = seed * 1664525u + 1013904223u;
        const double t = i / rate, kick = std::fmod(t, 0.5), burst = std::fmod(t + 0.25, 0.5);
        const double noise = static_cast<double>(seed >> 8) / 8388608.0 - 1.0;
        const double phase = 2.0 * duskaudio::kDuskPi * (48.0 * kick + 2.2 * (1.0 - std::exp(-kick / 0.03)));
        loop[static_cast<size_t>(i)] = static_cast<float>(
            0.55 * (std::exp(-kick / 0.1) * std::sin(phase) + 0.45 * std::exp(-burst / 0.06) * noise));
    }
    std::array<std::vector<float>, 2> renders;
    for (size_t on = 0; on < renders.size(); ++on)
    {
        MultiCompDSP dsp;
        prepareReferenceFet(dsp, rate, blockSize, 2.0f / 3.0f, 0.625915527f, 4);
        dsp.setParameter(MultiCompDSP::Parameter::FetTransient, on == 1 ? 0.02f : 0.0f);
        renders[on].resize(static_cast<size_t>(total));
        for (int offset = 0; offset < total; offset += blockSize)
        {
            const float* inputs[] = {loop.data() + offset};
            float* outputs[] = {renders[on].data() + offset};
            dsp.processBlock(inputs, outputs, 1, blockSize);
        }
    }
    const auto levelDb = [](const std::vector<float>& x, int from) {
        double power = 0.0;
        for (int i = from; i < from + windowSamples; ++i)
            power += static_cast<double>(x[static_cast<size_t>(i)]) * x[static_cast<size_t>(i)];
        return 10.0 * std::log10(std::max(power / windowSamples, 1.0e-30));
    };
    double worst = 0.0;
    int windows = 0;
    for (int from = 0; from + windowSamples <= total; from += windowSamples)
        if (levelDb(renders[0], from) > -60.0)
        {
            worst = std::max(worst, std::abs(levelDb(renders[1], from) - levelDb(renders[0], from)));
            ++windows;
        }
    std::printf("FET All, TRANSIENT 0 against 0.02 %%: largest change of a 100 ms level %.3f dB over %d windows\n",
                worst, windows);
    require(windows > 50 && worst < 0.1, "the smallest TRANSIENT keeps FET All's law");
}

// FET BLACK with TRANSIENT at `amount`, everything else at rest; Curve Measured is the arm off the feedback loop.
void prepareFetTransient(MultiCompDSP& dsp, int ratio, bool measured, float inputDb, float amount, int blockSize)
{
    using P = MultiCompDSP::Parameter;
    dsp.setMode(static_cast<int>(duskaudio::MultiCompMode::FET));
    dsp.setParameter(P::NoiseEnable, 0.0f);
    dsp.setParameter(P::FetInput, inputDb);
    dsp.setParameter(P::FetRatio, static_cast<float>(ratio));
    dsp.setParameter(P::FetCurve, measured ? 1.0f : 0.0f);
    dsp.setParameter(P::FetTransient, amount);
    dsp.prepare(48000.0, blockSize);
}

// TRANSIENT lets the front of a hit through at every Ratio and does nothing else: the reduction gets no deeper, and the
// passage after the hit keeps its level. Seen by the feedback loop, the eased reduction read as an overshoot, and the
// loop charged up to twice as deep (-14.9 to -30.9 dB at 4:1), which pulled the passage after each hit down by 14.6 dB.
void testFetTransientEasesTheReduction()
{
    constexpr double rate = 48000.0, tau = 2.0 * 3.14159265358979323846;
    constexpr int kBlock = 32, kHit = 24000, kHits = 6;
    // A kick every half second (the first half second without one) over a quiet 3 kHz tone.
    std::vector<float> input(static_cast<size_t>(kHit * kHits));
    for (size_t i = 0; i < input.size(); ++i)
    {
        const double t = static_cast<double>(i % kHit) / rate;
        const double kick = i < kHit ? 0.0 : 0.708 * std::min(1.0, t / 0.001) * std::exp(-t / 0.060)
            * std::sin(tau * (55.0 * t + 1.74 * (1.0 - std::exp(-t / 0.012))) + 0.6);
        input[i] = static_cast<float>(kick + 0.0056 * std::sin(tau * 3000.0 * static_cast<double>(i) / rate));
    }
    for (int ratio = 0; ratio < 6; ++ratio)   // 5: All on the Measured curve
    {
        std::array<double, 2> hit{}, after{}, deepest{};
        for (size_t on = 0; on < 2; ++on)
        {
            MultiCompDSP dsp;
            prepareFetTransient(dsp, std::min(ratio, 4), ratio == 5, 0.0f, on != 0 ? 100.0f : 0.0f, kBlock);
            const int from = 4 * kHit + dsp.getLatencySamples();
            double peak = 0.0, re = 0.0, im = 0.0, reduction = 0.0;
            std::array<float, kBlock> output{};
            for (int start = 0; start < kHit * kHits; start += kBlock)
            {
                const float* in[] = {input.data() + start};
                float* out[] = {output.data()};
                dsp.processBlock(in, out, 1, kBlock);
                if (start > 2 * kHit) reduction = std::min(reduction, static_cast<double>(dsp.getGainReduction()));
                for (int i = 0; i < kBlock; ++i)
                {
                    const int n = start + i - from;
                    const double y = output[static_cast<size_t>(i)];
                    if (n >= 0 && n < 1440) peak = std::max(peak, std::abs(y));
                    if (n < 10080 || n >= 12000) continue;
                    re += y * std::cos(tau * 3000.0 * n / rate);
                    im += y * std::sin(tau * 3000.0 * n / rate);
                }
            }
            hit[on] = 20.0 * std::log10(peak);
            after[on] = 10.0 * std::log10(re * re + im * im);
            deepest[on] = reduction;
        }
        std::printf("FET TRANSIENT 0 to 100, Ratio %d%s: front of a hit %+.2f dB, 210 ms after it %+.2f dB, deepest "
                    "reduction %.2f to %.2f dB\n", std::min(ratio, 4), ratio == 5 ? " Measured" : "", hit[1] - hit[0],
                    after[1] - after[0], deepest[0], deepest[1]);
        require(hit[1] > hit[0] + 1.0, "FET TRANSIENT lets the front of a hit through");
        require(deepest[1] > deepest[0] - 0.5, "FET TRANSIENT never deepens the reduction");
        require(std::abs(after[1] - after[0]) < 0.5, "FET TRANSIENT leaves the passage after a hit alone");
    }
}

// TRANSIENT on a held 50 Hz tone: its own two envelopes ripple with the tone, and the ripple must not reach the audio.
void testFetTransientLeavesALowToneClean()
{
    constexpr double rate = 48000.0, hz = 50.0, tau = 2.0 * 3.14159265358979323846;
    constexpr int kBlock = 256, kFrom = 48128, kCount = 19200;
    double worst = 0.0;
    for (const int ratio : {0, 1, 3, 4})
    {
        double still = 0.0;
        for (const float amount : {0.0f, 25.0f, 100.0f})
        {
            MultiCompDSP dsp;
            prepareFetTransient(dsp, ratio, false, 10.0f, amount, kBlock);
            std::vector<double> settled;
            std::array<float, kBlock> input{}, output{};
            for (int start = 0; static_cast<int>(settled.size()) < kCount; start += kBlock)
            {
                for (int i = 0; i < kBlock; ++i)
                    input[static_cast<size_t>(i)] = static_cast<float>(0.2512 * std::sin(tau * hz * (start + i) / rate));
                const float* in[] = {input.data()};
                float* out[] = {output.data()};
                dsp.processBlock(in, out, 1, kBlock);
                if (start >= kFrom) settled.insert(settled.end(), output.begin(), output.end());
            }
            double fundamental = 0.0, harmonics = 0.0;
            for (int order = 1; order <= 40; ++order)
            {
                double re = 0.0, im = 0.0;
                for (int n = 0; n < kCount; ++n)
                {
                    re += settled[static_cast<size_t>(n)] * std::cos(tau * hz * order * n / rate);
                    im += settled[static_cast<size_t>(n)] * std::sin(tau * hz * order * n / rate);
                }
                (order == 1 ? fundamental : harmonics) += re * re + im * im;
            }
            const double distortion = 100.0 * std::sqrt(harmonics / fundamental);
            if (amount == 0.0f) still = distortion;
            std::printf("FET TRANSIENT %3.0f, Ratio %d, 50 Hz: distortion %.2f %%\n", static_cast<double>(amount), ratio,
                        distortion);
            worst = std::isfinite(distortion) ? std::max(worst, distortion - still) : 1.0e9;
        }
    }
    std::printf("FET TRANSIENT on a held 50 Hz tone: adds %.2f %% distortion at most\n", worst);
    require(worst < 1.5, "FET TRANSIENT leaves a held low tone clean");
}

// TRANSIENT raised from 0, and FET BLACK entered with it up, while a tone holds: no hit, so the level stays between what
// it is with TRANSIENT at 0 and with it up all along. Envelopes starting from rest read the tone's level as a hit, by up
// to 8.7 dB where TRANSIENT was raised and 13.7 dB where the mode was entered.
void testFetTransientComesInWithoutAFalseHit()
{
    constexpr double rate = 48000.0, tau = 2.0 * 3.14159265358979323846;
    static constexpr int kBlock = 240, kMove = 48000, kCount = 72000;
    // The peak (dB) of each 5 ms from the move on: TRANSIENT from one amount to another, or FET BLACK entered then.
    const auto peaks = [&](double hz, int ratio, float before, float after, bool enter) {
        MultiCompDSP dsp;
        prepareFetTransient(dsp, std::min(ratio, 4), ratio == 5, 6.0f, before, kBlock);
        if (enter) dsp.setMode(static_cast<int>(duskaudio::MultiCompMode::Digital));
        std::vector<double> result;
        std::array<float, kBlock> input{}, output{};
        for (int start = 0; start < kCount; start += kBlock)
        {
            if (start == kMove)
            {
                dsp.setMode(static_cast<int>(duskaudio::MultiCompMode::FET));
                dsp.setParameter(MultiCompDSP::Parameter::FetTransient, after);
            }
            for (int i = 0; i < kBlock; ++i)
                input[static_cast<size_t>(i)] = static_cast<float>(0.2512 * std::sin(tau * hz * (start + i) / rate));
            const float* in[] = {input.data()};
            float* out[] = {output.data()};
            dsp.processBlock(in, out, 1, kBlock);
            if (start < kMove) continue;
            double peak = 0.0;
            for (const float y : output) peak = std::max(peak, std::abs(static_cast<double>(y)));
            result.push_back(20.0 * std::log10(peak + 1.0e-9));
        }
        return result;
    };
    double worst = -100.0;
    for (const double hz : {200.0, 1000.0})
        for (const int ratio : {0, 3, 4, 5})   // 5: All on the Measured curve
            for (const float amount : {25.0f, 100.0f})
            {
                const auto off = peaks(hz, ratio, 0.0f, 0.0f, false), up = peaks(hz, ratio, amount, amount, false);
                for (const bool enter : {false, true})
                {
                    const auto without = peaks(hz, ratio, 0.0f, 0.0f, enter);
                    const auto moved = peaks(hz, ratio, enter ? amount : 0.0f, amount, enter);
                    double over = -100.0;
                    // An entered mode is over its settled level for a while as it is: `without` against `off`.
                    for (size_t i = 0; i < moved.size(); ++i)
                        over = std::max(over, moved[i] - std::max(without[i], up[i] + without[i] - off[i]));
                    if (!(over <= 1.0))
                        std::printf("  %s, Ratio %d%s, TRANSIENT %.0f, %.0f Hz: %+.2f dB\n", enter ? "entered" : "raised",
                                    std::min(ratio, 4), ratio == 5 ? " Measured" : "", static_cast<double>(amount), hz, over);
                    worst = std::isfinite(over) ? std::max(worst, over) : 1.0e9;
                }
            }
    std::printf("FET TRANSIENT comes in on a held tone: %+.2f dB over the level without a move at most\n", worst);
    require(worst < 1.0, "FET TRANSIENT comes in without a false hit");
}

std::vector<float> renderReferenceFetProgramme(int blockSize, int ratio = 0, double sampleRate = 48000.0)
{
    const int totalSamples = static_cast<int>(2.0 * sampleRate);
    MultiCompDSP dsp;
    prepareReferenceFet(dsp, sampleRate, blockSize, 0.8f, 0.625915527f, ratio);
    std::vector<float> result(static_cast<size_t>(totalSamples));
    std::vector<float> input(static_cast<size_t>(blockSize));
    std::vector<float> output(static_cast<size_t>(blockSize));
    for (int offset = 0; offset < totalSamples; offset += blockSize)
    {
        const int count = std::min(blockSize, totalSamples - offset);
        for (int sample = 0; sample < count; ++sample)
        {
            const int absolute = offset + sample;
            const double seconds = absolute / sampleRate;
            const float amplitude = duskaudio::decibelsToGain(seconds >= 0.5 && seconds < 1.5 ? -6.0f : -30.0f);
            input[static_cast<size_t>(sample)] = amplitude * std::sin(
                2.0f * kPi * 997.0f * static_cast<float>(absolute) / static_cast<float>(sampleRate));
        }
        const float* inputs[] = {input.data()};
        float* outputs[] = {output.data()};
        dsp.processBlock(inputs, outputs, 1, count);
        std::copy_n(output.data(), count, result.data() + offset);
    }
    return result;
}

void testFetBlockOutputRamp()
{
    // A block against the same samples handed over one at a time, and a stereo pair without a link against two channels
    // on engines of their own: through knob, Ratio and Output changes, every kind of link, a key that comes and goes, a
    // stretch in mono and, on FET BLACK, the Transient extension.
    using duskaudio::MultiCompMode;
    constexpr int frames = 127, factor = 4, phases = frames * factor;
    struct Buffers
    {
        float audio[2][phases], key[2][phases], easing[2][phases], followed[2][phases + duskaudio::MultiCompModes::kFetPast],
            up[2][phases], out[2][phases];
    };
    // What stands in a phase went into the oversampler this long before.
    const float late[factor]{2.75f, 2.5f, 2.25f, 2.0f};
    for (const auto mode : {MultiCompMode::FET, MultiCompMode::FetBlue})
    {
        const bool blue = mode == MultiCompMode::FetBlue;
        auto block = std::make_unique<duskaudio::MultiCompModes>();
        auto single = std::make_unique<duskaudio::MultiCompModes>();
        std::array<std::unique_ptr<duskaudio::MultiCompModes>, 2> apart{
            std::make_unique<duskaudio::MultiCompModes>(), std::make_unique<duskaudio::MultiCompModes>()};
        for (auto* engine : {block.get(), single.get(), apart[0].get(), apart[1].get()})
            engine->prepare(48000.0, frames, factor);
        duskaudio::MultiCompParameterState p;
        p.fetInput.store(15.0f);
        p.fetBlueHeadroom.store(4);
        auto whole = std::make_unique<Buffers>(), one = std::make_unique<Buffers>(), own = std::make_unique<Buffers>();
        struct Pass { int ratio; float attack, release, link, transient; bool keyed, filter; int channels; };
        constexpr std::array<Pass, 8> passes{{{0, 0.1f, 600.0f, 0.0f, 0.0f, false, true, 2},
            {1, 0.8f, 100.0f, 0.0f, 0.0f, true, true, 2}, {2, 0.1f, 600.0f, 0.0f, 100.0f, true, false, 2},
            {4, 0.02f, 50.0f, 0.0f, 100.0f, false, true, 2}, {4, 0.02f, 50.0f, 1.0f, 100.0f, false, true, 2},
            {3, 0.1f, 600.0f, 0.25f, 0.0f, true, false, 2}, {0, 0.1f, 600.0f, 1.0f, 0.0f, true, true, 1},
            {2, 0.8f, 1100.0f, 1.0f, 0.0f, true, true, 2}}};
        float outputDb[frames];
        float sampleDelta = 0.0f, laneDelta = 0.0f, peak = 0.0f, reduction = 0.0f;
        const auto worse = [](float& worst, float a, float b) {
            const float delta = std::abs(a - b);
            worst = std::isfinite(delta) ? std::max(worst, delta) : 1.0f;
        };
        for (size_t pass = 0; pass < passes.size(); ++pass)
        {
            const Pass& c = passes[pass];
            p.fetAttack.store(c.attack);
            p.fetRelease.store(c.release);
            p.fetRatio.store(c.ratio);
            p.fetBlueRatio.store(c.ratio == 4 ? 10 : c.ratio + 1);
            p.fetTransient.store(c.transient);
            p.fetBlueScFilter.store(c.filter);
            for (int i = 0; i < frames; ++i) outputDb[i] = pass == 1 ? 0.0f : -8.0f + 0.1f * static_cast<float>(i);
            for (int k = 0; k < phases; ++k)
            {
                const auto t = static_cast<float>(k);
                whole->audio[0][k] = 0.15f * std::sin(0.07f * t);
                whole->audio[1][k] = 0.11f * std::cos(0.03f * t);
                whole->key[0][k] = 0.75f * std::sin(0.04f * t);
                whole->key[1][k] = pass == 2 ? 1.5f * t / phases : 0.45f * std::cos(0.06f * t);
            }
            *one = *whole;
            *own = *whole;
            // `at` samples into the buffers of channel `first` and up; held phases stand in for the oversampler's.
            const auto run = [&](duskaudio::MultiCompModes& engine, Buffers& b, int first, int count, int at, int samples) {
                float *audio[2], *key[2], *easing[2], *followed[2], *up[2], *out[2];
                for (int ch = 0; ch < count; ++ch)
                {
                    const int from = first + ch;
                    audio[ch] = b.audio[from] + at;
                    key[ch] = b.key[from] + at;
                    easing[ch] = b.easing[from] + at;
                    followed[ch] = b.followed[from];
                    up[ch] = b.up[from] + at * factor;
                    out[ch] = b.out[from] + at * factor;
                }
                engine.reduceFetBlock(mode, count, p, c.link, samples, audio, c.keyed ? key : nullptr, easing, followed);
                for (int ch = 0; ch < count; ++ch)
                    for (int k = 0; k < samples * factor; ++k) up[ch][k] = audio[ch][k / factor];
                engine.finishFetBlock(mode, count, samples, factor, late, outputDb + at, up, followed, out);
            };
            run(*block, *whole, 0, c.channels, 0, frames);
            for (int i = 0; i < frames; ++i) run(*single, *one, 0, c.channels, i, 1);
            const bool separate = pass < 4;   // no link so far
            if (separate) for (int ch = 0; ch < 2; ++ch) run(*apart[static_cast<size_t>(ch)], *own, ch, 1, 0, frames);
            for (int ch = 0; ch < c.channels; ++ch)
                for (int k = 0; k < phases; ++k)
                {
                    worse(sampleDelta, whole->out[ch][k], one->out[ch][k]);
                    if (separate) worse(laneDelta, whole->out[ch][k], own->out[ch][k]);
                    peak = std::max(peak, std::abs(whole->out[ch][k]));
                }
            reduction = std::min(reduction, block->gainReduction(mode, 0));
        }
        std::printf("FET %s blocks: peak %.4g, GR %.3f dB, off the single samples %.3g, off channels on their own %.3g\n",
                    blue ? "BLUE" : "BLACK", peak, reduction, sampleDelta, laneDelta);
        require(peak > 0.01f && reduction < -1.0f && sampleDelta < 1.0e-6f && laneDelta < 1.0e-6f,
                "a FET block is its samples one by one, and an unlinked pair two channels");
    }
}

// The references run their gain once a host sample: a steady 14 kHz tone comes back with what that gain's ripple folds to
// at 48 kHz. Those lines are the references' own, no more and no less (recorded 2026-12-23, dB below the tone, at the end
// of a second each at -20, -14 and -8 dBFS).
void testFetRippleLines()
{
    using P = MultiCompDSP::Parameter;
    constexpr int rate = 48000, block = 127, window = 9600;
    constexpr double pi = 3.14159265358979323846;
    constexpr std::array<int, 8> kiloHertz{{2, 6, 8, 12, 16, 18, 20, 22}};
    struct Case { const char* name; duskaudio::MultiCompMode mode; float ratio, attack; std::array<double, 8> lines; };
    const Case cases[]{
        {"FET BLACK 4:1, Attack .5", duskaudio::MultiCompMode::FET, 0.0f, 0.5f, {{-89.7, -84.9, -83.1, -78.0, -78.6, -88.0, -84.2, -87.3}}},
        {"FET BLACK All, Attack 1", duskaudio::MultiCompMode::FET, 4.0f, 1.0f, {{-67.4, -64.9, -63.1, -55.5, -56.1, -62.7, -64.7, -66.9}}},
        {"FET BLUE 4:1, Attack 1", duskaudio::MultiCompMode::FetBlue, 2.0f, 1.0f, {{-85.4, -83.4, -81.9, -73.3, -74.0, -79.9, -83.0, -85.0}}},
        {"FET BLUE 20:1, Attack .5", duskaudio::MultiCompMode::FetBlue, 4.0f, 0.5f, {{-83.8, -82.1, -80.3, -71.9, -72.4, -78.4, -81.6, -83.5}}}};
    for (const auto& c : cases)
    {
        MultiCompDSP dsp;
        dsp.setMode(static_cast<int>(c.mode));
        dsp.setOversampling(kOversampling4xSetting);
        dsp.setParameter(P::NoiseEnable, 0.0f);
        dsp.setParameter(P::FetInput, 10.0f);
        dsp.setParameter(P::FetOutput, 5.03662109375f);
        dsp.setParameter(c.mode == duskaudio::MultiCompMode::FET ? P::FetRatio : P::FetBlueRatio, c.ratio);
        dsp.setParameter(P::FetAttack, fetAttackPlain(c.attack));
        dsp.setParameter(P::FetRelease, fetReleasePlain(0.5f));
        dsp.setStereoLink(100.0f);
        dsp.prepare(rate, block);
        std::vector<double> out;
        const int end = 3 * rate + dsp.getLatencySamples();
        for (int offset = 0; offset < end; offset += block)
        {
            float in[block], left[block], right[block];
            for (int i = 0; i < block; ++i)
            {
                const int at = offset + i;
                const double level = std::pow(10.0, (-20.0 + 6.0 * std::min(at / rate, 2)) / 20.0);
                in[i] = static_cast<float>(level * std::sin(2.0 * pi * 14000.0 / rate * at));
            }
            const float* ins[]{in, in};
            float* outs[]{left, right};
            dsp.processBlock(ins, outs, 2, block);
            out.insert(out.end(), left, left + block);
        }
        const auto line = [&](int kHz) {
            double re = 0.0, im = 0.0;
            for (int i = 0; i < window; ++i)
            {
                const double turn = 2.0 * pi * i / window, phase = 2.0 * pi * 1000.0 * kHz / rate * i;
                const double x = out[static_cast<size_t>(end - window + i)] * (0.42 - 0.5 * std::cos(turn) + 0.08 * std::cos(2.0 * turn));
                re += x * std::cos(phase);
                im += x * std::sin(phase);
            }
            return std::hypot(re, im);
        };
        const double tone = line(14);
        require(std::isfinite(tone) && tone > 1.0e-3, "a FET mode passes a 14 kHz tone");
        double worst = 0.0;
        std::printf("%s, 14 kHz:", c.name);
        for (size_t k = 0; k < kiloHertz.size(); ++k)
        {
            const double level = 20.0 * std::log10(line(kiloHertz[k]) / tone);
            std::printf(" %d kHz %.1f (%+.2f)", kiloHertz[k], level, level - c.lines[k]);
            const double off = std::abs(level - c.lines[k]);
            worst = std::isfinite(off) ? std::max(worst, off) : std::numeric_limits<double>::infinity();
        }
        std::printf("\n");
        require(worst < 0.5, "a FET mode leaves its reference's own lines around a 14 kHz tone, within 0.5 dB");
    }
}

void testFetBlockSizeInvariance()
{
    for (const int ratio : {0, 4})
    {
        const auto small = renderReferenceFetProgramme(64, ratio);
        const auto large = renderReferenceFetProgramme(512, ratio);
        float signalPeak = 0.0f;
        float maximumDelta = 0.0f;
        for (size_t sample = 0; sample < small.size(); ++sample)
        {
            signalPeak = std::max(signalPeak, std::abs(small[sample]));
            maximumDelta = std::max(maximumDelta,
                                    std::abs(small[sample] - large[sample]));
        }
        std::printf("FET block invariance, Ratio position %d: signal peak %.9g max delta %.9g\n",
                    ratio, signalPeak, maximumDelta);
        require(signalPeak > 0.01f && maximumDelta < 1.0e-6f,
                "vintage FET programme timing is invariant between 64- and 512-sample blocks");
    }
}

void testFetResetClearsProgrammeAndColourState()
{
    constexpr int blockSize = 128;
    for (const int ratio : {0, 4})
    {
        MultiCompDSP reused;
        MultiCompDSP fresh;
        prepareReferenceFet(reused, 48000.0, blockSize, 0.8f, 0.625915527f, ratio);
        prepareReferenceFet(fresh, 48000.0, blockSize, 0.8f, 0.625915527f, ratio);
        std::array<float, blockSize> hot{}, scratch{}, reusedOut{}, freshOut{};
        for (int block = 0; block < 500; ++block)
        {
            for (int sample = 0; sample < blockSize; ++sample)
                hot[static_cast<size_t>(sample)] = 0.9f * std::sin(
                    2.0f * kPi * 100.0f * static_cast<float>(block * blockSize + sample)
                    / 48000.0f);
            const float* inputs[] = {hot.data()};
            float* outputs[] = {scratch.data()};
            reused.processBlock(inputs, outputs, 1, blockSize);
        }
        reused.reset();
        float maximumDelta = 0.0f;
        float signalPeak = 0.0f;
        for (int block = 0; block < 40; ++block)
        {
            for (int sample = 0; sample < blockSize; ++sample)
                hot[static_cast<size_t>(sample)] = 0.2f * std::sin(
                    2.0f * kPi * 997.0f * static_cast<float>(block * blockSize + sample)
                    / 48000.0f);
            const float* inputs[] = {hot.data()};
            float* reusedOutputs[] = {reusedOut.data()};
            float* freshOutputs[] = {freshOut.data()};
            reused.processBlock(inputs, reusedOutputs, 1, blockSize);
            fresh.processBlock(inputs, freshOutputs, 1, blockSize);
            for (int sample = 0; sample < blockSize; ++sample)
            {
                signalPeak = std::max(signalPeak,
                                      std::abs(freshOut[static_cast<size_t>(sample)]));
                maximumDelta = std::max(maximumDelta, std::abs(
                    reusedOut[static_cast<size_t>(sample)]
                    - freshOut[static_cast<size_t>(sample)]));
            }
        }
        std::printf("FET reset determinism, Ratio position %d: signal peak %.9g max delta %.9g\n",
                    ratio, signalPeak, maximumDelta);
        require(signalPeak > 0.01f && maximumDelta < 1.0e-7f,
                "vintage FET reset clears programme, detector, and coloration state");
    }
}

void testFetInternalStereoLinkReference()
{
    constexpr int sampleRate = 48000;
    constexpr int blockSize = 256;
    constexpr int totalSamples = 5 * sampleRate;
    constexpr int measureStart = 3 * sampleRate;
    constexpr int measureStop = 9 * sampleRate / 2;
    MultiCompDSP dsp;
    prepareReferenceFet(dsp, sampleRate, blockSize);
    std::array<float, blockSize> left{}, right{}, outputLeft{}, outputRight{};
    double leftPower = 0.0;
    double rightPower = 0.0;
    int measured = 0;
    for (int offset = 0; offset < totalSamples; offset += blockSize)
    {
        const int count = std::min(blockSize, totalSamples - offset);
        for (int sample = 0; sample < count; ++sample)
        {
            const int absolute = offset + sample;
            left[static_cast<size_t>(sample)] = duskaudio::decibelsToGain(-12.0f)
                * std::sin(2.0f * kPi * 997.0f * absolute / sampleRate);
            right[static_cast<size_t>(sample)] = duskaudio::decibelsToGain(-30.0f)
                * std::sin(2.0f * kPi * 1499.0f * absolute / sampleRate);
        }
        const float* inputs[] = {left.data(), right.data()};
        float* outputs[] = {outputLeft.data(), outputRight.data()};
        dsp.processBlock(inputs, outputs, 2, count);
        for (int sample = 0; sample < count; ++sample)
            if (offset + sample >= measureStart && offset + sample < measureStop)
            {
                const float l = outputLeft[static_cast<size_t>(sample)];
                const float r = outputRight[static_cast<size_t>(sample)];
                leftPower += static_cast<double>(l) * l;
                rightPower += static_cast<double>(r) * r;
                ++measured;
            }
    }
    const float leftDb = duskaudio::gainToDecibels(static_cast<float>(
        std::sqrt(leftPower / measured)));
    const float rightDb = duskaudio::gainToDecibels(static_cast<float>(
        std::sqrt(rightPower / measured)));
    // Reference levels (printed and asserted): the reference unit at Release .5, the Release prepareReferenceFet
    // drives, captured 2026-11-03 (fet/fixture_truth/capture_release_half.py), replacing the Release .666 capture.
    std::printf("FET internal stereo link: reference %.6f/%.6f measured %.6f/%.6f dBFS\n",
                -13.810075f, -31.808861f, leftDb, rightDb);
    require(std::abs(leftDb + 13.810075f) < 0.20f
                && std::abs(rightDb + 31.808861f) < 0.20f,
            "vintage FET internal link reproduces the asymmetric stereo reference");
}

void testFetStereoLinkPhaseLaw()
{
    // The installed unit is not power-sum linked: an equal in-phase right
    // channel is bit-identical to left-only, while an equal antiphase channel
    // makes the left output quieter. Re-captured 2026-10-16 at THIS test's
    // stimulus (997 Hz -12 dBFS, Input .8, Attack .5, Release .5, 4:1, left RMS
    // over 10-14 s; FET campaign evidence fet-colour-killtest-20261015, stale
    // and stale40): -0.126416 dB, the same at 36-40 s of a 40 s render. The
    // earlier -0.179579 is the unit at Release .66595459 (re-captured there:
    // -0.1796 at 10-14 s and at 36-40 s), not at the Release this test drives.
    constexpr int sampleRate = 48000;
    static constexpr int blockSize = 256; // MSVC: array extent inside the lambda
    constexpr int totalSamples = 15 * sampleRate;
    constexpr int measureStart = 10 * sampleRate;
    constexpr int measureStop = 14 * sampleRate;
    // Both channels are read (2026-11-03). With an equal right channel, in phase or in antiphase, the two inputs
    // have the same magnitude sample for sample, so the linked pair must apply the left channel's gain to the right:
    // the right output level has to equal the left's. kLinkSymmetryDb is the file's dual-mono identity bound
    // (testOptoInternalStereoLinkUsesSignedMaximum); main 92e1e201 reads R - L = 0 exactly in phase and in
    // antiphase. Left-only has a silent right input, so its right channel is printed, not asserted.
    constexpr float kLinkSymmetryDb = 1.0e-4f;
    const auto measure = [&](float rightScale, float& reductionDb, float& rightDb) {
        MultiCompDSP dsp;
        prepareReferenceFet(dsp, sampleRate, blockSize);
        std::array<float, blockSize> left{}, right{};
        std::array<float, blockSize> outputLeft{}, outputRight{};
        double leftPower = 0.0;
        double rightPower = 0.0;
        int measured = 0;
        for (int offset = 0; offset < totalSamples; offset += blockSize)
        {
            const int count = std::min(blockSize, totalSamples - offset);
            for (int sample = 0; sample < count; ++sample)
            {
                const int absolute = offset + sample;
                const float value = duskaudio::decibelsToGain(-12.0f)
                    * std::sin(2.0f * kPi * 997.0f * absolute / sampleRate);
                left[static_cast<size_t>(sample)] = value;
                right[static_cast<size_t>(sample)] = value * rightScale;
            }
            const float* inputs[] = {left.data(), right.data()};
            float* outputs[] = {outputLeft.data(), outputRight.data()};
            dsp.processBlock(inputs, outputs, 2, count);
            for (int sample = 0; sample < count; ++sample)
                if (offset + sample >= measureStart
                    && offset + sample < measureStop)
                {
                    const float value = outputLeft[static_cast<size_t>(sample)];
                    leftPower += static_cast<double>(value) * value;
                    const float valueRight = outputRight[static_cast<size_t>(sample)];
                    rightPower += static_cast<double>(valueRight) * valueRight;
                    ++measured;
                }
        }
        require(measured == measureStop - measureStart,
                "FET stereo phase-law window is complete");
        reductionDb = dsp.getGainReduction();
        rightDb = duskaudio::gainToDecibels(static_cast<float>(
            std::sqrt(rightPower / measured)));
        return duskaudio::gainToDecibels(static_cast<float>(
            std::sqrt(leftPower / measured)));
    };

    float leftOnlyReductionDb = 0.0f;
    float inPhaseReductionDb = 0.0f;
    float antiphaseReductionDb = 0.0f;
    float leftOnlyRightDb = 0.0f;
    float inPhaseRightDb = 0.0f;
    float antiphaseRightDb = 0.0f;
    const float leftOnlyDb = measure(0.0f, leftOnlyReductionDb, leftOnlyRightDb);
    const float inPhaseDb = measure(1.0f, inPhaseReductionDb, inPhaseRightDb);
    const float antiphaseDb = measure(-1.0f, antiphaseReductionDb, antiphaseRightDb);
    const float inPhaseResponseDb = inPhaseDb - leftOnlyDb;
    const float antiphaseResponseDb = antiphaseDb - leftOnlyDb;
    std::printf("FET stereo phase law: left-only %.9f in-phase %.9f "
                "response %+.9f, antiphase %.9f response %+.9f "
                "(reference -0.126416), GR %.9f/%.9f/%.9f\n",
                leftOnlyDb, inPhaseDb, inPhaseResponseDb,
                antiphaseDb, antiphaseResponseDb,
                leftOnlyReductionDb, inPhaseReductionDb,
                antiphaseReductionDb);
    std::printf("FET stereo phase law right channel: left-only %.9f (silent input, report only), "
                "in-phase %.9f R-L %+.9f, antiphase %.9f R-L %+.9f dB (symmetry bound %.1e)\n",
                leftOnlyRightDb, inPhaseRightDb, inPhaseRightDb - inPhaseDb,
                antiphaseRightDb, antiphaseRightDb - antiphaseDb,
                static_cast<double>(kLinkSymmetryDb));
    require(std::abs(inPhaseResponseDb) < 0.02f,
            "vintage FET equal in-phase link remains identical to left-only");
    requireParity(std::abs(antiphaseResponseDb + 0.126416f) < 0.03f,
            "vintage FET antiphase link reproduces the measured signed-maximum response");
    // Each right-channel check takes the class of the left-channel check of the same case, after all of those.
    require(std::abs(inPhaseRightDb - inPhaseDb) < kLinkSymmetryDb,
            "vintage FET equal in-phase link applies the left channel's gain to the right");
    requireParity(std::abs(antiphaseRightDb - antiphaseDb) < kLinkSymmetryDb,
            "vintage FET equal antiphase link applies the left channel's gain to the right");
}

// Returns the left output level; `rightLevelDb`, when given, receives the right output level over the same window.
float renderFetDenseStereoLevelDb(double sampleRate, float rightDbfs,
                                  float phaseCycles, float* rightLevelDb = nullptr)
{
    constexpr int blockSize = 512;
    const int totalSamples = static_cast<int>(std::lround(15.0 * sampleRate));
    const int measureStart = static_cast<int>(std::lround(10.0 * sampleRate));
    const int measureStop = static_cast<int>(std::lround(14.0 * sampleRate));
    MultiCompDSP dsp;
    prepareReferenceFet(dsp, sampleRate, blockSize);
    // The dense Wave 27 capture used the installed unit's campaign default,
    // not the 0.5 Release coordinate used by the older canonical phase test.
    dsp.setParameter(MultiCompDSP::Parameter::FetRelease,
                     fetReleasePlain(0.665954590f));
    std::array<float, blockSize> left{}, right{};
    std::array<float, blockSize> outputLeft{}, outputRight{};
    const double leftAmplitude = duskaudio::decibelsToGain(-12.0f);
    const double rightAmplitude = rightDbfs <= -150.0f
        ? 0.0 : duskaudio::decibelsToGain(rightDbfs);
    double power = 0.0;
    double rightPower = 0.0;
    int measured = 0;
    for (int offset = 0; offset < totalSamples; offset += blockSize)
    {
        const int count = std::min(blockSize, totalSamples - offset);
        for (int sample = 0; sample < count; ++sample)
        {
            const double cycles = 997.0 * (offset + sample) / sampleRate;
            left[static_cast<size_t>(sample)] = static_cast<float>(
                leftAmplitude * std::sin(2.0 * kPi * cycles));
            right[static_cast<size_t>(sample)] = static_cast<float>(
                rightAmplitude * std::sin(2.0 * kPi
                    * (cycles + phaseCycles)));
        }
        const float* inputs[] = {left.data(), right.data()};
        float* outputs[] = {outputLeft.data(), outputRight.data()};
        dsp.processBlock(inputs, outputs, 2, count);
        for (int sample = 0; sample < count; ++sample)
            if (offset + sample >= measureStart
                && offset + sample < measureStop)
            {
                const double value = outputLeft[static_cast<size_t>(sample)];
                power += value * value;
                const double valueRight = outputRight[static_cast<size_t>(sample)];
                rightPower += valueRight * valueRight;
                ++measured;
            }
    }
    if (rightLevelDb != nullptr)
        *rightLevelDb = duskaudio::gainToDecibels(static_cast<float>(
            std::sqrt(rightPower / measured)));
    return duskaudio::gainToDecibels(static_cast<float>(
        std::sqrt(power / measured)));
}

void testFetDenseStereoPhaseParity()
{
    // Exact reference Wave 27 same-stimulus link responses. The 96 kHz equal-level
    // quarter-cycle row is the exposed defect; the adjacent phases, the same
    // phase at 48 kHz, and the lower-level opposite arm reject a one-cell or
    // phase-only correction.
    struct Row
    {
        double sampleRate;
        float rightDbfs;
        float phaseCycles;
        float referenceResponseDb;
    };
    constexpr std::array<Row, 5> rows{{
        {48000.0, -12.0f, 0.250f, -0.179689254f},
        {96000.0, -12.0f, 0.125f, -0.182474400f},
        {96000.0, -12.0f, 0.250f, -0.180580158f},
        {96000.0, -12.0f, 0.375f, -0.178920248f},
        {96000.0, -18.0f, 0.250f,  0.000000000f},
    }};
    // The right channel is read too (2026-11-03) and printed, not asserted: no row is symmetric between the
    // channels (a quarter or eighth cycle apart, 6 dB apart, or a silent right), and the fixtures are left-only.
    // "R-L applied gain" is (right output - right input) - (left output - left input) in dB; main 92e1e201 reads
    // -0.00007 at a quarter cycle and +0.0030 / -0.0032 dB at an eighth / three eighths (the ripple meets the
    // two channels at different phases).
    float baselineRight48 = 0.0f, baselineRight96 = 0.0f;
    const float baseline48 = renderFetDenseStereoLevelDb(48000.0, -160.0f, 0.0f, &baselineRight48);
    const float baseline96 = renderFetDenseStereoLevelDb(96000.0, -160.0f, 0.0f, &baselineRight96);
    std::printf("FET dense stereo right channel: silent-right baselines 48/96 kHz R %.3f/%.3f dBFS (report only)\n",
                baselineRight48, baselineRight96);
    float worstError = 0.0f;
    for (const auto& row : rows)
    {
        float rightLevel = 0.0f;
        const float level = renderFetDenseStereoLevelDb(
            row.sampleRate, row.rightDbfs, row.phaseCycles, &rightLevel);
        const float baseline = row.sampleRate == 48000.0
            ? baseline48 : baseline96;
        const float response = level - baseline;
        const float error = response - row.referenceResponseDb;
        worstError = std::max(worstError, std::abs(error));
        std::printf("FET dense stereo: rate %.0f right %.1f phase %.3f "
                    "response reference/measured %.9f/%.9f error %+.9f dB\n",
                    row.sampleRate, row.rightDbfs, row.phaseCycles,
                    row.referenceResponseDb, response, error);
        std::printf("FET dense stereo right channel: rate %.0f right %.1f phase %.3f R %.9f dBFS, "
                    "R-L applied gain %+.9f dB (report only)\n",
                    row.sampleRate, row.rightDbfs, row.phaseCycles, rightLevel,
                    (rightLevel - row.rightDbfs) - (level + 12.0f));
    }
    std::printf("FET dense stereo: worst absolute response error %.9f dB\n",
                worstError);
    require(worstError < 0.020f,
            "vintage FET dense stereo phase surface matches the reference response");
}

std::array<float, 5> renderFetRecoveryH1Db(
    double sampleRate, double frequencyHz, float loudDbfs,
    float attackPosition, int ratio, float phaseDegrees, bool quietOnly)
{
    constexpr int blockSize = 512;
    constexpr std::array<double, 5> windowStarts{{1.5, 3.0, 4.5, 6.0, 7.0}};
    const int totalSamples = static_cast<int>(std::lround(8.0 * sampleRate));
    MultiCompDSP dsp;
    prepareReferenceFet(dsp, sampleRate, blockSize,
                        0.8f, 0.625915527f, ratio);
    dsp.setParameter(MultiCompDSP::Parameter::FetAttack,
                     fetAttackPlain(attackPosition));
    std::array<float, blockSize> left{}, right{};
    std::array<float, blockSize> outputLeft{}, outputRight{};
    std::array<double, 5> real{}, imaginary{};
    std::array<int, 5> counts{};
    const double phaseRadians = phaseDegrees * kPi / 180.0;
    for (int offset = 0; offset < totalSamples; offset += blockSize)
    {
        const int count = std::min(blockSize, totalSamples - offset);
        for (int sample = 0; sample < count; ++sample)
        {
            const int absolute = offset + sample;
            const bool loud = !quietOnly
                && absolute >= static_cast<int>(std::lround(1.0 * sampleRate))
                && absolute < static_cast<int>(std::lround(1.25 * sampleRate));
            const double amplitude = duskaudio::decibelsToGain(
                loud ? loudDbfs : -72.0f);
            const float value = static_cast<float>(amplitude * std::sin(
                2.0 * kPi * frequencyHz * absolute / sampleRate
                    + phaseRadians));
            left[static_cast<size_t>(sample)] = value;
            right[static_cast<size_t>(sample)] = value;
        }
        const float* inputs[] = {left.data(), right.data()};
        float* outputs[] = {outputLeft.data(), outputRight.data()};
        dsp.processBlock(inputs, outputs, 2, count);
        for (int sample = 0; sample < count; ++sample)
        {
            const int absolute = offset + sample;
            for (size_t window = 0; window < windowStarts.size(); ++window)
            {
                const int start = static_cast<int>(std::lround(
                    windowStarts[window] * sampleRate));
                const int stop = start + static_cast<int>(std::lround(
                    0.25 * sampleRate));
                if (absolute < start || absolute >= stop) continue;
                const double angle = 2.0 * kPi * frequencyHz
                    * (absolute - start) / sampleRate;
                const double value = outputLeft[static_cast<size_t>(sample)];
                real[window] += value * std::cos(angle);
                imaginary[window] -= value * std::sin(angle);
                ++counts[window];
            }
        }
    }
    std::array<float, 5> result{};
    for (size_t window = 0; window < result.size(); ++window)
    {
        const double amplitude = 2.0 * std::hypot(
            real[window], imaginary[window]) / counts[window];
        result[window] = duskaudio::gainToDecibels(
            static_cast<float>(amplitude));
    }
    return result;
}

// Recovery on the measured bursts and trains. The full music survey remains necessary.
void testFetProgrammeRecovery()
{
    constexpr int rate = 48000, block = 512, bin = 240;
    constexpr double pi = 3.1415926535897932384626433832795;
    double worst = 0.0;
    for (size_t row = 0; row < fetprogramme::points.size(); ++row)
    {
        const auto& p = fetprogramme::points[row];
        const bool deep = p.stimulus == 4 || p.stimulus == 5;
        const int burst = deep ? 7200 : p.stimulus == 2 ? 1200 : p.stimulus == 3 ? 6000 : 12000;
        const int period = deep ? 24000 : 12000;
        const int repeats = p.stimulus == 5 ? 5 : p.stimulus == 3 ? 7 : 0;
        const int lastEnd = rate + repeats * period + burst;
        const std::array<int, 4> times{{2400, 4800, 9600, p.stimulus == 5 ? 38400 : 19200}};
        const int total = lastEnd + times.back() + 4800;
        const double stepDb = deep ? 40.0 : p.stimulus == 0 ? 60.0 : 30.0;
        const double loud = deep ? std::sqrt(2.0) * std::pow(10.0, -4.4 / 20.0) : std::pow(10.0, -12.0 / 20.0);
        const double quiet = loud * std::pow(10.0, -stepDb / 20.0);
        MultiCompDSP dsp;
        prepareReferenceFet(dsp, rate, block, p.input, p.output, p.ratio);
        dsp.setParameter(MultiCompDSP::Parameter::FetAttack, fetAttackPlain(p.attack));
        dsp.setParameter(MultiCompDSP::Parameter::FetRelease, fetReleasePlain(p.release));
        std::array<float, block> left{}, right{}, outLeft{}, outRight{};
        const float* inputs[]{left.data(), right.data()};
        float* outputs[]{outLeft.data(), outRight.data()};
        for (int offset = 0; offset < 5 * rate; offset += block)
            dsp.processBlock(inputs, outputs, 2, std::min(block, 5 * rate - offset));
        std::vector<float> rendered(static_cast<size_t>(total + block));
        for (int offset = 0; offset < total + block; offset += block)
        {
            const int count = std::min(block, total + block - offset);
            for (int i = 0; i < count; ++i)
            {
                const int n = offset + i;
                const bool high = n >= rate && n < lastEnd
                    && (n - rate) % period < burst;
                const float value = static_cast<float>((high ? loud : quiet)
                    * std::sin(2.0 * pi * 1000.0 * n / rate));
                left[static_cast<size_t>(i)] = value;
                right[static_cast<size_t>(i)] = value;
            }
            dsp.processBlock(inputs, outputs, 2, count);
            std::copy_n(outLeft.data(), count, rendered.data() + offset);
        }
        const auto h1 = [&](int start) {
            double re = 0.0, im = 0.0;
            for (int i = 0; i < bin; ++i)
            {
                const double angle = 2.0 * pi * 1000.0 * i / rate;
                const double value = rendered[static_cast<size_t>(start + dsp.getLatencySamples() + i)];
                re += value * std::cos(angle); im -= value * std::sin(angle);
            }
            return 20.0 * std::log10(std::max(2.0 * std::hypot(re, im) / bin, 1.0e-15));
        };
        double baseline = 0.0;
        for (int b = 50; b < 150; ++b) baseline += h1(b * bin) / 100.0;
        const double charged = baseline - h1(lastEnd - 2 * bin) + stepDb;
        require(charged > 6.0, "FET programme fixture actually charges the compressor");
        for (size_t t = 0; t < times.size(); ++t)
        {
            const double gr = baseline - h1(lastEnd + times[t]);
            const double error = std::abs(gr - p.gr[t]);
            worst = std::max(worst, error);
            std::printf("FET programme recovery row %zu time %.0f ms native %.6f measured %.6f error %.6f dB\n",
                row, times[t] / 48.0, p.gr[t], gr, error);
            if (p.ratio == 4 && p.release >= 0.85f && times[t] == 2400)
                require(error < 1.0, "FET All-buttons fast release matches reference at 50 ms");
        }
    }
    std::printf("FET programme recovery maximum error %.9f dB (bound 1.0)\n", worst);
    require(worst < 1.0, "FET programme recovery stays within 1 dB across bursts and trains");
}

void testFetDenseStartupRecoveryParity(bool lateRecoveryOnly = false)
{
    // Wave 27's equal 8 s sources, rescored against the current binary. These
    // are absolute reference H1 levels in the five declared 250 ms windows; the
    // quiet render removes static device gain before the recovery residual is
    // compared. Both phases are required because the reference recovery state
    // is phase-sensitive, and both rates prevent a 96 kHz-only scalar patch.
    struct Row
    {
        double sampleRate;
        double frequencyHz;
        float loudDbfs;
        float attackPosition;
        int ratio;
        float phaseDegrees;
        std::array<float, 5> referenceBurstH1Db;
    };
    constexpr std::array<float, 5> referenceQuiet48At1k{{
        -41.893320337f, -41.893320368f, -41.893320383f,
        -41.893320383f, -41.893320342f}};
    constexpr std::array<float, 5> referenceQuiet48At4k{{
        -41.893301721f, -41.893301999f, -41.893301863f,
        -41.893301900f, -41.893301957f}};
    constexpr std::array<float, 5> referenceQuiet96At1k{{
        -41.893315285f, -41.893315284f, -41.893315295f,
        -41.893315299f, -41.893315299f}};
    constexpr std::array<float, 5> referenceQuiet96At4k{{
        -41.893256638f, -41.893256649f, -41.893256616f,
        -41.893256634f, -41.893256638f}};
    constexpr std::array<Row, 16> rows{{
        {48000.0, 1000.0, -30.0f, 1.0f, 0, 0.0f,
         {{-47.419350088f, -42.650442047f, -42.068162291f,
           -41.935354660f, -41.909370750f}}},
        {48000.0, 1000.0, -18.0f, 1.0f, 0, 0.0f,
         {{-54.036772679f, -43.774027215f, -42.343618938f,
           -42.002990460f, -41.935819549f}}},
        {48000.0, 1000.0, -6.0f, 0.0f, 0, 0.0f,
         {{-62.220349821f, -45.875034457f, -42.890472921f,
           -42.141661518f, -41.989978202f}}},
        {48000.0, 1000.0, -6.0f, 0.5f, 0, 0.0f,
         {{-62.348086472f, -45.918949483f, -42.902420025f,
           -42.144733190f, -41.991205368f}}},
        {48000.0, 1000.0, -6.0f, 1.0f, 0, 0.0f,
         {{-61.713930703f, -45.721158272f, -42.849444759f,
           -42.131120139f, -41.985762444f}}},
        {48000.0, 4000.0, -6.0f, 1.0f, 0, 0.0f,
         {{-61.749603648f, -45.733247595f, -42.852740715f,
           -42.131954906f, -41.986083237f}}},
        {48000.0, 1000.0, -6.0f, 0.5f, 1, 0.0f,
         {{-61.945040336f, -45.202601731f, -42.657725180f,
           -42.077761376f, -41.967769331f}}},
        {48000.0, 1000.0, -6.0f, 1.0f, 0, 90.0f,
         {{-61.705564454f, -45.718980353f, -42.848872874f,
           -42.130973182f, -41.985703692f}}},
        {96000.0, 1000.0, -30.0f, 1.0f, 0, 0.0f,
         {{-47.415809867f, -42.644629538f, -42.067771570f,
           -41.935679773f, -41.909903760f}}},
        {96000.0, 1000.0, -18.0f, 1.0f, 0, 0.0f,
         {{-54.027647794f, -43.769335252f, -42.343640894f,
           -42.003419066f, -41.936346456f}}},
        {96000.0, 1000.0, -6.0f, 0.0f, 0, 0.0f,
         {{-62.201864830f, -45.886727593f, -42.895905602f,
           -42.143223719f, -41.991170365f}}},
        {96000.0, 1000.0, -6.0f, 0.5f, 0, 0.0f,
         {{-62.322730153f, -45.915093954f, -42.902799746f,
           -42.145043299f, -41.991851560f}}},
        {96000.0, 1000.0, -6.0f, 1.0f, 0, 0.0f,
         {{-61.703073934f, -45.718643957f, -42.849774945f,
           -42.131019558f, -41.986576420f}}},
        {96000.0, 4000.0, -6.0f, 1.0f, 0, 0.0f,
         {{-61.715997425f, -45.722939034f, -42.850906413f,
           -42.131273036f, -41.986637300f}}},
        {96000.0, 1000.0, -6.0f, 0.5f, 1, 0.0f,
         {{-61.916516268f, -45.222883277f, -42.669602672f,
           -42.076591872f, -41.976011280f}}},
        {96000.0, 1000.0, -6.0f, 1.0f, 0, 90.0f,
         {{-61.697527700f, -45.716923653f, -42.849306859f,
           -42.130897452f, -41.986529699f}}},
    }};
    const auto quiet48At1k = renderFetRecoveryH1Db(
        48000.0, 1000.0, -72.0f, 0.5f, 0, 0.0f, true);
    const auto quiet48At4k = renderFetRecoveryH1Db(
        48000.0, 4000.0, -72.0f, 0.5f, 0, 0.0f, true);
    const auto quiet96At1k = renderFetRecoveryH1Db(
        96000.0, 1000.0, -72.0f, 0.5f, 0, 0.0f, true);
    const auto quiet96At4k = renderFetRecoveryH1Db(
        96000.0, 4000.0, -72.0f, 0.5f, 0, 0.0f, true);
    float worstResidual = 0.0f;
    float worstDeepLateResidual = 0.0f;
    for (const auto& row : rows)
    {
        const auto burst = renderFetRecoveryH1Db(
            row.sampleRate, row.frequencyHz, row.loudDbfs,
            row.attackPosition, row.ratio, row.phaseDegrees, false);
        const auto& quiet = row.sampleRate == 48000.0
            ? row.frequencyHz == 1000.0 ? quiet48At1k : quiet48At4k
            : row.frequencyHz == 1000.0 ? quiet96At1k : quiet96At4k;
        const auto& referenceQuiet = row.sampleRate == 48000.0
            ? row.frequencyHz == 1000.0
                ? referenceQuiet48At1k : referenceQuiet48At4k
            : row.frequencyHz == 1000.0
                ? referenceQuiet96At1k : referenceQuiet96At4k;
        for (size_t window = 0; window < burst.size(); ++window)
        {
            const float residual = (burst[window] - row.referenceBurstH1Db[window])
                - (quiet[window] - referenceQuiet[window]);
            worstResidual = std::max(worstResidual, std::abs(residual));
            if (row.ratio == 0 && row.loudDbfs == -6.0f && window >= 2)
                worstDeepLateResidual = std::max(worstDeepLateResidual, std::abs(residual));
            std::printf("FET dense recovery: rate %.0f carrier %.0f level %.0f "
                        "attack %.1f ratio %d phase %.0f window %zu "
                        "candidate-minus-reference residual %+.9f dB\n",
                        row.sampleRate, row.frequencyHz, row.loudDbfs,
                        row.attackPosition, row.ratio, row.phaseDegrees,
                        window, residual);
        }
    }
    // Deep 4:1 rows still carry measured release memory from +3.25 s.
    std::printf("FET deep 4:1 late recovery: worst absolute residual %.9f dB\n",
                worstDeepLateResidual);
    require(worstDeepLateResidual < 0.150f,
            "FET 4:1 preserves measured late recovery below the detector knee");
    if (lateRecoveryOnly)
        return;
    std::printf("FET dense recovery: worst absolute residual %.9f dB\n",
                worstResidual);
    require(worstResidual < 0.150f,
            "vintage FET post-burst recovery follows the reference phase/rate surface");
}

void armFetPostBurstRecovery(MultiCompDSP& dsp, int channels)
{
    constexpr int blockSize = 256;
    constexpr int loudSamples = 12000;
    constexpr int quietSamples = 2400;
    std::array<float, blockSize> left{}, right{}, outputLeft{}, outputRight{};
    const int totalSamples = loudSamples + quietSamples;
    for (int offset = 0; offset < totalSamples; offset += blockSize)
    {
        const int count = std::min(blockSize, totalSamples - offset);
        for (int sample = 0; sample < count; ++sample)
        {
            const int absolute = offset + sample;
            const float amplitude = duskaudio::decibelsToGain(
                absolute < loudSamples ? -6.0f : -72.0f);
            const float value = amplitude * std::sin(
                2.0f * kPi * 1000.0f * absolute / 48000.0f);
            left[static_cast<size_t>(sample)] = value;
            right[static_cast<size_t>(sample)] = value;
        }
        const float* inputs[] = {left.data(), right.data()};
        float* outputs[] = {outputLeft.data(), outputRight.data()};
        dsp.processBlock(inputs, outputs, channels, count);
    }
}

void testFetLoopStateLifecycle()
{
    // Replaces testFetPostBurstRecoveryLifecycle (2026-10-16, approved by the owner
    // 2026-10-17). The post-burst recovery gain that test armed belongs to the old
    // feed-forward arm; the C6 arm holds it at 1, so none of its assertions could
    // arm. The C6 arm's memory of a burst is its loop (the capacitor and the slow
    // populations, read here through the envelope gain they make). The same
    // lifecycle rules: it arms on a burst, reset clears it, and a settled bypass
    // is not a boundary: the chain keeps running, so the loop is exactly where the
    // same blocks leave a never-bypassed run, still holding reduction and lower
    // than where it was armed. Not asserted, and printed: prepare (it clears the
    // recovery state only; the envelope survived it in the old arm too, measured
    // -29.33 dB after prepare on 2026-10-16), leaving FET and a mono block.
    constexpr int blockSize = 256;
    const auto envelope = [](const MultiCompDSP& dsp) noexcept {
        return std::array<float, 2>{{
            duskaudio::MultiCompDSPTestAccess::fetGainReductionDb(dsp, 0),
            duskaudio::MultiCompDSPTestAccess::fetGainReductionDb(dsp, 1)}};
    };
    const auto isClear = [](const std::array<float, 2>& gains) noexcept {
        return gains[0] == 0.0f && gains[1] == 0.0f;
    };
    MultiCompDSP dsp;
    prepareReferenceFet(dsp, 48000.0, blockSize);
    armFetPostBurstRecovery(dsp, 2);
    const auto armed = envelope(dsp);
    dsp.prepare(48000.0, blockSize);
    const auto afterPrepare = envelope(dsp);
    prepareReferenceFet(dsp, 48000.0, blockSize);
    armFetPostBurstRecovery(dsp, 2);
    dsp.reset();
    const auto afterReset = envelope(dsp);

    std::array<float, blockSize> silence{}, outputLeft{}, outputRight{};
    const float* inputs[] = {silence.data(), silence.data()};
    float* outputs[] = {outputLeft.data(), outputRight.data()};
    prepareReferenceFet(dsp, 48000.0, blockSize);
    armFetPostBurstRecovery(dsp, 2);
    dsp.setBypass(true);
    for (int block = 0; block < 8; ++block)
        dsp.processBlock(inputs, outputs, 2, blockSize);
    const auto afterBypass = envelope(dsp);
    MultiCompDSP live;
    prepareReferenceFet(live, 48000.0, blockSize);
    armFetPostBurstRecovery(live, 2);
    std::array<float, blockSize> liveLeft{}, liveRight{};
    float* liveOutputs[] = {liveLeft.data(), liveRight.data()};
    for (int block = 0; block < 8; ++block)
        live.processBlock(inputs, liveOutputs, 2, blockSize);
    const auto afterLive = envelope(live);
    std::printf("FET loop state: armed %.6f/%.6f dB; prepare %.6f/%.6f; reset "
                "%.6f/%.6f; bypass %.6f/%.6f; never bypassed %.6f/%.6f\n",
                armed[0], armed[1], afterPrepare[0], afterPrepare[1],
                afterReset[0], afterReset[1], afterBypass[0], afterBypass[1],
                afterLive[0], afterLive[1]);
    require(armed[0] < -1.0f && armed[1] < -1.0f && isClear(afterReset),
            "FET loop state arms on a burst and clears on reset");
    require(afterBypass[0] == afterLive[0] && afterBypass[1] == afterLive[1],
            "settled bypass leaves the FET loop exactly where a never-bypassed "
            "run of the same blocks leaves it");
    require(afterBypass[0] < -1.0f && afterBypass[1] < -1.0f
                && afterBypass[0] > armed[0] && afterBypass[1] > armed[1],
            "the FET loop keeps holding, and releasing, through a settled bypass");
}

// --- vintage FET attack drive axis ---------------------------------------
//
// The FET limiter comparison campaign's headline dynamics finding is that the
// reference's attack time constant FALLS as it is driven harder
// (1.73 -> 1.03 -> 0.72 ms for -30 / -18 / -6 dBFS at attack knob 0.5) while
// this core's rose. The measurement below reproduces that campaign row
// in process: same programme (1 s of a -72 dBFS 1 kHz carrier then a
// phase-continuous burst), same estimator (exact 1 kHz quadrature
// demodulation through a one-cycle boxcar, first-order log-linear fit over
// 15-88 % of the 40-60 ms plateau starting half a carrier period in).
//
// Absolute milliseconds are NOT an oracle: the estimator carries a documented
// x1.85 relaxation-domain ambiguity and a -4..-10 % bias below 1 ms
// (report/opus_notes/wave3_validation.md). What is asserted is the direction of
// the drive axis, and mine/reference through this same estimator.
//
// `MultiCompCoreTest --fet-attack-drive` prints the whole grid; setting
// MC_FET_DUMP_GR=1 additionally dumps every `GRCURVE <drive> <knob> <ms> <dB>`
// sample, which is how the reference and this core were compared curve for
// curve rather than through a single fitted number.
//
// THE TAU AT -6 dBFS MOVES UNDER PURE COLOUR CHANGES, AND THAT IS THE
// ESTIMATOR, NOT THE CELL. Measured twice, on two independent colour-only
// changes to the vintage FET:
//
//   fetBroadbandK2 refit  tau -6 dBFS 3.238590 -> 3.626379 ms  (+12.0 %)
//   fetLowFrequencyK2     tau -6 dBFS 3.626379 -> 4.099728 ms  (+13.1 %)
//
// while `--fet-envelope-trace` -- which reads `d.envelope` straight off the
// mode state and never touches the demodulator -- returns a BIT-IDENTICAL
// FNV-1a digest over the 60 ms after onset across all three builds, at -6,
// -18 and -30 dBFS, with the plateau reduction unchanged to four decimals. The
// same runs show the OUTPUT peak moving (4.4361 -> 4.4568 -> 4.4568), so the
// control has a live positive arm: the audio really did change and the internal
// trajectory really did not. It cannot change: for the vintage arm `detect`
// comes from `|transformedInput * inputGain|`, never from `saturated`, so no
// colour coefficient has a path into the envelope.
//
// The mechanism is the demodulator. `quadratureEnvelope`'s one-period boxcar
// nulls harmonics exactly only for a STEADY amplitude; during the attack the 2f
// product is amplitude modulated and its cancellation is incomplete. At -6 dBFS
// the log-linear fit has 33 points inside a sub-millisecond band (against 104
// at -30 dBFS), so a tiny envelope perturbation moves the slope a lot -- the
// same rows move 0.05 % and 0.17 % at -30 and -18 dBFS.
//
// So: tau is a diagnostic (wave3b_validation.md section 3 already ratified
// that), the gate is the normalised curve RMS, and a colour change that moves
// tau at -6 dBFS while curve RMS moves 6e-06 is behaving correctly. Do not
// re-tune the attack law against it.

struct FetAttackMeasurement
{
    float driveDbfs = 0.0f;
    double plateauGrDb = 0.0;
    double tauMs = 0.0;
    // First crossing of 90 % of the plateau on the RUNNING MAXIMUM of the
    // reduction curve, scanned from half a carrier period in. It is better
    // conditioned than the log-linear tau -- the tau fit runs out of points
    // above about 30 dB of reduction and inverts sign against this metric
    // there, and the 63 % crossing saturates at the scan floor on every
    // reference row because the centred one-cycle boxcar has smeared the step.
    // The running maximum makes it immune to the first-cycle overshoot.
    //
    // It is NOT unconditionally trustworthy either, and the deep rows are where
    // it degrades: at -6 dBFS the whole knob sweep reads 0.6439 / 0.6276 /
    // 0.6041 ms, a 6 % spread across the entire control, all of it 0.10-0.14 ms
    // above the 0.5 ms scan floor, against a 6.8x spread at -30 dBFS. Above
    // ~30 dB of reduction neither estimator resolves this carrier; use the
    // curve RMS against the reference trajectory instead.
    double recovery90Ms = 0.0;
    // Whole-programme output peak. The base-rate FET output ceiling in
    // MultiCompDSP.cpp has its knee at 6.39712761; a first-cycle overshoot
    // above it puts clipping harmonics into the captures, so any change to the
    // attack must be checked against it.
    double outputPeak = 0.0;
    int fitPoints = 0;
    bool fitted = false;
};

double medianOf(std::vector<double> values)
{
    if (values.empty()) return std::numeric_limits<double>::quiet_NaN();
    std::sort(values.begin(), values.end());
    const size_t middle = values.size() / 2;
    return values.size() % 2 == 1
        ? values[middle]
        : 0.5 * (values[middle - 1] + values[middle]);
}

// One-carrier-period boxcar on the quadrature-demodulated signal. The boxcar
// is exactly one period long, so every harmonic of the carrier lands on a
// transfer-function null, and it is centred (the scorer's `mode="same"`), so
// the envelope is zero phase.
std::vector<double> quadratureEnvelope(const std::vector<double>& signal,
                                       double sampleRate, double frequency)
{
    const int period = static_cast<int>(std::lround(sampleRate / frequency));
    require(std::abs(sampleRate / frequency - period) < 1.0e-9,
            "carrier period is an integer number of samples");
    const int count = static_cast<int>(signal.size());
    std::vector<double> real(signal.size()), imaginary(signal.size());
    for (int n = 0; n < count; ++n)
    {
        const double phase = -2.0 * 3.14159265358979323846 * frequency * n / sampleRate;
        real[static_cast<size_t>(n)] = signal[static_cast<size_t>(n)] * std::cos(phase);
        imaginary[static_cast<size_t>(n)] = signal[static_cast<size_t>(n)] * std::sin(phase);
    }
    // numpy's convolve(..., mode="same") with an even-length kernel averages
    // samples n-period/2 .. n+period/2-1; zero outside the signal.
    const int back = period / 2;
    std::vector<double> envelope(signal.size());
    double sumReal = 0.0, sumImaginary = 0.0;
    // Prime the window. At n = 0 the centred boxcar spans -back .. period-1-back,
    // so indices 0 .. period-2-back are already inside it; the loop below only
    // ever ADDS index n+period-1-back, and it later SUBTRACTS those primed
    // indices as they leave. Without this the accumulator carries a constant
    // complex offset -sum(x[0 .. period-2-back]) forever. It was benign here by
    // accident -- the plugin's 27-sample latency keeps those samples 28.6 dB
    // below the quiet carrier -- but on a programme that starts at level it is
    // a multi-dB baseline error (measured: -78.008 dB read for a -72.000 dB
    // carrier), and this helper is meant to be reusable.
    for (int k = 0; k < period - 1 - back && k < count; ++k)
    {
        sumReal += real[static_cast<size_t>(k)];
        sumImaginary += imaginary[static_cast<size_t>(k)];
    }
    for (int n = 0; n < count; ++n)
    {
        const int enter = n + period - 1 - back;
        const int leave = n - 1 - back;
        if (enter < count)
        {
            sumReal += real[static_cast<size_t>(enter)];
            sumImaginary += imaginary[static_cast<size_t>(enter)];
        }
        if (leave >= 0)
        {
            sumReal -= real[static_cast<size_t>(leave)];
            sumImaginary -= imaginary[static_cast<size_t>(leave)];
        }
        envelope[static_cast<size_t>(n)] = 2.0 * std::hypot(sumReal, sumImaginary)
            / static_cast<double>(period);
    }
    return envelope;
}

struct FetAttackRender
{
    std::vector<double> output;
    int latency = 0;
    double peak = 0.0;
};

FetAttackRender renderFetAttack(float driveDbfs, float attackPosition, int ratio,
                                double sampleRate, double carrierHz, float pilotAmplitude = 0.0f)
{
    constexpr int blockSize = 256;
    constexpr double quietSeconds = 1.0;
    constexpr double burstSeconds = 0.25;
    constexpr double quietPeakDbfs = -72.0;
    const int totalSamples = static_cast<int>(
        std::lround((quietSeconds + burstSeconds) * sampleRate));
    const int loudFrom = static_cast<int>(std::lround(quietSeconds * sampleRate));

    MultiCompDSP dsp;
    prepareReferenceFet(dsp, sampleRate, blockSize, 0.8f, 0.625915527f, ratio);
    dsp.setParameter(MultiCompDSP::Parameter::FetAttack, fetAttackPlain(attackPosition));
    const bool readPilot = pilotAmplitude != 0.0f;
    dsp.setHostLatencyPadding(readPilot);
    const float quietAmplitude = duskaudio::decibelsToGain(
        static_cast<float>(quietPeakDbfs));
    const float loudAmplitude = duskaudio::decibelsToGain(driveDbfs);

    std::vector<float> left(static_cast<size_t>(blockSize));
    std::vector<float> right(static_cast<size_t>(blockSize));
    std::vector<float> outLeft(static_cast<size_t>(blockSize));
    std::vector<float> outRight(static_cast<size_t>(blockSize));
    FetAttackRender result;
    result.output.resize(static_cast<size_t>(totalSamples));
    constexpr std::array<float, 4> pilotCycle{{0.0f, 1.0f, 0.0f, -1.0f}};
    for (int offset = 0; offset < totalSamples; offset += blockSize)
    {
        const int count = std::min(blockSize, totalSamples - offset);
        for (int sample = 0; sample < count; ++sample)
        {
            const int absolute = offset + sample;
            // Phase continuous across the step, exactly as gen_stimuli.py
            // builds `amplitude_program`.
            const float value = (absolute < loudFrom ? quietAmplitude : loudAmplitude)
                * std::sin(2.0f * kPi * static_cast<float>(carrierHz)
                    * static_cast<float>(absolute) / static_cast<float>(sampleRate));
            left[static_cast<size_t>(sample)] = value;
            right[static_cast<size_t>(sample)] = readPilot
                ? pilotAmplitude * pilotCycle[static_cast<size_t>(absolute) % pilotCycle.size()] : value;
        }
        const float* inputs[] = {left.data(), right.data()};
        float* outputs[] = {outLeft.data(), outRight.data()};
        dsp.processBlock(inputs, outputs, 2, count);
        for (int sample = 0; sample < count; ++sample)
        {
            result.output[static_cast<size_t>(offset + sample)] = readPilot
                ? outRight[static_cast<size_t>(sample)] : 0.5
                * (static_cast<double>(outLeft[static_cast<size_t>(sample)])
                    + static_cast<double>(outRight[static_cast<size_t>(sample)]));
            result.peak = std::max(result.peak, std::max(
                std::abs(static_cast<double>(outLeft[static_cast<size_t>(sample)])),
                std::abs(static_cast<double>(outRight[static_cast<size_t>(sample)]))));
        }
    }
    result.latency = readPilot ? dsp.getHostLatencySamples() : dsp.getLatencySamples();
    return result;
}

FetAttackMeasurement measureFetAttack(float driveDbfs, float attackPosition = 0.5f,
                                      int ratio = 0, double sampleRate = 48000.0,
                                      std::vector<double>* reductionOut = nullptr,
                                      double carrierHz = 1000.0)
{
    constexpr double quietSeconds = 1.0;
    constexpr double quietPeakDbfs = -72.0;
    const auto render = renderFetAttack(driveDbfs, attackPosition, ratio, sampleRate, carrierHz);
    const auto envelope = quadratureEnvelope(render.output, sampleRate, carrierHz);
    // The core's own latency (2026-11-03): 67 host samples at every rate and oversampling setting, where the
    // former 67 scaled by the rate was right at 48 kHz only (62 at 44.1 kHz, 134 at 96 kHz).
    const int latency = render.latency;
    const auto gainDb = [&envelope](int index, double referencePeakDbfs) {
        return 20.0 * std::log10(std::max(envelope[static_cast<size_t>(index)], 1.0e-30))
            - referencePeakDbfs;
    };
    std::vector<double> quiet;
    for (int n = static_cast<int>(0.5 * sampleRate) + latency;
         n < static_cast<int>(0.9 * sampleRate) + latency; ++n)
        quiet.push_back(gainDb(n, quietPeakDbfs));
    const double baseline = medianOf(quiet);

    const int onset = static_cast<int>(std::lround(quietSeconds * sampleRate)) + latency;
    const int stop = onset + static_cast<int>(std::lround(0.060 * sampleRate));
    require(stop < static_cast<int>(render.output.size()), "attack window fits inside the rendered burst");
    std::vector<double> reductionDb, times;
    for (int n = onset; n < stop; ++n)
    {
        reductionDb.push_back(baseline - gainDb(n, driveDbfs));
        times.push_back(static_cast<double>(n - onset) / sampleRate);
    }
    if (std::getenv("MC_FET_DUMP_GR") != nullptr)
        for (size_t i = 0; i < reductionDb.size(); ++i)
            std::printf("GRCURVE %.1f %.4f %.6f %.6f\n",
                        static_cast<double>(driveDbfs),
                        static_cast<double>(attackPosition),
                        1000.0 * times[i], reductionDb[i]);
    std::vector<double> plateauSamples(
        reductionDb.begin() + static_cast<long>(std::lround(0.040 * sampleRate)),
        reductionDb.end());
    FetAttackMeasurement result;
    result.driveDbfs = driveDbfs;
    result.plateauGrDb = medianOf(plateauSamples);
    result.outputPeak = render.peak;

    // The scan starts where the fit does, half a carrier period in. Before
    // that the centred boxcar still straddles the pre-step carrier and the
    // demodulated amplitude spikes above the plateau on every row of both
    // devices -- scanning from zero reported the same 0.63 ms for laws a
    // factor of 2.2 apart, which is the artefact and not the attack.
    const size_t firstScannable = static_cast<size_t>(
        std::lround(0.5 / carrierHz * sampleRate));
    double runningMaximum = -1.0e30;
    for (size_t i = firstScannable; i < reductionDb.size(); ++i)
    {
        const double previous = runningMaximum;
        runningMaximum = std::max(runningMaximum, reductionDb[i]);
        if (runningMaximum < 0.90 * result.plateauGrDb) continue;
        // `previous` cannot already be above the threshold here: the guard
        // above tests exactly that quantity, so the loop would have broken one
        // iteration earlier. The only special case is the first scanned sample,
        // where there is no earlier point to interpolate from.
        result.recovery90Ms = i == firstScannable
            ? 1000.0 * times[i]
            : 1000.0 * (times[i - 1] + (times[i] - times[i - 1])
                * (0.90 * result.plateauGrDb - previous)
                / (runningMaximum - previous));
        break;
    }

    double sumX = 0.0, sumY = 0.0, sumXX = 0.0, sumXY = 0.0;
    int used = 0;
    for (size_t i = 0; i < reductionDb.size(); ++i)
    {
        const double fraction = reductionDb[i] / result.plateauGrDb;
        if (fraction < 0.15 || fraction > 0.88) continue;
        if (times[i] < 0.5 / carrierHz) continue;
        const double y = std::log(1.0 - fraction);
        sumX += times[i]; sumY += y;
        sumXX += times[i] * times[i]; sumXY += times[i] * y;
        ++used;
    }
    result.fitPoints = used;
    if (reductionOut != nullptr) *reductionOut = reductionDb;
    if (used >= 4)
    {
        const double denominator = used * sumXX - sumX * sumX;
        const double slope = (used * sumXY - sumX * sumY) / denominator;
        if (slope < 0.0)
        {
            result.tauMs = -1000.0 / slope;
            result.fitted = true;
        }
    }
    return result;
}

void reportFetSettledReduction()
{
    // positiveReduction is the settled static-law output, which is what the
    // drive law's clamp sees -- NOT the 40-60 ms plateau the attack estimator
    // reads (the programme-memory population is only ~5 % charged there).
    const float unity = renderReferenceFetRmsDb(-72.0f, 0.8f, 0.625915527f, 0)
        - (-72.0f - 3.0102999566f);
    for (int ratio : {0, 1, 2, 3, 4})
        for (float drive : {-48.0f, -45.0f, -42.0f, -39.0f, -36.0f, -30.0f, -18.0f, -6.0f})
        {
            if (ratio != 0 && drive != -6.0f) continue;
            const float through = renderReferenceFetRmsDb(
                drive, 0.8f, 0.625915527f, ratio) - (drive - 3.0102999566f);
            std::printf("  settled GR: ratio %d drive %+.0f dBFS -> %.4f dB\n",
                        ratio, static_cast<double>(drive),
                        static_cast<double>(unity - through));
        }
}

void reportFetAttackDriveAxis()
{
    reportFetSettledReduction();
    std::puts("FET attack drive axis (in-process, campaign estimator):");
    for (float attackPosition : {0.0f, 0.5f, 1.0f})
        for (float drive : {-48.0f, -45.0f, -42.0f, -39.0f, -36.0f, -30.0f, -18.0f, -6.0f})
        {
            const auto measured = measureFetAttack(drive, attackPosition);
            std::printf("  knob %.2f drive %+.0f dBFS: plateau GR %.4f dB tau %s ms (%d pts) t90 %.4f ms peak %.4f\n",
                        static_cast<double>(attackPosition), static_cast<double>(drive),
                        measured.plateauGrDb,
                        measured.fitted ? std::to_string(measured.tauMs).c_str() : "unfittable",
                        measured.fitPoints, measured.recovery90Ms, measured.outputPeak);
        }
    for (int ratio : {1, 2, 3, 4})
    {
        const auto measured = measureFetAttack(-6.0f, 0.5f, ratio);
        std::printf("  knob 0.50 drive -6 dBFS ratio index %d: plateau GR %.4f dB tau %s ms (%d pts) t90 %.4f ms peak %.4f\n",
                    ratio, measured.plateauGrDb,
                    measured.fitted ? std::to_string(measured.tauMs).c_str() : "unfittable",
                    measured.fitPoints, measured.recovery90Ms, measured.outputPeak);
    }
}

// The installed unit's own attack trajectory, measured through this same
// estimator and normalised to its own 40-60 ms plateau. Rendered by
// `probe_drive_axis.py` (dusk-audio-tools, the FET reference-comparison harness) from the
// reference AU at attack knob 0.5, ratio 4:1, input knob 0.8; each row is one
// source level. This is the campaign's PRIMARY dynamics gate: Wave 3b ratified
// the demotion of the fitted time constant to a diagnostic, because above
// ~30 dB of reduction the tau fit reports this core 1.6x SLOWER than the
// reference on a row where it reaches 90 % of plateau 2.45x SOONER, and the row
// ranking the two metrics produce is inverted.
constexpr int kFetReferenceCurvePoints = 79;
constexpr double kFetReferenceCurveFirstMs = 0.5;
constexpr double kFetReferenceCurveStepMs = 0.25;
constexpr float kFetCurveDrivesDbfs[5] = {-42.0f, -36.0f, -30.0f, -18.0f, -6.0f};
constexpr double kFetReferencePlateauDb[5] = {
    3.0336033509, 7.1708, 11.7581, 21.1670, 30.7397
};
constexpr double kFetReferenceCurve[5][kFetReferenceCurvePoints] = {
    // -42 dBFS: reference plateau 3.0336 dB, candidate curve RMS 0.0218
    {0.1265, 0.1933, 0.2695, 0.3330, 0.3960, 0.4438, 0.4904, 0.5290,
     0.5659, 0.5940, 0.6216, 0.6455, 0.6684, 0.6860, 0.7036, 0.7196,
     0.7351, 0.7467, 0.7585, 0.7697, 0.7806, 0.7887, 0.7972, 0.8056,
     0.8139, 0.8199, 0.8263, 0.8330, 0.8397, 0.8443, 0.8495, 0.8551,
     0.8607, 0.8644, 0.8686, 0.8734, 0.8781, 0.8811, 0.8845, 0.8885,
     0.8926, 0.8950, 0.8978, 0.9013, 0.9048, 0.9069, 0.9092, 0.9122,
     0.9154, 0.9171, 0.9191, 0.9218, 0.9246, 0.9261, 0.9278, 0.9302,
     0.9327, 0.9340, 0.9354, 0.9375, 0.9398, 0.9408, 0.9421, 0.9440,
     0.9460, 0.9469, 0.9479, 0.9496, 0.9515, 0.9522, 0.9530, 0.9546,
     0.9563, 0.9569, 0.9576, 0.9590, 0.9605, 0.9610, 0.9616},
    // -36 dBFS: reference plateau 7.1708 dB, candidate curve RMS 0.0322
    {0.2588, 0.3704, 0.4740, 0.5473, 0.6095, 0.6534, 0.6933, 0.7245,
     0.7522, 0.7730, 0.7926, 0.8090, 0.8241, 0.8356, 0.8468, 0.8567,
     0.8660, 0.8730, 0.8800, 0.8866, 0.8929, 0.8974, 0.9022, 0.9069,
     0.9114, 0.9146, 0.9180, 0.9216, 0.9252, 0.9275, 0.9302, 0.9332,
     0.9361, 0.9379, 0.9400, 0.9425, 0.9449, 0.9464, 0.9480, 0.9500,
     0.9521, 0.9532, 0.9546, 0.9563, 0.9581, 0.9590, 0.9601, 0.9616,
     0.9631, 0.9639, 0.9647, 0.9661, 0.9675, 0.9681, 0.9688, 0.9700,
     0.9712, 0.9717, 0.9723, 0.9734, 0.9745, 0.9749, 0.9754, 0.9763,
     0.9773, 0.9776, 0.9780, 0.9789, 0.9798, 0.9800, 0.9803, 0.9811,
     0.9819, 0.9821, 0.9824, 0.9830, 0.9838, 0.9839, 0.9841},
    // -30 dBFS: reference plateau 11.7581 dB, candidate curve RMS 0.0315
    {0.3716, 0.5086, 0.6133, 0.6793, 0.7306, 0.7656, 0.7961, 0.8194,
     0.8393, 0.8540, 0.8676, 0.8789, 0.8891, 0.8968, 0.9042, 0.9109,
     0.9170, 0.9215, 0.9260, 0.9303, 0.9344, 0.9372, 0.9402, 0.9432,
     0.9462, 0.9481, 0.9502, 0.9525, 0.9548, 0.9562, 0.9578, 0.9597,
     0.9616, 0.9626, 0.9639, 0.9655, 0.9670, 0.9678, 0.9688, 0.9701,
     0.9714, 0.9720, 0.9727, 0.9739, 0.9750, 0.9755, 0.9760, 0.9770,
     0.9780, 0.9784, 0.9788, 0.9797, 0.9806, 0.9809, 0.9812, 0.9820,
     0.9828, 0.9830, 0.9833, 0.9840, 0.9847, 0.9849, 0.9851, 0.9857,
     0.9863, 0.9865, 0.9866, 0.9872, 0.9878, 0.9878, 0.9879, 0.9885,
     0.9890, 0.9890, 0.9891, 0.9896, 0.9901, 0.9901, 0.9901},
    // -18 dBFS: reference plateau 21.1670 dB, candidate curve RMS 0.0273
    {0.5484, 0.6976, 0.7761, 0.8193, 0.8504, 0.8714, 0.8892, 0.9026,
     0.9137, 0.9220, 0.9296, 0.9359, 0.9415, 0.9456, 0.9496, 0.9532,
     0.9565, 0.9588, 0.9611, 0.9634, 0.9655, 0.9669, 0.9684, 0.9700,
     0.9716, 0.9725, 0.9735, 0.9748, 0.9761, 0.9768, 0.9776, 0.9787,
     0.9797, 0.9802, 0.9808, 0.9817, 0.9826, 0.9829, 0.9833, 0.9840,
     0.9848, 0.9850, 0.9853, 0.9859, 0.9866, 0.9868, 0.9870, 0.9875,
     0.9881, 0.9882, 0.9884, 0.9889, 0.9894, 0.9895, 0.9896, 0.9901,
     0.9906, 0.9906, 0.9906, 0.9911, 0.9915, 0.9915, 0.9916, 0.9920,
     0.9924, 0.9924, 0.9923, 0.9927, 0.9931, 0.9931, 0.9930, 0.9934,
     0.9937, 0.9937, 0.9936, 0.9939, 0.9943, 0.9942, 0.9942},
    // -6 dBFS: reference plateau 30.7397 dB, candidate curve RMS 0.0249
    {0.6611, 0.7898, 0.8484, 0.8785, 0.8995, 0.9142, 0.9266, 0.9354,
     0.9426, 0.9484, 0.9536, 0.9577, 0.9613, 0.9641, 0.9669, 0.9692,
     0.9713, 0.9729, 0.9745, 0.9760, 0.9774, 0.9784, 0.9794, 0.9805,
     0.9815, 0.9821, 0.9828, 0.9837, 0.9846, 0.9850, 0.9855, 0.9862,
     0.9869, 0.9872, 0.9876, 0.9882, 0.9888, 0.9890, 0.9892, 0.9897,
     0.9902, 0.9904, 0.9905, 0.9910, 0.9914, 0.9915, 0.9916, 0.9920,
     0.9924, 0.9925, 0.9925, 0.9929, 0.9932, 0.9933, 0.9933, 0.9936,
     0.9939, 0.9939, 0.9939, 0.9942, 0.9945, 0.9945, 0.9945, 0.9948,
     0.9951, 0.9950, 0.9950, 0.9952, 0.9955, 0.9955, 0.9954, 0.9956,
     0.9959, 0.9958, 0.9958, 0.9960, 0.9962, 0.9962, 0.9961},
};

// Independent fast-Attack row that exposed the first-cycle cubic
// extrapolation. Same reference AU, estimator, normalization and 0.5-20 ms
// sampling grid as kFetReferenceCurve, but Attack at 0.0 and source -6 dBFS.
// The ordinary attack-drive grid above deliberately fixes Attack at 0.5, so it
// passed unchanged while this row regressed from 0.0372 to 0.0495 under the
// old output-only startup correction. Keeping the complete 79-point curve
// prevents a single hand-picked early sample from standing in for its shape.
constexpr double kFetFastAttackReferenceCurve[kFetReferenceCurvePoints] = {
    0.5706071, 0.6871019, 0.7607918, 0.8010365, 0.8320398, 0.8535559,
    0.8728547, 0.8864650, 0.8985135, 0.9078389, 0.9167143, 0.9235340,
    0.9299250, 0.9350079, 0.9400243, 0.9441639, 0.9481543, 0.9512554,
    0.9543590, 0.9571029, 0.9597972, 0.9617954, 0.9638285, 0.9657916,
    0.9677510, 0.9690963, 0.9704762, 0.9719545, 0.9734467, 0.9743731,
    0.9753383, 0.9765010, 0.9776848, 0.9783268, 0.9789944, 0.9799258,
    0.9808852, 0.9813297, 0.9818037, 0.9825868, 0.9833999, 0.9837119,
    0.9840465, 0.9847241, 0.9854343, 0.9856527, 0.9858864, 0.9864811,
    0.9871073, 0.9872519, 0.9874151, 0.9879509, 0.9885175, 0.9886107,
    0.9887202, 0.9892094, 0.9897284, 0.9897819, 0.9898507, 0.9903024,
    0.9907831, 0.9908067, 0.9908413, 0.9912601, 0.9917069, 0.9917052,
    0.9917111, 0.9921007, 0.9925176, 0.9924949, 0.9924767, 0.9928406,
    0.9932309, 0.9931909, 0.9931529, 0.9934937, 0.9938602, 0.9938058,
    0.9937513,
};

// Worst normalised curve RMS accepted on any drive. Measured on this build:
// 0.0218 / 0.0321 / 0.0315 / 0.0273 / 0.0249, shallow to deep, so the worst row
// has 18 % of headroom. The bound is set by what it has to catch, not by taste:
// restoring only the three SHALLOW table entries to the values the previous,
// deep-anchored-only parabola extrapolated there reads 0.0436 at -42 dBFS, and
// restoring the whole pre-campaign law reads 0.1578. A bound of 0.045 would
// have let the first of those through, which is the exact defect this table
// exists to fix. The measurement is deterministic -- same binary, same numbers
// -- so the headroom does not have to cover run-to-run noise.
//
// It gates the SHAPE of the attack, so it fails for a law that is too fast as
// readily as for one that is too slow.
constexpr double kFetCurveRmsBound = 0.038;

double fetCurveRmsAgainstValues(const FetAttackMeasurement& measured,
                                const std::vector<double>& reductionDb,
                                double sampleRate, const double* reference)
{
    double sum = 0.0;
    int used = 0;
    for (int point = 0; point < kFetReferenceCurvePoints; ++point)
    {
        const double milliseconds = kFetReferenceCurveFirstMs
            + kFetReferenceCurveStepMs * point;
        const size_t index = static_cast<size_t>(
            std::lround(milliseconds * sampleRate / 1000.0));
        if (index >= reductionDb.size()) break;
        const double difference = reductionDb[index] / measured.plateauGrDb
            - reference[point];
        sum += difference * difference;
        ++used;
    }
    require(used == kFetReferenceCurvePoints,
            "the whole reference curve window is inside the rendered attack");
    return std::sqrt(sum / used);
}

double fetCurveRmsAgainstReference(const FetAttackMeasurement& measured,
                                   const std::vector<double>& reductionDb,
                                   double sampleRate, int driveIndex)
{
    return fetCurveRmsAgainstValues(
        measured, reductionDb, sampleRate, kFetReferenceCurve[driveIndex]);
}

void testFetAttackMatchesReferenceCurve()
{
    // Diagnostics only -- see kFetReferenceCurve. Kept because the DIRECTION of
    // the drive axis is the mechanism this law exists to fix, and the direction
    // is legible in tau on the rows where the fit is well conditioned.
    constexpr double referenceTauMs[5] = {4.918, 2.540, 1.729, 1.030, 0.724};
    double worst = 0.0;
    int worstDrive = -1;
    double worstDeepPlateauError = 0.0;
    double previousPlateau = -1.0e30;
    for (int driveIndex = 0; driveIndex < 5; ++driveIndex)
    {
        std::vector<double> curve;
        const auto measured = measureFetAttack(
            kFetCurveDrivesDbfs[driveIndex], 0.5f, 0, 48000.0, &curve);
        require(measured.plateauGrDb > previousPlateau,
                "the drive axis really is a monotonically increasing reduction");
        previousPlateau = measured.plateauGrDb;
        const double rms = fetCurveRmsAgainstReference(measured, curve, 48000.0, driveIndex);
        std::printf("FET attack curve: %+.0f dBFS plateau %.4f dB  curve RMS %.4f"
                    "  (tau %s ms, x%.3f reference)\n",
                    static_cast<double>(kFetCurveDrivesDbfs[driveIndex]),
                    measured.plateauGrDb, rms,
                    measured.fitted ? std::to_string(measured.tauMs).c_str() : "unfittable",
                    measured.fitted ? measured.tauMs / referenceTauMs[driveIndex] : 0.0);
        if (rms > worst) { worst = rms; worstDrive = driveIndex; }
        if (driveIndex >= 2)
            worstDeepPlateauError = std::max(
                worstDeepPlateauError,
                std::abs(measured.plateauGrDb - kFetReferencePlateauDb[driveIndex]));
    }
    std::printf("FET attack curve: worst %.4f at %+.0f dBFS, bound %.4f\n",
                worst, static_cast<double>(kFetCurveDrivesDbfs[worstDrive]),
                kFetCurveRmsBound);
    require(worst <= kFetCurveRmsBound,
            "every vintage FET drive point tracks the reference attack trajectory");

    std::vector<double> fastCurve;
    const auto fastMeasured = measureFetAttack(
        -6.0f, 0.0f, 0, 48000.0, &fastCurve);
    const double fastRms = fetCurveRmsAgainstValues(
        fastMeasured, fastCurve, 48000.0, kFetFastAttackReferenceCurve);
    std::printf("FET fast-Attack curve: -6 dBFS plateau %.4f dB  "
                "curve RMS %.4f, bound %.4f\n",
                fastMeasured.plateauGrDb, fastRms, kFetCurveRmsBound);
    require(fastRms <= kFetCurveRmsBound,
            "the vintage FET first-cycle colour tracks the complete fast-Attack reference curve");

    std::printf("FET attack deep plateau: worst absolute error %.4f dB, bound 0.2000 dB\n",
                worstDeepPlateauError);
    require(worstDeepPlateauError <= 0.20,
            "the vintage FET intermediate attack population reaches the measured deep plateau");
}

void testFetAttackAcceleratesWithDrive()
{
    // Direction, on the two shallowest and the two deepest measured drives.
    // Before this law was corrected the same points read 1.777 / 2.804 /
    // 4.885 ms at -30 / -18 / -6 dBFS -- monotonically SLOWER with drive, the
    // exact inverse of the reference's 1.729 / 1.030 / 0.724 ms.
    const auto shallow = measureFetAttack(-42.0f);
    const auto light = measureFetAttack(-36.0f);
    const auto middle = measureFetAttack(-18.0f);
    require(shallow.fitted && light.fitted && middle.fitted,
            "every well-conditioned vintage FET drive point yields an attack fit");
    std::printf("FET attack vs drive: %.4f dB -> %.4f ms, %.4f dB -> %.4f ms, "
                "%.4f dB -> %.4f ms\n",
                shallow.plateauGrDb, shallow.tauMs, light.plateauGrDb, light.tauMs,
                middle.plateauGrDb, middle.tauMs);
    require(light.tauMs < shallow.tauMs && middle.tauMs < light.tauMs,
            "vintage FET attack gets FASTER as drive deepens, as the reference does");
    // Spacing, not absolute milliseconds. The reference spans 4.918 -> 1.030 ms
    // over these three drives, a factor of 4.8; a law that merely tilted the
    // sign by a percent would satisfy the ordering above.
    const double span = shallow.tauMs / middle.tauMs;
    std::printf("FET attack drive span: %.4f (reference 4.775)\n", span);
    requireParity(span > 3.0 && span < 8.0,
            "the vintage FET attack drive axis spans the reference's factor of ~4.8");
    // No bound is asserted at -6 dBFS and none should be: there the estimator's
    // fit band collapses to a fraction of a millisecond and the fitted tau
    // stops tracking the cell entirely. testFetAttackMatchesReferenceCurve
    // gates that row, on the curve.
}

void testFetHighCarrierAttackKnobAxis()
{
    // The 1 kHz estimator has a 0.5 ms floor and cannot resolve the reference's
    // fast half of the Attack knob. At 4 kHz the period is exactly 12 samples;
    // the campaign estimator's synthetic self-check recovers 0.2--2.0 ms
    // exponentials within 3.1 %. These live-reference taus therefore pin the
    // low-knob region without retuning against the known 1 kHz dead zone.
    struct Point
    {
        float driveDbfs;
        float attackPosition;
        double referenceTauMs;
    };
    constexpr std::array<Point, 7> points{{
        {-30.0f, 0.00f, 2.873214},
        {-18.0f, 0.00f, 1.665809},
        { -6.0f, 0.00f, 1.320637},
        {-30.0f, 0.25f, 2.364919},
        {-18.0f, 0.25f, 1.457143},
        {-30.0f, 0.50f, 1.737511},
        {-30.0f, 1.00f, 0.188000},
    }};
    double worstRelativeError = 0.0;
    for (const auto& point : points)
    {
        const auto measured = measureFetAttack(
            point.driveDbfs, point.attackPosition, 0, 48000.0,
            nullptr, 4000.0);
        require(measured.fitted,
                "every selected 4 kHz FET attack-knob row yields a fit");
        const double relativeError
            = measured.tauMs / point.referenceTauMs - 1.0;
        worstRelativeError = std::max(
            worstRelativeError, std::abs(relativeError));
        std::printf("FET 4 kHz attack knob: drive %+.0f position %.2f "
                    "reference %.6f measured %.6f error %+.3f%%\n",
                    static_cast<double>(point.driveDbfs),
                    static_cast<double>(point.attackPosition),
                    point.referenceTauMs, measured.tauMs,
                    100.0 * relativeError);
    }
    std::printf("FET 4 kHz attack knob: worst relative tau error %.3f%%\n",
                100.0 * worstRelativeError);
    require(worstRelativeError < 0.25,
            "vintage FET Attack knob follows the resolved 4 kHz reference axis");
}

void testFetStartupPeakSurface()
{
    // Whole-capture peaks from the installed-unit 1 kHz dynamics campaign.
    // Every row uses the same -6 dBFS step, Input 0.8 and Output 0.625915527;
    // only Attack or Ratio changes. The old harness printed this quantity but
    // never asserted it, allowing 3.0--7.0 dB first-cycle errors to stay green.
    struct Point
    {
        float attackPosition;
        int ratioIndex;
        double referencePeak;
    };
    constexpr std::array<Point, 7> points{{
        {0.00f, 0, 3.040199757},
        {0.50f, 0, 2.489228725},
        {1.00f, 0, 0.911336124},
        {0.50f, 1, 2.128107786},
        {0.50f, 2, 1.832375646},
        {0.50f, 3, 1.477138281},
        {0.50f, 4, 2.583157301},
    }};
    double worstErrorDb = 0.0;
    for (const auto& point : points)
    {
        const auto measured = measureFetAttack(
            -6.0f, point.attackPosition, point.ratioIndex);
        const double errorDb = 20.0 * std::log10(
            measured.outputPeak / point.referencePeak);
        worstErrorDb = std::max(worstErrorDb, std::abs(errorDb));
        std::printf("FET startup peak: attack %.2f ratio %d reference %.6f "
                    "measured %.6f error %+.3f dB\n",
                    static_cast<double>(point.attackPosition), point.ratioIndex,
                    point.referencePeak, measured.outputPeak, errorDb);
    }
    std::printf("FET startup peak: worst absolute error %.3f dB\n",
                worstErrorDb);
    require(worstErrorDb < 0.75,
            "vintage FET first-cycle peaks match the installed-unit surface");
}

void reportFetQuietChannelAttack()
{
    // The right channel carries only a -80 dBFS pilot. Its odd component
    // cancels bleed from the left channel's 4 kHz step in the measurement.
    constexpr int sampleRate = 48000;
    constexpr double pilotHz = 12000.0;
    constexpr double referenceGrDb = 15.218;  // UADx 1176, two identical AU captures
    const auto positive = renderFetAttack(-18.0f, 0.25f, 0, sampleRate, 4000.0, 0.0001f);
    const auto negative = renderFetAttack(-18.0f, 0.25f, 0, sampleRate, 4000.0, -0.0001f);
    std::vector<double> pilot(positive.output.size());
    for (size_t i = 0; i < pilot.size(); ++i)
        pilot[i] = 0.5 * (positive.output[i] - negative.output[i]);
    const auto envelope = quadratureEnvelope(pilot, sampleRate, pilotHz);
    const int onset = sampleRate + positive.latency;
    const double before = medianOf({envelope.begin() + onset - sampleRate / 2,
                                    envelope.begin() + onset - sampleRate / 10});
    const double after = envelope[static_cast<size_t>(onset + sampleRate / 1000)];
    const double reduction = 20.0 * std::log10(before / after);
    std::printf("FET quiet-channel attack (report only): +1 ms UADx %.3f dB GR "
                "MC-2 %.3f dB GR residual %+.3f dB\n",
                referenceGrDb, reduction, reduction - referenceGrDb);
}

void testFetStartupStateLifecycleAndCounterSaturation()
{
    // All on the measured curve: the one FET BLACK setting whose onset correction these counters time.
    constexpr int kAll = 4;
    constexpr float kMeasuredCurve = 1.0f;
    constexpr std::array<float, 2> peaks{{0.25f, 0.75f}};
    constexpr std::array<int, 2> poisonedActiveSamples{{7, 11}};
    constexpr std::array<int, 2> poisonedSilentSamples{{13, 17}};
    const auto poisonState = [&](MultiCompDSP& dsp) {
        duskaudio::MultiCompDSPTestAccess::setFetStartupState(
            dsp, peaks, poisonedActiveSamples, poisonedSilentSamples);
    };
    const auto requireCleared = [&](const MultiCompDSP& dsp,
                                    const char* message) {
        require(duskaudio::MultiCompDSPTestAccess::fetStartupStateIsClear(dsp),
                message);
    };

    MultiCompDSP dsp;
    prepareReferenceFet(dsp, 48000.0, 64, 0.8f, 0.625915527f, kAll, kMeasuredCurve);
    dsp.prepare(48000.0, 64);

    poisonState(dsp);
    dsp.prepare(48000.0, 64);
    requireCleared(dsp,
        "repeated prepare clears both channels of FET startup peak/counter state");

    poisonState(dsp);
    dsp.reset();
    requireCleared(dsp,
        "reset clears both channels of FET startup peak/counter state");

    poisonState(dsp);
    dsp.setMode(static_cast<int>(duskaudio::MultiCompMode::VCA));
    std::array<float, 64> input{};
    std::array<float, 64> output{};
    const float* inputs[] = {input.data()};
    float* outputs[] = {output.data()};
    dsp.processBlock(inputs, outputs, 1, 1);
    requireCleared(dsp,
        "leaving FET clears both channels of FET startup peak/counter state");

    // Bypass is NOT a lifecycle boundary (owner decision 2026-09-18, P0b): the
    // chain runs on while bypassed, so the startup helpers have to be exactly
    // where the same 32 blocks leave them with no bypass at all. Channel 0 is
    // the live one and tracks the 0.5 it is still being given; channel 1 keeps
    // the poison untouched because a one-channel call never visits it.
    dsp.setMode(static_cast<int>(duskaudio::MultiCompMode::FET));
    dsp.reset();
    poisonState(dsp);
    dsp.setBypass(true);
    input.fill(0.5f); // keep the startup state armed until bypass has settled
    for (int block = 0; block < 32; ++block)
        dsp.processBlock(inputs, outputs, 1, static_cast<int>(input.size()));
    const auto afterBypass = duskaudio::MultiCompDSPTestAccess::fetStartupState(dsp);

    MultiCompDSP live;
    prepareReferenceFet(live, 48000.0, 64, 0.8f, 0.625915527f, kAll, kMeasuredCurve);
    live.prepare(48000.0, 64);
    live.setMode(static_cast<int>(duskaudio::MultiCompMode::FET));
    live.reset();
    poisonState(live);
    std::array<float, 64> liveOutput{};
    float* liveOutputs[] = {liveOutput.data()};
    for (int block = 0; block < 32; ++block)
        live.processBlock(inputs, liveOutputs, 1, static_cast<int>(input.size()));
    const auto afterLive = duskaudio::MultiCompDSPTestAccess::fetStartupState(live);

    // Where the active counter saturates: the first-cycle correction window
    // ends 0.5 ms past the anti-alias latency (MultiCompDSP.cpp, processBlock's
    // `correctionEndSamples`), and FET with no global lookahead reports exactly
    // that latency.
    const int correctionWindowEnd = dsp.getLatencySamples()
        + static_cast<int>(std::lround(0.00050 * 48000.0));
    std::printf("FET startup state under settled bypass: peak %.6f/%.6f "
                "active %d/%d silent %d/%d; never bypassed: peak %.6f/%.6f "
                "active %d/%d silent %d/%d; correction window ends at %d\n",
                static_cast<double>(afterBypass.inputPeak[0]),
                static_cast<double>(afterBypass.inputPeak[1]),
                afterBypass.activeSamples[0], afterBypass.activeSamples[1],
                afterBypass.silentSamples[0], afterBypass.silentSamples[1],
                static_cast<double>(afterLive.inputPeak[0]),
                static_cast<double>(afterLive.inputPeak[1]),
                afterLive.activeSamples[0], afterLive.activeSamples[1],
                afterLive.silentSamples[0], afterLive.silentSamples[1],
                correctionWindowEnd);
    require(afterBypass.inputPeak == afterLive.inputPeak
                && afterBypass.activeSamples == afterLive.activeSamples
                && afterBypass.silentSamples == afterLive.silentSamples,
            "settled bypass leaves the FET startup peak/counters exactly where a "
            "never-bypassed run of the same blocks leaves them");
    require(afterBypass.inputPeak[0] == 0.5f
                && afterBypass.activeSamples[0] == correctionWindowEnd
                && afterBypass.silentSamples[0] == 0,
            "settled bypass keeps the live FET startup channel tracking its input");
    require(afterBypass.inputPeak[1] == peaks[1]
                && afterBypass.activeSamples[1] == poisonedActiveSamples[1]
                && afterBypass.silentSamples[1] == poisonedSilentSamples[1],
            "a one-channel call leaves the second FET startup channel untouched "
            "through a settled bypass");

    constexpr int fullCorrectionSamples = 12;
    constexpr int correctionEndSamples = 24;
    int activeSamples = correctionEndSamples;
    float worstPastWindowBlend = 0.0f;
    for (int sample = 0; sample < 1000000; ++sample)
        worstPastWindowBlend = std::max(
            worstPastWindowBlend,
            duskaudio::MultiCompDSPTestAccess::advanceFetStartupBlend(
                activeSamples, fullCorrectionSamples,
                correctionEndSamples));
    std::printf("FET startup state: peak/counters clear prepare/reset/mode yes, "
                "counter after 1000000 post-window samples %d, blend %.9g\n",
                activeSamples, static_cast<double>(worstPastWindowBlend));
    require(activeSamples == correctionEndSamples,
        "FET startup active counter saturates at the correction-window end");
    require(worstPastWindowBlend == 0.0f,
        "FET startup blend stays exactly zero after the correction window");
}

// ---------------------------------------------------------------------------
// Wave 20 neighbours for the base-rate startup peak ceiling.
//
// The ceiling adds the first per-channel state the vintage path has ever
// carried in `MultiCompDSP` itself rather than in `MultiCompModes`: a
// preallocated input-scratch buffer plus a running source peak, an active
// counter and a silence counter. Every path that shares that state is
// enumerated here. The stage is deliberately gated on Output position, runs
// after the mid/side decode and follows the AUDIO input rather than the
// sidechain, so each of those is asserted rather than assumed.
struct FetStartupProbeConfig
{
    double sampleRate = 48000.0;
    int blockSize = 256;
    float outputPosition = 0.625915527f;
    int oversampling = kOversampling2xSetting;
    int ratio = 0;
    float attackPosition = 0.0f;
    float driveDbfs = -6.0f;
    float sidechainDbfs = 0.0f;       // 0 == follow driveDbfs
    int channels = 1;
    bool inPlace = false;
    float stereoLink = 100.0f;
    bool externalSidechain = false;
    double leadSilenceSeconds = 0.050;
    double burstSeconds = 0.120;
    double gapSeconds = 0.0;          // optional silent gap, then a second burst
    double secondBurstSeconds = 0.0;
    bool startAtPeak = false;
};

struct FetStartupProbeResult
{
    std::vector<float> left;
    double firstBurstPeak = 0.0;      // |out| over the first 3 ms of burst one
    double secondBurstPeak = 0.0;     // |out| over the first 3 ms of burst two
    double settledPeak = 0.0;         // |out| over the last 20 ms of burst one
};

FetStartupProbeResult renderFetStartupProbe(const FetStartupProbeConfig& cfg)
{
    const double sr = cfg.sampleRate;
    const int lead = static_cast<int>(std::lround(cfg.leadSilenceSeconds * sr));
    const int burst = static_cast<int>(std::lround(cfg.burstSeconds * sr));
    const int gap = static_cast<int>(std::lround(cfg.gapSeconds * sr));
    const int burst2 = static_cast<int>(std::lround(cfg.secondBurstSeconds * sr));
    const int total = lead + burst + gap + burst2;

    MultiCompDSP dsp;
    prepareReferenceFet(dsp, sr, cfg.blockSize, 0.8f, cfg.outputPosition,
                        cfg.ratio);
    dsp.setOversampling(cfg.oversampling);
    dsp.setStereoLink(cfg.stereoLink);
    dsp.setExternalSidechain(cfg.externalSidechain);
    dsp.setParameter(MultiCompDSP::Parameter::ExternalSidechain,
                     cfg.externalSidechain ? 1.0f : 0.0f);
    dsp.setParameter(MultiCompDSP::Parameter::FetAttack,
                     fetAttackPlain(cfg.attackPosition));
    dsp.prepare(sr, cfg.blockSize);

    const float amplitude = duskaudio::decibelsToGain(cfg.driveDbfs);
    const float sidechainAmplitude = cfg.sidechainDbfs < 0.0f
        ? duskaudio::decibelsToGain(cfg.sidechainDbfs) : amplitude;
    const auto sourceAt = [&](int n) {
        const bool active = (n >= lead && n < lead + burst)
            || (burst2 > 0 && n >= lead + burst + gap);
        if (! active) return 0.0f;
        const float phase = 2.0f * kPi * 1000.0f
            * static_cast<float>(n) / static_cast<float>(sr);
        return amplitude * (cfg.startAtPeak ? std::cos(phase) : std::sin(phase));
    };

    const int nCh = cfg.channels;
    std::vector<std::vector<float>> in(static_cast<size_t>(nCh),
        std::vector<float>(static_cast<size_t>(cfg.blockSize)));
    std::vector<std::vector<float>> out(static_cast<size_t>(nCh),
        std::vector<float>(static_cast<size_t>(cfg.blockSize)));
    std::vector<std::vector<float>> sc(static_cast<size_t>(nCh),
        std::vector<float>(static_cast<size_t>(cfg.blockSize)));

    FetStartupProbeResult result;
    result.left.resize(static_cast<size_t>(total));
    for (int offset = 0; offset < total; offset += cfg.blockSize)
    {
        const int count = std::min(cfg.blockSize, total - offset);
        for (int ch = 0; ch < nCh; ++ch)
            for (int s = 0; s < count; ++s)
            {
                in[static_cast<size_t>(ch)][static_cast<size_t>(s)]
                    = sourceAt(offset + s);
                sc[static_cast<size_t>(ch)][static_cast<size_t>(s)]
                    = sourceAt(offset + s) * (sidechainAmplitude / amplitude);
            }
        std::vector<const float*> inputs(static_cast<size_t>(nCh));
        std::vector<const float*> sidechains(static_cast<size_t>(nCh));
        std::vector<float*> outputs(static_cast<size_t>(nCh));
        for (int ch = 0; ch < nCh; ++ch)
        {
            inputs[static_cast<size_t>(ch)] = in[static_cast<size_t>(ch)].data();
            sidechains[static_cast<size_t>(ch)]
                = sc[static_cast<size_t>(ch)].data();
            outputs[static_cast<size_t>(ch)] = cfg.inPlace
                ? in[static_cast<size_t>(ch)].data()
                : out[static_cast<size_t>(ch)].data();
        }
        if (cfg.externalSidechain)
            dsp.processBlockExternal(inputs.data(), sidechains.data(),
                                     outputs.data(), nCh, count);
        else
            dsp.processBlock(inputs.data(), outputs.data(), nCh, count);
        std::copy_n(outputs[0], count,
                    result.left.data() + offset);
    }

    // The core's own latency, as in measureFetAttack (2026-11-03): 67 scaled by the rate missed it off 48 kHz.
    const int latency = dsp.getLatencySamples();
    const auto peakOver = [&result, total](int from, int to) {
        double peak = 0.0;
        for (int n = std::max(0, from); n < std::min(total, to); ++n)
            peak = std::max(peak, std::abs(
                static_cast<double>(result.left[static_cast<size_t>(n)])));
        return peak;
    };
    const int firstOnset = lead + latency;
    // Measured over the correction window itself (0.5 ms), not a few
    // milliseconds of it: outside that window the stage is inert by
    // construction, and a wider window would let an uncorrected later sample
    // mask a correction that never happened.
    const int window = static_cast<int>(std::lround(0.0005 * sr));
    result.firstBurstPeak = peakOver(firstOnset, firstOnset + window);
    result.settledPeak = peakOver(lead + burst + latency
                                      - static_cast<int>(std::lround(0.020 * sr)),
                                  lead + burst + latency);
    if (burst2 > 0)
    {
        const int secondOnset = lead + burst + gap + latency;
        result.secondBurstPeak = peakOver(secondOnset, secondOnset + window);
    }
    return result;
}

double maximumDeltaOf(const std::vector<float>& a, const std::vector<float>& b)
{
    require(a.size() == b.size(), "startup neighbour renders are the same length");
    double worst = 0.0;
    for (size_t n = 0; n < a.size(); ++n)
        worst = std::max(worst, std::abs(static_cast<double>(a[n])
                                         - static_cast<double>(b[n])));
    return worst;
}

void testFetStartupCeilingNeighbours()
{
    // The original absolute ceiling bounds protect the calibration point
    // and check that increasing Output still lets the crest rise. External
    // keys below use the original source-indexed table at both positions.
    constexpr double kCeilingTargetAtMinusSix = 2.7164;
    FetStartupProbeConfig base;
    FetStartupProbeConfig atTarget = base;
    atTarget.driveDbfs = -6.0f;
    atTarget.attackPosition = 0.0f;
    FetStartupProbeConfig faded = atTarget;
    faded.outputPosition = 0.90f;
    const auto atDefault = renderFetStartupProbe(atTarget);
    const auto atHigh = renderFetStartupProbe(faded);
    // First 3 ms of a 1 kHz burst after 50 ms of silence. Reference captures
    // use Input 0.8, Release 0.5 and 4:1. Check both the ceiling at high
    // drive and the quieter onset at intermediate Attack settings.
    struct Crest
    {
        float attack, output;
        double peak;
        float drive = -6.0f;
        double rate = 48000.0;
        int oversampling = kOversampling2xSetting;
        bool startAtPeak = false;
    };
    constexpr Crest crests[] = {
        {0.0f, 0.30f, 0.1117971}, {0.0f, 0.50f, 1.0832016},
        {1.0f, 0.50f, 0.3246771}, {0.5f, 0.70f, 4.0562439},
        {0.0f, 0.80f, 6.7288871},
        {0.50f, 0.70f, 1.2062300, -30.0f},
        {0.75f, 0.70f, 1.0444682, -30.0f, 96000.0},
        {0.80f, 0.70f, 2.7654371, -11.0f, 192000.0, kOversampling4xSetting},
        {0.95f, 0.70f, 1.8575864, -9.0f, 96000.0, kOversampling4xSetting},
        {1.00f, 0.70f, 1.6646589, -9.0f, 192000.0, kOversampling4xSetting},
        {0.90f, 0.70f, 2.8480256, -18.0f, 44100.0, kOversamplingOffSetting, true},
    };
    double worstCrestDb = 0.0;
    for (const auto& crest : crests)
    {
        auto cfg = atTarget;
        cfg.attackPosition = crest.attack;
        cfg.outputPosition = crest.output;
        cfg.driveDbfs = crest.drive;
        cfg.sampleRate = crest.rate;
        cfg.oversampling = crest.oversampling;
        cfg.startAtPeak = crest.startAtPeak;
        const double peak = renderFetStartupProbe(cfg).firstBurstPeak;
        const double error = 20.0 * std::log10(std::max(1.0e-12, peak) / crest.peak);
        std::printf("FET onset %.0f Hz %.0f dBFS attack %.2f output %.2f peak %.7f error %+.3f dB\n",
                    crest.rate, crest.drive, crest.attack, crest.output, peak, error);
        worstCrestDb = std::max(worstCrestDb, std::abs(error));
    }
    require(worstCrestDb < 1.0, "FET 4:1 onset follows the Output control within 1 dB");

    std::printf("FET startup neighbours: ceiling target %.4f  peak at Output "
                "0.6259 %.6f (%.3fx)  peak at Output 0.90 %.6f (%.3fx)\n",
                kCeilingTargetAtMinusSix, atDefault.firstBurstPeak,
                atDefault.firstBurstPeak / kCeilingTargetAtMinusSix,
                atHigh.firstBurstPeak,
                atHigh.firstBurstPeak / kCeilingTargetAtMinusSix);
    require(atDefault.settledPeak > 1.0e-3 && atHigh.settledPeak > 1.0e-3,
            "startup neighbour programme actually produces signal");
    require(atDefault.firstBurstPeak
                < 1.20 * kCeilingTargetAtMinusSix,
            "the startup ceiling is REACHED at the default Output position and "
            "holds the first cycle at its measured target");
    require(atHigh.firstBurstPeak > 1.50 * kCeilingTargetAtMinusSix,
            "FET onset rises beyond the calibration ceiling at Output 0.90");

    // 2. Determinism neighbours. Each must be EXACTLY zero: the stage adds no
    //    rate-dependent smoothing, so any block-boundary or state-carry defect
    //    shows up as a non-zero delta rather than a small one.
    FetStartupProbeConfig small = base;  small.blockSize = 64;
    FetStartupProbeConfig large = base;  large.blockSize = 512;
    const double blockDelta = maximumDeltaOf(
        renderFetStartupProbe(small).left, renderFetStartupProbe(large).left);

    FetStartupProbeConfig stereo = base; stereo.channels = 2;
    const double monoStereoDelta = maximumDeltaOf(
        atDefault.left, renderFetStartupProbe(stereo).left);

    FetStartupProbeConfig inPlace = base; inPlace.inPlace = true;
    const double inPlaceDelta = maximumDeltaOf(
        atDefault.left, renderFetStartupProbe(inPlace).left);

    FetStartupProbeConfig unlinked = base;
    unlinked.channels = 2; unlinked.stereoLink = 0.0f;
    FetStartupProbeConfig linked = base;
    linked.channels = 2; linked.stereoLink = 100.0f;
    const double linkDelta = maximumDeltaOf(
        renderFetStartupProbe(unlinked).left, renderFetStartupProbe(linked).left);

    // The first cycle's height is the amplifier's, set by the audio alone: the
    // key acts later. With the sidechain 24 dB quieter the peak must stay where
    // it is, within the 1 dB the onsets above are held to; a ceiling read from
    // the sidechain would sit at the -30 dBFS target, 9 dB lower.
    FetStartupProbeConfig external = atTarget; external.externalSidechain = true;
    FetStartupProbeConfig externalFaded = external;
    externalFaded.outputPosition = 0.90f;
    FetStartupProbeConfig quietSidechain = external;
    quietSidechain.sidechainDbfs = -30.0f;
    const auto externalRender = renderFetStartupProbe(external);
    const auto quietScRender = renderFetStartupProbe(quietSidechain);
    const double sidechainDelta = maximumDeltaOf(
        atDefault.left, externalRender.left);
    const double sidechainDeltaStageOff = maximumDeltaOf(
        atHigh.left, renderFetStartupProbe(externalFaded).left);

    std::printf("FET startup neighbours: block %.9g  mono/stereo %.9g  "
                "in-place %.9g  link %.9g | external-SC delta %.6g "
                "(stage off %.6g) first-cycle peak %.6f (%.3fx target)\n",
                blockDelta, monoStereoDelta, inPlaceDelta, linkDelta,
                sidechainDelta, sidechainDeltaStageOff,
                quietScRender.firstBurstPeak,
                quietScRender.firstBurstPeak / kCeilingTargetAtMinusSix);
    require(blockDelta == 0.0,
            "startup ceiling is identical for 64- and 512-sample blocks");
    require(monoStereoDelta == 0.0,
            "startup ceiling treats a mono render and the left channel of an "
            "identical stereo render alike");
    require(inPlaceDelta == 0.0,
            "startup ceiling reads the preserved input scratch, not the "
            "overwritten in-place output");
    require(linkDelta == 0.0,
            "startup ceiling is unchanged by the stereo link law for identical "
            "channels");
    require(std::abs(20.0 * std::log10(std::max(1.0e-12, quietScRender.firstBurstPeak) / externalRender.firstBurstPeak)) < 1.0,
            "the FET onset's height comes from the audio input, not from a 24 dB quieter external sidechain");

    // 3. Lifecycle neighbours: prepare twice, reset, and a fresh instance must
    //    all agree, and leaving and re-entering FET must clear the state.
    {
        MultiCompDSP twice;
        prepareReferenceFet(twice, 48000.0, base.blockSize, 0.8f,
                            base.outputPosition, 0);
        twice.prepare(48000.0, base.blockSize);
        twice.prepare(48000.0, base.blockSize);   // must be safe to repeat
        std::array<float, 64> silence{};
        const float* inputs[] = {silence.data()};
        std::array<float, 64> scratch{};
        float* outputs[] = {scratch.data()};
        twice.processBlock(inputs, outputs, 1, 0);          // zero-sample block
        twice.processBlock(inputs, outputs, 1, 64);
        std::puts("FET startup neighbours: prepare-twice and zero-sample block "
                  "survived");
    }

    // 4. Silence rearm. The stage zeroes its source peak and its active
    //    counter after 2 ms of input below -60 dBFS, and without that a second
    //    burst would arrive with `fetStartupActiveSamples` long past the end of
    //    the correction window and get no correction at all. Half a second of
    //    silence both rearms the stage and lets the detector release, so the
    //    second burst presents the same uncorrected 5.95 first cycle as the
    //    first one did -- if it is still held at the target, the stage rearmed.
    FetStartupProbeConfig rearm = atTarget;
    rearm.burstSeconds = 0.060; rearm.gapSeconds = 0.500;
    rearm.secondBurstSeconds = 0.060;
    const auto rearmed = renderFetStartupProbe(rearm);
    std::printf("FET startup neighbours: rearm after 500 ms silence, first "
                "%.6f (%.3fx target) second %.6f (%.3fx target)\n",
                rearmed.firstBurstPeak,
                rearmed.firstBurstPeak / kCeilingTargetAtMinusSix,
                rearmed.secondBurstPeak,
                rearmed.secondBurstPeak / kCeilingTargetAtMinusSix);
    // The upper bound is the one that bites: a stage that failed to rearm would
    // leave the second burst uncorrected at about 5.95 (2.19x). The lower bound
    // only guards against a silent render -- half a second is not long enough
    // for the detector to release fully, so the second burst legitimately
    // presents a smaller raw first cycle than the first (observed 0.554x).
    require(rearmed.secondBurstPeak > 0.25 * kCeilingTargetAtMinusSix
                && rearmed.secondBurstPeak
                    < 1.20 * kCeilingTargetAtMinusSix,
            "the startup ceiling rearms after a silence longer than its 2 ms "
            "threshold and holds the next burst's first cycle at the target");

    // 5. Oversampling and sample rate. The stage runs at the base rate and its
    //    window is expressed in seconds, so every combination must both run and
    //    still hold the same absolute target; state sized for one rate and
    //    reused at another, or a window that collapsed to nothing at 96 kHz,
    //    would show up here as a lost correction.
    for (const int oversampling : {kOversamplingOffSetting, kOversampling2xSetting,
                                   kOversampling4xSetting})
        for (const double rate : {44100.0, 48000.0, 96000.0})
        {
            FetStartupProbeConfig cell = atTarget;
            cell.oversampling = oversampling; cell.sampleRate = rate;
            const auto rendered = renderFetStartupProbe(cell);
            std::printf("FET startup neighbours: oversampling %d rate %.0f "
                        "first-cycle peak %.6f (%.3fx target)\n",
                        oversampling, rate, rendered.firstBurstPeak,
                        rendered.firstBurstPeak / kCeilingTargetAtMinusSix);
            require(rendered.firstBurstPeak < 1.20 * kCeilingTargetAtMinusSix,
                    "the startup ceiling holds its target at every "
                    "oversampling setting and sample rate");
        }

    // 6. Mode exit/re-entry and settled bypass. Both clear the stage's state;
    //    a leaked source peak would suppress the next burst's first cycle.
    const auto renderThroughDetour = [&](bool useBypass) {
        MultiCompDSP dsp;
        prepareReferenceFet(dsp, 48000.0, base.blockSize, 0.8f,
                            base.outputPosition, 0);
        dsp.setParameter(MultiCompDSP::Parameter::FetAttack,
                         fetAttackPlain(base.attackPosition));
        dsp.prepare(48000.0, base.blockSize);
        std::vector<float> in(static_cast<size_t>(base.blockSize));
        std::vector<float> out(static_cast<size_t>(base.blockSize));
        const float amplitude = duskaudio::decibelsToGain(base.driveDbfs);
        // Drive it hot so the stage is armed and charged, then detour.
        for (int block = 0; block < 40; ++block)
        {
            for (int s = 0; s < base.blockSize; ++s)
                in[static_cast<size_t>(s)] = amplitude * std::sin(
                    2.0f * kPi * 1000.0f
                    * static_cast<float>(block * base.blockSize + s) / 48000.0f);
            const float* inputs[] = {in.data()};
            float* outputs[] = {out.data()};
            dsp.processBlock(inputs, outputs, 1, base.blockSize);
        }
        if (useBypass)
        {
            dsp.setBypass(true);
            for (int block = 0; block < 400; ++block)
            {
                std::fill(in.begin(), in.end(), 0.0f);
                const float* inputs[] = {in.data()};
                float* outputs[] = {out.data()};
                dsp.processBlock(inputs, outputs, 1, base.blockSize);
            }
            dsp.setBypass(false);
        }
        else
        {
            dsp.setMode(static_cast<int>(duskaudio::MultiCompMode::VCA));
            for (int block = 0; block < 400; ++block)
            {
                std::fill(in.begin(), in.end(), 0.0f);
                const float* inputs[] = {in.data()};
                float* outputs[] = {out.data()};
                dsp.processBlock(inputs, outputs, 1, base.blockSize);
            }
            dsp.setMode(static_cast<int>(duskaudio::MultiCompMode::FET));
        }
        dsp.reset();
        // Now the same programme a fresh instance would see.
        const int lead = static_cast<int>(std::lround(0.050 * 48000.0));
        const int burstSamples = static_cast<int>(std::lround(0.120 * 48000.0));
        std::vector<float> rendered(static_cast<size_t>(lead + burstSamples));
        for (int offset = 0; offset < lead + burstSamples;
             offset += base.blockSize)
        {
            const int count = std::min(base.blockSize,
                                       lead + burstSamples - offset);
            for (int s = 0; s < count; ++s)
            {
                const int n = offset + s;
                in[static_cast<size_t>(s)] = n < lead ? 0.0f
                    : amplitude * std::sin(2.0f * kPi * 1000.0f
                        * static_cast<float>(n) / 48000.0f);
            }
            const float* inputs[] = {in.data()};
            float* outputs[] = {out.data()};
            dsp.processBlock(inputs, outputs, 1, count);
            std::copy_n(out.data(), count, rendered.data() + offset);
        }
        return rendered;
    };
    FetStartupProbeConfig freshCfg = base;
    freshCfg.leadSilenceSeconds = 0.050; freshCfg.burstSeconds = 0.120;
    const auto freshRender = renderFetStartupProbe(freshCfg).left;
    const double modeDelta = maximumDeltaOf(freshRender, renderThroughDetour(false));
    const double bypassDelta = maximumDeltaOf(freshRender, renderThroughDetour(true));
    std::printf("FET startup neighbours: FET->VCA->FET+reset %.9g  "
                "settled-bypass+reset %.9g\n", modeDelta, bypassDelta);
    require(modeDelta == 0.0,
            "leaving and re-entering FET leaves no startup ceiling state behind");
    require(bypassDelta == 0.0,
            "a settled bypass leaves no startup ceiling state behind");
}

// ---------------------------------------------------------------------------
// Vintage-FET broadband H2 surface: FetBlackVoice::kEven, which the settled second harmonic reads
// (`fetBroadbandK2` in the notes below was the table they replaced).
//
// The table was indexed by the value the old processor computed per sample as
// `-gainToDecibels(envelope + 0.001f)` -- NOT by the settled output-referred
// reduction the campaign's render probes report, and not by the published
// meter. The +0.001 offset alone costs 0.087 dB at 20 dB of reduction, and the
// envelope ripples with the programme, so a fit performed in any other
// coordinate lands its anchors in the wrong segment. Wave 7b's coordinate
// artifact was exactly this class of error in a different table; this harness
// exists so the H2 fit is done in the coordinate the code consumes.
struct FetHarmonicMeasurement
{
    double reductionDbMean = 0.0;   // the fetBroadbandK2 argument, window mean
    double reductionDbMin = 0.0;
    double reductionDbMax = 0.0;
    double h1Dbfs = 0.0;
    double h2Dbfs = 0.0;
    double h3Dbfs = 0.0;
    double h5Dbfs = 0.0;
    double h2RelativeDb = 0.0;
    // The COMPLEX second-harmonic amplitude, same DFT and normalisation as
    // h2Dbfs. Wave 9 needs it because the vintage FET's 2f output is the sum of
    // two contributions -- `k2 * h2` (broadband) and `lowFrequencyK2 *
    // colourLowH2` (the 250 Hz two-pole path) -- which at 100 Hz arrive nearly
    // in QUADRATURE: the two-pole low pass shifts by -21.8 deg per pole there,
    // and squaring doubles that to -87 deg. A magnitude-only reading cannot
    // separate them, and inverting for the coefficient one of them needs is a
    // complex problem, not a scalar one. h1 is carried for the same reason: the
    // relative measure the campaign scores is h2 referred to it.
    double h1Real = 0.0, h1Imag = 0.0;
    double h2Real = 0.0, h2Imag = 0.0;
    double h3Real = 0.0, h3Imag = 0.0;
    double h5Real = 0.0, h5Imag = 0.0;
};

// Renders one settled sine through the vintage FET in process. The default
// 3.0-4.5 s coherent-DFT window matches `harmonic_levels`; callers can select
// the campaign's longer 9.0-10.5 s convergence window. The block size is
// deliberately coprime with the 1 kHz period at 48 kHz (48 samples) so the
// envelope samples walk every phase of the detector ripple instead of aliasing
// onto three of them.
FetHarmonicMeasurement measureFetHarmonics(double frequencyHz, float inputDbfs,
                                           float inputPosition, int ratio = 0,
                                           double sampleRate = 48000.0,
                                           int blockSize = 13,
                                           double totalSeconds = 5.0,
                                           double measureStartSeconds = 3.0,
                                           double measureStopSeconds = 4.5,
                                           float releasePosition = 0.5f)
{
    const int totalSamples = static_cast<int>(
        std::lround(totalSeconds * sampleRate));
    const int measureStart = static_cast<int>(
        std::lround(measureStartSeconds * sampleRate));
    const int measureStop = static_cast<int>(
        std::lround(measureStopSeconds * sampleRate));
    MultiCompDSP dsp;
    prepareReferenceFet(dsp, sampleRate, blockSize,
                        inputPosition, 0.625915527f, ratio);
    dsp.setParameter(MultiCompDSP::Parameter::FetRelease,
                     fetReleasePlain(releasePosition));
    std::vector<float> input(static_cast<size_t>(blockSize));
    std::vector<float> output(static_cast<size_t>(blockSize));
    const double amplitude = duskaudio::decibelsToGain(inputDbfs);
    double realPart[5] = {0.0, 0.0, 0.0, 0.0, 0.0};
    double imagPart[5] = {0.0, 0.0, 0.0, 0.0, 0.0};
    double reductionSum = 0.0;
    double reductionMin = std::numeric_limits<double>::max();
    double reductionMax = -std::numeric_limits<double>::max();
    int reductionCount = 0;
    int measured = 0;
    for (int offset = 0; offset < totalSamples; offset += blockSize)
    {
        const int count = std::min(blockSize, totalSamples - offset);
        for (int sample = 0; sample < count; ++sample)
            input[static_cast<size_t>(sample)] = static_cast<float>(
                amplitude * std::sin(2.0 * duskaudio::kDuskPi * frequencyHz
                    * static_cast<double>(offset + sample) / sampleRate));
        const float* inputs[] = {input.data()};
        float* outputs[] = {output.data()};
        dsp.processBlock(inputs, outputs, 1, count);
        for (int sample = 0; sample < count; ++sample)
        {
            const int absolute = offset + sample;
            if (absolute < measureStart || absolute >= measureStop)
                continue;
            const double value = output[static_cast<size_t>(sample)];
            for (int harmonic = 0; harmonic < 5; ++harmonic)
            {
                const double phase = 2.0 * duskaudio::kDuskPi * frequencyHz
                    * static_cast<double>(harmonic + 1)
                    * static_cast<double>(absolute) / sampleRate;
                realPart[harmonic] += value * std::cos(phase);
                imagPart[harmonic] -= value * std::sin(phase);
            }
            ++measured;
        }
        if (offset + count > measureStart && offset < measureStop)
        {
            const float envelope = duskaudio::decibelsToGain(
                duskaudio::MultiCompDSPTestAccess::fetGainReductionDb(dsp, 0));
            const double reduction = -static_cast<double>(
                duskaudio::gainToDecibels(envelope + 0.001f));
            reductionSum += reduction;
            reductionMin = std::min(reductionMin, reduction);
            reductionMax = std::max(reductionMax, reduction);
            ++reductionCount;
        }
    }
    require(measured == measureStop - measureStart && reductionCount > 0,
            "FET harmonic render measures exactly the requested coherent window");
    FetHarmonicMeasurement result;
    result.reductionDbMean = reductionSum / static_cast<double>(reductionCount);
    result.reductionDbMin = reductionMin;
    result.reductionDbMax = reductionMax;
    const auto levelDb = [measured](double re, double im) {
        const double magnitude = 2.0 * std::hypot(re, im)
            / static_cast<double>(measured);
        return 20.0 * std::log10(std::max(magnitude, 1.0e-30));
    };
    result.h1Dbfs = levelDb(realPart[0], imagPart[0]);
    result.h2Dbfs = levelDb(realPart[1], imagPart[1]);
    result.h3Dbfs = levelDb(realPart[2], imagPart[2]);
    result.h5Dbfs = levelDb(realPart[4], imagPart[4]);
    result.h2RelativeDb = result.h2Dbfs - result.h1Dbfs;
    const double scale = 2.0 / static_cast<double>(measured);
    result.h1Real = realPart[0] * scale;
    result.h1Imag = imagPart[0] * scale;
    result.h2Real = realPart[1] * scale;
    result.h2Imag = imagPart[1] * scale;
    result.h3Real = realPart[2] * scale;
    result.h3Imag = imagPart[2] * scale;
    result.h5Real = realPart[4] * scale;
    result.h5Imag = imagPart[4] * scale;
    return result;
}

struct FetDetectorMeasurement
{
    double reductionDbMean = 0.0;
    double reductionDbMinimum = 0.0;
    double reductionDbMaximum = 0.0;
};

// Null-method diagnostic for the vintage detector's private transformer path.
// The ordinary render and the external-sidechain render receive the same sine
// as audio and detector input. Their audio path is therefore identical. The
// only intended difference is at the mode's detector selection: internal
// reads inputTransformerFet, external reads the raw prepared sidechain. Reading
// the mode envelope directly avoids attributing GR-dependent audio coloration
// or harmonic energy to the detector.
FetDetectorMeasurement measureFetDetectorTransformer(
    double frequencyHz, float inputDbfs, float inputPosition,
    bool external, double sampleRate)
{
    constexpr int blockSize = 1;
    const int totalSamples = static_cast<int>(std::lround(12.0 * sampleRate));
    const int measureStart = static_cast<int>(std::lround(9.0 * sampleRate));
    const int measureStop = static_cast<int>(std::lround(10.5 * sampleRate));
    MultiCompDSP dsp;
    prepareReferenceFet(dsp, sampleRate, blockSize,
                        inputPosition, 0.625915527f, 0);
    dsp.setParameter(MultiCompDSP::Parameter::ExternalSidechain,
                     external ? 1.0f : 0.0f);
    const double amplitude = duskaudio::decibelsToGain(inputDbfs);
    double reductionSum = 0.0;
    double reductionMinimum = std::numeric_limits<double>::max();
    double reductionMaximum = -std::numeric_limits<double>::max();
    int measured = 0;
    float input = 0.0f;
    float output = 0.0f;
    for (int sample = 0; sample < totalSamples; ++sample)
    {
        input = static_cast<float>(amplitude * std::sin(
            2.0 * duskaudio::kDuskPi * frequencyHz
            * static_cast<double>(sample) / sampleRate));
        const float* inputs[] = {&input};
        float* outputs[] = {&output};
        if (external)
        {
            const float* sidechains[] = {&input};
            dsp.processBlockExternal(inputs, sidechains, outputs, 1, 1);
        }
        else
            dsp.processBlock(inputs, outputs, 1, 1);
        if (sample < measureStart || sample >= measureStop)
            continue;
        const double reduction = -static_cast<double>(
            duskaudio::MultiCompDSPTestAccess::fetGainReductionDb(dsp, 0));
        reductionSum += reduction;
        reductionMinimum = std::min(reductionMinimum, reduction);
        reductionMaximum = std::max(reductionMaximum, reduction);
        ++measured;
    }
    require(measured == measureStop - measureStart,
            "FET detector null measures exactly the campaign 9.0-10.5 second window");
    return {reductionSum / static_cast<double>(measured),
            reductionMinimum, reductionMaximum};
}

void reportFetDetectorFrequencyNull()
{
    std::puts("FET detector transformer null (external raw minus internal transformed GR):");
    for (double sampleRate : {48000.0, 96000.0})
        for (double frequencyHz : {40.0, 60.0, 100.0, 1000.0,
                                   15900.0, 16000.0, 16100.0})
            for (const auto point : {std::array<float, 2>{{0.6f, -30.0f}},
                                     std::array<float, 2>{{0.8f, -18.0f}}})
            {
                const auto internal = measureFetDetectorTransformer(
                    frequencyHz, point[1], point[0], false, sampleRate);
                const auto external = measureFetDetectorTransformer(
                    frequencyHz, point[1], point[0], true, sampleRate);
                std::printf("  rate %.0f f %7.1f i%.1f src %+.0f: "
                            "internal %.7f [%.7f %.7f] external %.7f "
                            "[%.7f %.7f] delta %+.7f dB\n",
                            sampleRate, frequencyHz,
                            static_cast<double>(point[0]),
                            static_cast<double>(point[1]),
                            internal.reductionDbMean,
                            internal.reductionDbMinimum,
                            internal.reductionDbMaximum,
                            external.reductionDbMean,
                            external.reductionDbMinimum,
                            external.reductionDbMaximum,
                            external.reductionDbMean - internal.reductionDbMean);
            }
}

// Diagnostic grid: places every campaign harmonic row on the `fetBroadbandK2`
// axis and reports what the in-process DSP produces there. Not gated -- the
// gate is testFetBroadbandHarmonicSurface below.
void reportFetBroadbandK2Surface()
{
    std::puts("FET broadband H2 surface (in-process, fetBroadbandK2 coordinate):");
    for (double frequency : {1000.0, 100.0})
        for (float inputPosition : {0.2f, 0.3f, 0.4f, 0.5f, 0.6f, 0.7f, 0.8f,
                                    0.9f, 1.0f})
            // -45 and -15 dBFS are Wave 9 additions, and only the reduction
            // axis motivates them: at 100 Hz the knob/level product jumps from
            // 1.39 to 2.58 dB of reduction with nothing between, and from 4.97
            // to 6.92, which are the two steepest stretches of the
            // low-frequency colour law. Leaving a segment sampled only at its
            // edges is the exact hole Wave 8 found in `fetBroadbandK2`.
            for (float level : {-48.0f, -46.0f, -45.0f, -42.0f, -36.0f,
                                -30.0f, -24.0f, -18.0f, -15.0f, -12.0f, -9.0f,
                                -7.5f, -6.0f})
            {
                const auto measured = measureFetHarmonics(
                    frequency, level, inputPosition);
                // The complex H1/H2 tail is appended, never inserted: the
                // campaign probe parses this line with a prefix-anchored
                // regular expression, so growing the right-hand end is safe and
                // reordering the left-hand end is not.
                std::printf("  %6.0f Hz i%.2f src %+6.1f dBFS: gr %8.4f dB "
                            "[%8.4f %8.4f] H1 %+10.5f H2 %+10.5f H2rel %+10.5f "
                            "H3rel %+10.5f H2re %+.9e H2im %+.9e "
                            "H1re %+.9e H1im %+.9e H3re %+.9e H3im %+.9e "
                            "H5re %+.9e H5im %+.9e H5rel %+10.5f\n",
                            frequency, static_cast<double>(inputPosition),
                            static_cast<double>(level),
                            measured.reductionDbMean, measured.reductionDbMin,
                            measured.reductionDbMax, measured.h1Dbfs,
                            measured.h2Dbfs, measured.h2RelativeDb,
                            measured.h3Dbfs - measured.h1Dbfs,
                            measured.h2Real, measured.h2Imag,
                            measured.h1Real, measured.h1Imag,
                            measured.h3Real, measured.h3Imag,
                            measured.h5Real, measured.h5Imag,
                            measured.h5Dbfs - measured.h1Dbfs);
            }
}

// Wave 9 doubt #4 (wave3f_validation.md section 8.4). The drive-axis fitted
// attack tau at -6 dBFS moved 3.2314 -> 3.6174 ms under Wave 8's colour-only
// change while the gated curve RMS moved 3e-04. Either the added 2f content
// perturbs the DEMODULATED envelope the estimator reads -- a measurement-side
// artefact of a diagnostic -- or the internal gain-reduction trajectory really
// moved, which would break Wave 8's isolation claim.
//
// This dumps the internal trajectory itself: `d.envelope` in dB, read straight
// off the mode state, one sample per block with blockSize 1, over the same
// window the estimator fits. Run it on two builds and diff. The whole point is
// that it does NOT go through the demodulator, so it cannot share its artefact.
void reportFetEnvelopeTrace()
{
    constexpr double sampleRate = 48000.0;
    constexpr double quietSeconds = 1.0;
    constexpr double traceSeconds = 0.060;
    constexpr double carrierHz = 1000.0;
    // The drive-axis row in question, with the campaign's controls: input knob
    // 0.8, attack 0.5, 4:1, a phase-continuous burst after a -72 dBFS carrier.
    for (float driveDbfs : {-6.0f, -18.0f, -30.0f})
    {
        MultiCompDSP dsp;
        prepareReferenceFet(dsp, sampleRate, 1, 0.8f, 0.625915527f, 0);
        dsp.setParameter(MultiCompDSP::Parameter::FetAttack, fetAttackPlain(0.5f));
        const float quietAmplitude = duskaudio::decibelsToGain(-72.0f);
        const float loudAmplitude = duskaudio::decibelsToGain(driveDbfs);
        const int loudFrom = static_cast<int>(std::lround(quietSeconds * sampleRate));
        const int totalSamples = loudFrom
            + static_cast<int>(std::lround(traceSeconds * sampleRate));
        float left = 0.0f, right = 0.0f, outLeft = 0.0f, outRight = 0.0f;
        // FNV-1a over the raw bit patterns, so a one-ULP move is a different
        // digest. Sampled values are printed alongside for human reading.
        std::uint64_t digest = 1469598103934665603ull;
        double outputPeak = 0.0;
        for (int n = 0; n < totalSamples; ++n)
        {
            const float value = (n < loudFrom ? quietAmplitude : loudAmplitude)
                * std::sin(2.0f * kPi * static_cast<float>(carrierHz)
                    * static_cast<float>(n) / static_cast<float>(sampleRate));
            left = right = value;
            const float* inputs[] = {&left, &right};
            float* outputs[] = {&outLeft, &outRight};
            dsp.processBlock(inputs, outputs, 2, 1);
            outputPeak = std::max(outputPeak,
                std::max(std::abs(static_cast<double>(outLeft)),
                         std::abs(static_cast<double>(outRight))));
            if (n < loudFrom) continue;
            const float envelopeDb
                = duskaudio::MultiCompDSPTestAccess::fetGainReductionDb(dsp, 0);
            std::uint32_t bits;
            std::memcpy(&bits, &envelopeDb, sizeof(bits));
            for (int byte = 0; byte < 4; ++byte)
            {
                digest ^= (bits >> (byte * 8)) & 0xffu;
                digest *= 1099511628211ull;
            }
            const int elapsed = n - loudFrom;
            for (double milliseconds : {0.5, 1.0, 2.0, 3.0, 5.0, 10.0, 20.0, 40.0})
                if (elapsed == static_cast<int>(std::lround(
                        milliseconds * sampleRate / 1000.0)))
                    std::printf("  ENVTRACE drive %+.0f dBFS t %6.2f ms "
                                "envelope %+.9f dB\n",
                                static_cast<double>(driveDbfs), milliseconds,
                                static_cast<double>(envelopeDb));
        }
        std::printf("  ENVTRACE drive %+.0f dBFS digest %016llx samples %d "
                    "output peak %.9f\n",
                    static_cast<double>(driveDbfs),
                    static_cast<unsigned long long>(digest),
                    static_cast<int>(std::lround(traceSeconds * sampleRate)),
                    outputPeak);
    }
}

void testFetBroadbandHarmonicSurface()
{
    // Six absolute anchors on the reference unit's own 1 kHz second harmonic,
    // one per region of `fetBroadbandK2`, rendered from the installed AU by
    // `probe_h2_surface.py` (the FET reference-comparison harness) and quoted
    // here as H2 relative to the fundamental, which is scalar-immune: a gain
    // error anywhere in the chain cancels out of the ratio, so this measures
    // the colour law and nothing else.
    //
    // Two of the six sit where NOTHING previously looked. The campaign's
    // sixteen-row harmonic grid reaches only eight distinct reduction depths,
    // four of them zero, so three of the old table's seven segments held no
    // measured point at all -- and the interior of the widest of them read
    // 5.14 dB high. `probe_h2_surface.py` is the VST3-level guard on the dense
    // axis; these are its in-process mirror at the depths that matter.
    struct Point
    {
        float inputPosition;
        float inputDbfs;
        double reductionDb;              // the fetBroadbandK2 argument
        double referenceH2RelativeDb;
        double previousErrorDb;          // what the pre-Wave-8 table read here
    };
    // referenceH2RelativeDb: the reference unit at Release .5, the Release measureFetHarmonics drives here, captured
    // 2026-11-03 (fet/fixture_truth/capture_release_half.py), replacing the Release .666 capture; previousErrorDb is
    // still what the pre-Wave-8 table read against that capture.
    // reductionDb: MC-2's own envelope coordinate, re-recorded 2026-12-23 for the circuit loop; a tripwire for model
    // changes, not a reference value.
    constexpr std::array<Point, 6> points{{
        {0.2f, -36.0f,  -0.009, -84.249036, -0.2590},
        {0.4f, -30.0f,   -0.0087, -65.372397, -1.3251},
        {0.8f, -36.0f,   8.9401, -70.061319, +3.1241},
        {0.6f, -24.0f,  12.7578, -64.049115, +5.1379},
        {0.8f, -24.0f,  18.8437, -55.723509, +3.7694},
        {0.8f, -12.0f,  28.6590, -44.246593, -0.4908}}};

    // Set by what it has to catch, not by taste. The table this replaced read
    // 5.14 dB high at the fourth point and 3.77 at the fifth; the campaign's
    // own harmonic gate is 1.0 dB. 0.35 dB is 14x under the worst defect, 2.9x
    // under the campaign gate, and 3.5x over the worst error this build
    // actually produces anywhere on the 39-row 1 kHz surface (0.262 dB).
    constexpr double kBoundDb = 0.35;
    double worstError = 0.0;
    for (const auto& point : points)
    {
        const auto measured = measureFetHarmonics(
            1000.0, point.inputDbfs, point.inputPosition);
        const double error = measured.h2RelativeDb - point.referenceH2RelativeDb;
        worstError = std::max(worstError, std::abs(error));
        // The reduction is checked too: these anchors are only meaningful at
        // the depth they were measured at, so a change that moved the detector
        // must fail here rather than silently re-point the assertion.
        std::printf("FET H2 surface: i%.1f %+.0f dBFS gr %.4f (expected %.3f) "
                    "reference %.6f measured %.6f error %+.6f dB "
                    "(previous table %+.4f)\n",
                    static_cast<double>(point.inputPosition),
                    static_cast<double>(point.inputDbfs),
                    measured.reductionDbMean, point.reductionDb,
                    point.referenceH2RelativeDb, measured.h2RelativeDb, error,
                    point.previousErrorDb);
        require(std::abs(measured.reductionDbMean - point.reductionDb) < 0.02,
                "vintage FET H2 anchors are evaluated at the reduction they were measured at");
    }
    std::printf("FET H2 surface: worst %+.6f dB over %zu anchors (bound %.2f)\n",
                worstError, points.size(), kBoundDb);
    require(worstError < kBoundDb,
            "vintage FET broadband H2 matches the measured reference across the reduction axis");
}

void testFetBroadbandOddHarmonicSurface()
{
    // Absolute anchors on the installed reference unit's 1 kHz third
    // harmonic, rendered by `probe_h2_surface.py` and quoted relative to each
    // row's own fundamental.  The ten rows span every region of the measured
    // reduction-dependent cubic law; all sit above the campaign's -92 dBc
    // harmonic floor.
    struct Point
    {
        float inputPosition;
        float inputDbfs;
        double reductionDb;              // the broadband cubic argument
        double referenceH3RelativeDb;
        double previousErrorDb;          // the constant -0.006 law
    };
    // reductionDb: MC-2's own envelope coordinate, re-recorded 2026-12-23 for the circuit loop; a tripwire for model
    // changes, not a reference value.
    constexpr std::array<Point, 10> points{{
        {0.2f, -18.0f, -0.0087, -83.185967, +2.4514},
        {0.8f, -48.0f, 0.3512, -78.547980, +1.5210},
        {0.4f, -24.0f, 3.1821, -72.965816, +0.9981},
        {0.4f, -18.0f, 7.8076, -68.541805, +0.3595},
        {1.0f, -36.0f, 10.0812, -67.305299, +0.4806},
        {0.8f, -30.0f, 13.9975, -66.683950, +1.9392},
        {0.8f, -24.0f, 18.9321, -67.067362, +3.7122},
        {0.8f, -18.0f, 23.8463, -67.007091, +5.1897},
        {0.8f, -12.0f, 28.7203, -66.239258, +6.1158},
        {0.8f,  -6.0f, 33.5207, -65.841835, +7.5232}}};

    // The fitted table predicts 0.090 dB worst over all 36 scoreable dense
    // rows. 0.25 dB leaves 0.16 dB for render/fit error, is 4x tighter than the
    // campaign harmonic gate, and is 30x below the defect this test guards.
    constexpr double kBoundDb = 0.25;
    double worstError = 0.0;
    for (const auto& point : points)
    {
        const auto measured = measureFetHarmonics(
            1000.0, point.inputDbfs, point.inputPosition,
            0, 48000.0, 13, 5.0, 3.0, 4.5, 0.66595459f);
        const double relativeDb = measured.h3Dbfs - measured.h1Dbfs;
        const double error = relativeDb - point.referenceH3RelativeDb;
        worstError = std::max(worstError, std::abs(error));
        std::printf("FET H3 surface: i%.1f %+.0f dBFS gr %.4f (expected %.4f) "
                    "reference %.6f measured %.6f error %+.6f dB "
                    "(constant cubic %+.4f)\n",
                    static_cast<double>(point.inputPosition),
                    static_cast<double>(point.inputDbfs),
                    measured.reductionDbMean, point.reductionDb,
                    point.referenceH3RelativeDb, relativeDb, error,
                    point.previousErrorDb);
        require(std::abs(measured.reductionDbMean - point.reductionDb) < 0.02,
                "vintage FET H3 anchors are evaluated at the reduction they were measured at");
    }
    std::printf("FET H3 surface: worst %+.6f dB over %zu anchors (bound %.2f)\n",
                worstError, points.size(), kBoundDb);
    require(worstError < kBoundDb,
            "vintage FET broadband H3 matches the measured reference across the reduction axis");
}

void testFetDenseShallowLowFrequencyH3()
{
    // Wave 25's long-window quarter-dB sweep resolved a shallow 100 Hz H3
    // discontinuity that the sparse anchor grid cannot see. Wave 31 corrected
    // the net transfer knee after the colour stage, so H3/H1 is deliberately
    // unchanged and this is the red gate for re-keying only the shallow T3
    // lookup coordinate. All 33 reference rows are above the -92 dBc floor;
    // phase is H3 normalised to the measured H1 phase in the retained reference WAVs.
    // Both reference arrays: the reference unit at Release .5, the Release measureFetHarmonics drives here, captured
    // 2026-11-03 (fet/fixture_truth/capture_release_half.py), replacing the Release .666 capture.
    constexpr std::array<double, 33> referenceH3RelativeDb{{
        -88.0463028572, -87.5465113715, -87.0471115877,
        -86.5461577007, -86.0433110354, -85.5402815042,
        -85.0468823430, -84.5480046069, -84.0470253614,
        -83.5459237560, -83.0461826736, -82.5456590745,
        -82.0496637730, -81.5496919939, -81.0502678466,
        -80.5517518009, -79.9892275796, -79.2021499445,
        -78.2039346546, -77.0403528742, -75.7885449485,
        -74.5560675313, -73.4163988952, -72.3235140018,
        -71.3095311303, -70.3703596509, -69.4952187428,
        -68.7179931372, -67.9550337400, -67.2728424810,
        -66.5850591278, -65.9701460905, -65.3891995505,
    }};
    constexpr std::array<double, 33> referenceH3PhaseDegrees{{
        164.597113269, 164.596505616, 164.608624879,
        164.594021048, 164.604135499, 164.609210697,
        164.601729568, 164.596858379, 164.588771446,
        164.587734136, 164.595788247, 164.593593454,
        164.583005686, 164.591597766, 164.578777601,
        163.405184818, 156.623427828, 147.089941418,
        138.167826083, 129.889434419, 122.996523854,
        117.586674851, 113.114319225, 109.637842206,
        106.760421313, 104.466285171, 102.644841801,
        101.041509081, 99.606467313, 98.538733472,
        97.569135078, 96.690022680, 95.901441432,
    }};
    // Wave 31 disabled-cell controls. The complex H3 correction must not move
    // the detector coordinate, fundamental, H2, or H5 while closing H3.
    // Re-recorded 2026-10-17 with the owner's approval from the FET loop that
    // landed 2026-10-07..16 (dark-release limit, slow state in double, land10,
    // sub-knee static law): those changes moved these controls by up to 0.13 dB
    // GR, 0.03 dB H1, 5.5 dB H2 and 56.7 dB H5 (the old odd-order surrogates
    // left the arm). The reference fixtures and every bound are unchanged.
    // H2 and H5 re-recorded 2026-10-18 with the owner's approval for the 4:1
    // release depth term and the constants recalibrated with it: H2 moved up to
    // 0.40 dB, H5 up to 1.25 dB above -120 dBc (up to 2.6 dB on the floor rows,
    // which the floor rule below covers); GR and H1 stayed within 0.0003 dB and
    // keep their 2026-10-17 values.
    // GR, H2 and H5 re-recorded 2026-12-23 for the circuit loop, which starts
    // to reduce later and more sharply (GR up to 0.81 dB less at the knee).
    // The H1 captures and every bound are unchanged.
    // H2 re-recorded 2026-12-24 for the output stage fitted anew (up to 0.092 dB,
    // at rest and at the knee). It halves this grid's worst H3 error, 0.232 to
    // 0.114 dB; GR, H1 and H5 stayed within bound and keep their values.
    constexpr std::array<double, 33> baselineRawReductionDb{{
        -0.008682, -0.008682, -0.008682, -0.008682,
        -0.008682, -0.008682, -0.008682, -0.008682,
        -0.008682, -0.008682, -0.008682, -0.008682,
        -0.008682, -0.008682, -0.008682, -0.003878,
        0.041295, 0.117766, 0.214542, 0.325782,
        0.448018, 0.579053, 0.717157, 0.861277,
        1.010518, 1.164188, 1.321651, 1.482728,
        1.646808, 1.813614, 1.982999, 2.154725,
        2.328520,
    }};
    // H1 targets from -10.25 through -6 dB drive are matched UADx 1176
    // captures at 100 Hz and Release .5. Earlier rows keep the original snapshots.
    constexpr std::array<double, 33> expectedH1Dbfs{{
        -22.496537658, -22.246673574, -21.996804345, -21.746943677,
        -21.497090638, -21.247246594, -20.997416812, -20.747591069,
        -20.497775771, -20.247971719, -19.998178429, -19.748401800,
        -19.498637910, -19.248887899, -19.006292297, -18.754731659,
        -18.553006854, -18.384549566, -18.230322261, -18.092610370,
        -17.965985475, -17.848114217, -17.736749865, -17.631406762,
        -17.531236754, -17.435690886, -17.344406617, -17.255345222,
        -17.169700605, -17.087013128, -16.999570336, -16.921788272,
        -16.846196166,
    }};
    constexpr std::array<double, 33> baselineH2RelativeDb{{
        -68.389622241, -68.139625099, -67.890176805, -67.640436507,
        -67.390801552, -67.141174638, -66.891353891, -66.641894170,
        -66.392195712, -66.142595257, -65.893173405, -65.643580552,
        -65.394046101, -65.144621363, -64.895123061, -64.661501763,
        -64.556871248, -64.537397516, -64.534311031, -64.472437533,
        -64.384329855, -64.258430816, -64.028252341, -63.737637718,
        -63.392081044, -63.015007002, -62.586475178, -62.138687483,
        -61.685830109, -61.236360580, -60.788630078, -60.331003254,
        -59.880951640,
    }};
    // 127-tap wide audio oversampler: H5 here sits at -107..-66 dBc, at the float
    // and alias floor, so the control moved by up to 0.128 dB at the quietest
    // rows (-107.640 -> -107.512) and 0.006 dB where H5 is above -80 dBc.
    // Re-recorded from that build; the other three controls stayed within bound.
    // Re-recorded again without FMA contraction (-ffp-contract=off, every MC-2
    // target; the rows now run -156..-72 dBc): the rows at -140 dBc and below
    // moved by up to 0.227 dB, those from -140 to -100 dBc by up to 0.034 dB,
    // those above -100 dBc by at most 0.0004 dB; GR, H1 and H2 within 2.2e-5 dB.
    // The low-band ripple now corrects H5 too. Refresh only the 14 affected
    // controls where a separate long-window render confirmed lower H5 error.
    constexpr std::array<double, 33> baselineH5RelativeDb{{
        -148.942552739, -149.778603305, -150.532475449, -149.603758329,
        -148.789246030, -150.995325885, -147.003654841, -148.964886249,
        -148.846078779, -149.432814342, -150.131727605, -149.526449856,
        -152.410706978, -149.411194318, -150.117321747, -123.510595688,
        -103.618341632, -95.718002465, -90.914231556, -87.516114463,
        -84.917401172, -82.824806536, -81.082820182, -79.597245207,
        -78.306270670, -77.163867533, -76.142406005, -75.223867926,
        -74.385741879, -73.617476486, -72.910382356, -72.255448159,
        -71.643657480,
    }};
    constexpr float inputPosition = 0.8f;
    constexpr float inputGainDb = 38.603869f;
    constexpr double worstErrorBoundDb = 0.75;
    constexpr double adjacentErrorStepBoundDb = 0.20;
    constexpr double phaseErrorBoundDegrees = 3.0;
    constexpr double neighbourMovementBoundDb = 0.02;
    // H5 near the float floor depends on the libm build: the same source and
    // flags read up to 0.06 dB apart at -150 dBc between macOS and glibc
    // (Linux x86-64 and arm64), while every row above -140 dBc agreed within
    // 0.008 dB. -120 dBc sits a margin above that measured -140 boundary: a
    // baseline row at or below it must stay at or below it, and every row
    // above it keeps the 0.02 dB bound.
    constexpr double h5FloorRelativeDb = -120.0;
    double worstError = 0.0;
    double worstAdjacentErrorStep = 0.0;
    double worstPhaseErrorDegrees = 0.0;
    double worstReductionMovementDb = 0.0;
    double worstH1MovementDb = 0.0;
    double worstH2MovementDb = 0.0;
    double worstH5MovementDb = 0.0;
    int h5RowsOffFloor = 0;
    double previousError = 0.0;
    for (size_t index = 0; index < referenceH3RelativeDb.size(); ++index)
    {
        const double driveDb = -14.0 + 0.25 * static_cast<double>(index);
        const auto measured = measureFetHarmonics(
            100.0, static_cast<float>(driveDb - inputGainDb),
            inputPosition, 0, 48000.0, 13, 12.0, 9.0, 10.5);
        const double relativeDb = measured.h3Dbfs - measured.h1Dbfs;
        const double error = relativeDb - referenceH3RelativeDb[index];
        const double relativePhaseDegrees = std::remainder(
            (std::atan2(measured.h3Imag, measured.h3Real)
                - 3.0 * std::atan2(measured.h1Imag, measured.h1Real))
                * 180.0 / static_cast<double>(kPi),
            360.0);
        const double phaseErrorDegrees = std::remainder(
            relativePhaseDegrees - referenceH3PhaseDegrees[index], 360.0);
        worstError = std::max(worstError, std::abs(error));
        worstPhaseErrorDegrees = std::max(
            worstPhaseErrorDegrees, std::abs(phaseErrorDegrees));
        worstReductionMovementDb = std::max(worstReductionMovementDb,
            std::abs(measured.reductionDbMean
                - baselineRawReductionDb[index]));
        worstH1MovementDb = std::max(worstH1MovementDb,
            std::abs(measured.h1Dbfs - expectedH1Dbfs[index]));
        worstH2MovementDb = std::max(worstH2MovementDb,
            std::abs(measured.h2RelativeDb
                - baselineH2RelativeDb[index]));
        const double h5RelativeDb = measured.h5Dbfs - measured.h1Dbfs;
        if (baselineH5RelativeDb[index] > h5FloorRelativeDb)
            worstH5MovementDb = std::max(worstH5MovementDb,
                std::abs(h5RelativeDb - baselineH5RelativeDb[index]));
        else if (!(h5RelativeDb <= h5FloorRelativeDb))
            ++h5RowsOffFloor;
        if (index > 0)
            worstAdjacentErrorStep = std::max(
                worstAdjacentErrorStep, std::abs(error - previousError));
        previousError = error;
        std::printf("FET dense shallow H3: drive %+.2f raw GR %.6f "
                    "reference %.6f measured %.6f error %+.6f dB "
                    "phase ref %.3f measured %.3f error %+.3f deg "
                    "H1dB %.9f H2rel %.9f H5rel %.9f\n",
                    driveDb, measured.reductionDbMean,
                    referenceH3RelativeDb[index], relativeDb, error,
                    referenceH3PhaseDegrees[index], relativePhaseDegrees,
                    phaseErrorDegrees,
                    measured.h1Dbfs, measured.h2RelativeDb,
                    measured.h5Dbfs - measured.h1Dbfs);
    }
    std::printf("FET dense shallow H3: worst error %.6f dB (bound %.2f), "
                "worst adjacent error step %.6f dB (bound %.2f)\n",
                worstError, worstErrorBoundDb,
                worstAdjacentErrorStep, adjacentErrorStepBoundDb);
    std::printf("FET dense shallow H3: worst phase error %.6f degrees "
                "(bound %.1f)\n",
                worstPhaseErrorDegrees, phaseErrorBoundDegrees);
    std::printf("FET dense shallow H3 neighbours: GR %.9f H1 %.9f H2 %.9f "
                "H5 %.9f dB movement (bound %.2f; H5 above %.0f dBc), "
                "H5 floor rows off the floor %d\n",
                worstReductionMovementDb, worstH1MovementDb,
                worstH2MovementDb, worstH5MovementDb,
                neighbourMovementBoundDb, h5FloorRelativeDb, h5RowsOffFloor);
    requireParity(worstError < worstErrorBoundDb
                      && worstAdjacentErrorStep < adjacentErrorStepBoundDb
                      && worstPhaseErrorDegrees < phaseErrorBoundDegrees,
                  "vintage FET dense shallow H3 follows the continuous reference knee surface");
    require(worstReductionMovementDb < neighbourMovementBoundDb
                && worstH1MovementDb < neighbourMovementBoundDb
                && worstH2MovementDb < neighbourMovementBoundDb
                && worstH5MovementDb < neighbourMovementBoundDb
                && h5RowsOffFloor == 0,
            "vintage FET dense shallow H3 leaves GR, H1, H2 and H5 of the disabled-cell controls unchanged");
}

void testFetDenseBroadbandComplexH3()
{
    // Wave 27's matched-reduction experiment exposed a hole between the sparse
    // broadband-K3 anchors: at the campaign's standard Input 0.8 setting the
    // reference H3 vector rotates by more than 120 degrees as drive increases,
    // while the reduction-only cubic remains near 135 degrees. These are
    // same-stimulus reference rows, so unlike the diagnostic matched-GR pairs they
    // are an absolute parity surface. Nine 6 dB-spaced calibration rows are the
    // fit candidates. The interleaved original campaign rows are held out.
    struct Point
    {
        double driveDb;
        double referenceH3RelativeDb;
        double referenceH3PhaseDegrees;
        bool longWindow;
    };
    constexpr std::array<Point, 17> points48{{
        {-10.000000, -80.093341978695, 177.687066107719, true},
        { -9.396131, -78.547979854381, 171.226193686187, false},
        { -6.000000, -75.275138780963, 161.662663170743, true},
        {  0.000000, -71.341723628416, 148.874140373035, true},
        {  2.603869, -67.758380420931, 134.327004564712, false},
        {  6.000000, -69.398865553427, 143.746264604366, true},
        {  8.603869, -66.683950146981, 129.606510806320, false},
        { 12.000000, -69.994428200374, 133.836171775278, true},
        { 14.603869, -67.067362001200, 114.802823644219, false},
        { 18.000000, -71.693122390628, 105.360058420843, true},
        { 20.603869, -67.007091083965,  97.413860751674, false},
        { 24.000000, -71.022650547630, 104.135549319130, true},
        { 26.603869, -66.239258321331, 103.756598802683, false},
        { 29.603869, -66.280253217482,  90.457415082858, false},
        { 30.000000, -70.799346975874,  82.234725653060, true},
        { 32.603869, -65.841834939054,  78.825484571464, false},
        { 34.000000, -68.728361536357,  52.833790119970, true},
    }};
    constexpr std::array<Point, 13> points96{{
        {-10.000000, -80.097042453048, 177.696342306673, true},
        { -6.000000, -75.455011881557, 161.038265236934, true},
        {  0.000000, -71.628434186257, 147.756265096633, true},
        {  2.603869, -68.081229874941, 131.316680755374, false},
        {  6.000000, -69.742686119066, 141.522779246719, true},
        { 12.000000, -70.306788585484, 130.972063972273, true},
        { 14.603869, -67.231070894836, 111.064005040855, false},
        { 18.000000, -71.753961126338, 100.247994488755, true},
        { 24.000000, -71.046582933575,  98.881462478703, true},
        { 26.603869, -66.344200218942,  99.526868957747, false},
        { 30.000000, -70.507458664241,  77.826050538591, true},
        { 32.603869, -65.687203176704,  74.615490903841, false},
        { 34.000000, -68.244547763047,  50.193464717676, true},
    }};
    struct Neighbour
    {
        double reductionDb;
        double h1Dbfs;
        double h2RelativeDb;
        double h5RelativeDb;
    };
    // Model snapshots updated after the 2026-09-11 deep FET release change.
    // Native H3/H5 fixtures and every bound below remain unchanged. These
    // values guard future unintended movement of the neighbouring components;
    // they are not native parity oracles. See the programme-release report.
    // Re-recorded 2026-09-17 for the 127-tap wide audio oversampler: its -90 dB
    // stopband (classic -23 dB at the edge) changes what folds onto the quiet
    // H5 rows; H5 moved up to 0.032 dB (96 kHz, -72.962 -> -72.931), GR/H1/H2
    // stayed within 0.006 dB. The native fixtures and bounds are untouched.
    // Re-recorded 2026-10-17 with the owner's approval from the FET loop that
    // landed 2026-10-07..16: GR moved up to 0.06 dB, H1 0.08, H2 4.4, H5 15.4.
    // The reference fixtures and bounds are untouched.
    // H2 and H5 re-recorded 2026-10-18 with the owner's approval for the 4:1
    // release depth term and the constants recalibrated with it: H2 moved up to
    // 0.069 dB, H5 up to 1.39 dB; GR and H1 stayed within 0.0023 dB and keep
    // their 2026-10-17 values.
    // neighbours96 re-recorded 2026-10-20 with the owner's ruling that FET runs
    // a fixed ~96 kHz internal rate on 88.2/96 kHz hosts (CPU parity): GR moved
    // up to 0.006 dB, H1 0.008, H2 0.104 (drive 0), H5 0.189 (drive +30);
    // neighbours48 unchanged.
    // H5 re-recorded 2026-10-20 with the owner's ruling for the FET charge
    // solver's first Newton step spanning the bracket (CPU parity): the
    // quietest rows moved most (-10 dB drive, H5 near -113 dBc: 0.077 dB at
    // 48 kHz, 0.035 dB at 96 kHz), the others up to 0.007 dB; GR, H1 and H2
    // stayed within 0.0015 dB and keep their values.
    // As on the shallow grid, only the moved H2/H5 controls were refreshed
    // for the low-band H4 and knee release correction at both rates.
    // The first three H1 targets use matched knee captures.
    // Only the H5 snapshots moved by the broadband fifth correction were
    // refreshed, after verifying lower complex error against the H5 captures.
    // As on the shallow grid, the even-harmonic update moves only H2
    // controls verified closer to independent renders at the same rate.
    // Re-recorded 2026-12-23 for the circuit loop (GR up to 0.81 dB, at the
    // knee; H1 0.16, H2 0.60, H5 7.6); the captured H1 rows and bounds stay.
    // H2 and H5 re-recorded 2026-12-24 for the output stage fitted anew: H2
    // moved up to 0.100 dB, H5 up to 0.076. The worst H3 error went from 0.214
    // to 0.167 dB and from 4.3 to 3.8 degrees; GR and H1 keep their values.
    constexpr std::array<Neighbour, 17> neighbours48{{
        {0.042522, -18.555539628, -64.561858955, -123.431453285},
        {0.351215, -18.269670871, -64.643610384, -102.008208441},
        {2.334230, -16.848399243, -65.883033962, -91.660524865},
        {6.885018, -15.405888037, -70.135631020, -83.102209895},
        {9.058408, -14.981500467, -65.313347247, -77.146577386},
        {11.796612, -14.333006413, -65.846815559, -80.085702084},
        {13.997508, -13.939744286, -60.157151572, -75.626950991},
        {16.760558, -13.321337450, -58.327360277, -79.031982414},
        {18.932062, -12.904781204, -54.799473513, -74.598274051},
        {21.707848, -12.310961004, -52.456996935, -78.184213276},
        {23.846261, -11.873744530, -48.974591280, -73.762939094},
        {26.622024, -11.307365379, -45.901318625, -77.570387635},
        {28.720258, -10.854175665, -43.937946583, -73.222638811},
        {31.132489, -10.341659600, -43.401133917, -72.976944397},
        {31.476476, -10.302330576, -43.693924652, -77.091935593},
        {33.520713, -9.830146967, -42.316128905, -72.669698719},
        {34.658608, -9.630627409, -42.219449770, -76.740911912},
    }};
    // The first 2 H1 targets use matched UADx 1176 knee captures.
    constexpr std::array<Neighbour, 13> neighbours96{{
        {0.041513, -18.551410813, -64.558009154, -124.353009637},
        {2.329620, -16.829566769, -65.793841019, -91.587224282},
        {6.888286, -15.409392091, -69.952849521, -83.355231130},
        {9.055505, -14.978794786, -65.274627951, -77.123674911},
        {11.801997, -14.338596891, -66.065404359, -80.304053569},
        {16.763099, -13.324073634, -58.473716721, -79.147470023},
        {18.927653, -12.900540453, -54.928848536, -74.609291505},
        {21.708077, -12.311363852, -52.544740171, -78.232931372},
        {26.620226, -11.305690661, -45.946860996, -77.561552834},
        {28.721336, -10.855468408, -43.991213507, -73.395609415},
        {31.472936, -10.298812476, -43.729050836, -77.054569609},
        {33.523965, -9.833738026, -42.365898449, -72.904265284},
        {34.654076, -9.625991161, -42.249633935, -76.701600693},
    }};
    constexpr float inputPosition = 0.8f;
    constexpr double inputGainDb = 38.603869;
    constexpr double magnitudeBoundDb = 0.25;
    constexpr double phaseBoundDegrees = 3.0;
    constexpr double adjacentErrorStepBoundDb = 0.20;
    double worstMagnitudeErrorDb = 0.0;
    double worstPhaseErrorDegrees = 0.0;
    double worstAdjacentErrorStepDb = 0.0;
    double worstReductionMovementDb = 0.0;
    double worstH1MovementDb = 0.0;
    double worstH2MovementDb = 0.0;
    double worstH5MovementDb = 0.0;

    const auto measureRate = [&](double sampleRate, const auto& points,
                                 const auto& neighbours) {
        double previousError = 0.0;
        for (size_t index = 0; index < points.size(); ++index)
        {
            const auto& point = points[index];
            const auto measured = measureFetHarmonics(
                1000.0, static_cast<float>(point.driveDb - inputGainDb),
                inputPosition, 0, sampleRate, 13,
                point.longWindow ? 12.0 : 5.0,
                point.longWindow ? 9.0 : 3.0,
                point.longWindow ? 10.5 : 4.5,
                point.longWindow ? 0.5f : 0.66595459f);
            const double relativeDb = measured.h3Dbfs - measured.h1Dbfs;
            const double magnitudeErrorDb
                = relativeDb - point.referenceH3RelativeDb;
            const double relativePhaseDegrees = std::remainder(
                (std::atan2(measured.h3Imag, measured.h3Real)
                    - 3.0 * std::atan2(measured.h1Imag, measured.h1Real))
                    * 180.0 / static_cast<double>(kPi),
                360.0);
            const double phaseErrorDegrees = std::remainder(
                relativePhaseDegrees - point.referenceH3PhaseDegrees, 360.0);
            worstMagnitudeErrorDb = std::max(
                worstMagnitudeErrorDb, std::abs(magnitudeErrorDb));
            worstPhaseErrorDegrees = std::max(
                worstPhaseErrorDegrees, std::abs(phaseErrorDegrees));
            worstReductionMovementDb = std::max(worstReductionMovementDb,
                std::abs(measured.reductionDbMean
                    - neighbours[index].reductionDb));
            worstH1MovementDb = std::max(worstH1MovementDb,
                std::abs(measured.h1Dbfs - neighbours[index].h1Dbfs));
            worstH2MovementDb = std::max(worstH2MovementDb,
                std::abs(measured.h2RelativeDb
                    - neighbours[index].h2RelativeDb));
            worstH5MovementDb = std::max(worstH5MovementDb,
                std::abs(measured.h5Dbfs - measured.h1Dbfs
                    - neighbours[index].h5RelativeDb));
            if (index > 0)
                worstAdjacentErrorStepDb = std::max(
                    worstAdjacentErrorStepDb,
                    std::abs(magnitudeErrorDb - previousError));
            previousError = magnitudeErrorDb;
            std::printf("FET dense broadband complex H3: %.0f kHz drive "
                        "%+.6f raw GR %.6f reference %.6f measured %.6f "
                        "error %+.6f dB phase ref %.3f measured %.3f "
                        "error %+.3f deg H1 %.9f H2rel %.9f H5rel %.9f %s\n",
                        sampleRate / 1000.0, point.driveDb,
                        measured.reductionDbMean,
                        point.referenceH3RelativeDb, relativeDb,
                        magnitudeErrorDb, point.referenceH3PhaseDegrees,
                        relativePhaseDegrees, phaseErrorDegrees,
                        measured.h1Dbfs, measured.h2RelativeDb,
                        measured.h5Dbfs - measured.h1Dbfs,
                        point.longWindow ? "fit" : "heldout");
        }
    };
    measureRate(48000.0, points48, neighbours48);
    measureRate(96000.0, points96, neighbours96);
    std::printf("FET dense broadband complex H3 summary: magnitude %.6f dB "
                "(bound %.2f), phase %.6f degrees (bound %.1f), adjacent "
                "error step %.6f dB (bound %.2f)\n",
                worstMagnitudeErrorDb, magnitudeBoundDb,
                worstPhaseErrorDegrees, phaseBoundDegrees,
                worstAdjacentErrorStepDb, adjacentErrorStepBoundDb);
    std::printf("FET dense broadband complex H3 neighbours: GR %.9f H1 "
                "%.9f H2 %.9f H5 %.9f dB movement (bound 0.02)\n",
                worstReductionMovementDb, worstH1MovementDb,
                worstH2MovementDb, worstH5MovementDb);
    require(worstReductionMovementDb < 0.02
                && worstH1MovementDb < 0.02
                && worstH2MovementDb < 0.02
                && worstH5MovementDb < 0.02,
            "vintage FET broadband complex H3 preserves GR, H1, H2, and H5");
    requireParity(worstMagnitudeErrorDb < magnitudeBoundDb
                && worstPhaseErrorDegrees < phaseBoundDegrees
                && worstAdjacentErrorStepDb < adjacentErrorStepBoundDb,
            "vintage FET dense broadband complex H3 follows the reference drive and rate surface");
}

void testFetDenseBroadbandComplexH5()
{
    // Wave 27 proved that the high-passed T5 source is complex-linear, but its
    // proposed reduction-only scale compared two different Release controls:
    // the matched-reduction probe used 0.5 while the original campaign used
    // 0.66595459. The apparent contradiction was therefore a missing control
    // coordinate. These rows close that measurement hole with same-stimulus
    // reference vectors. The Release-0.5 rows are the retained 6 dB-spaced rate
    // calibration captures; the Release-0.66595459 rows are the independently
    // captured original 96 kHz campaign grid.
    struct Point
    {
        double sampleRate;
        float inputPosition;
        float inputDbfs;
        float releasePosition;
        double referenceH5RelativeDb;
        double referenceH5PhaseDegrees;
        bool calibration;
    };
    constexpr std::array<Point, 31> points{{
        {48000.0, 0.8f, -44.603869f, 0.5f, -91.533179234405, 105.900970272912, true},
        {48000.0, 0.8f, -38.603869f, 0.5f, -83.083794562062, 105.048867429580, true},
        {48000.0, 0.8f, -32.603869f, 0.5f, -80.057145956160, 107.618090045645, true},
        {48000.0, 0.8f, -26.603869f, 0.5f, -79.035871730328, 107.440746891236, true},
        {48000.0, 0.8f, -20.603869f, 0.5f, -78.192600105118, 107.268602058487, true},
        {48000.0, 0.8f, -14.603869f, 0.5f, -77.563532531602, 107.098390087017, true},
        {48000.0, 0.8f,  -8.603869f, 0.5f, -77.110371461677, 107.129903567437, true},
        {48000.0, 0.8f,  -4.603869f, 0.5f, -76.743252387396, 108.593988909372, true},
        {96000.0, 0.8f, -44.603869f, 0.5f, -91.449657516767,  96.097304738500, true},
        {96000.0, 0.8f, -38.603869f, 0.5f, -83.351695647491,  96.931650857938, true},
        {96000.0, 0.8f, -32.603869f, 0.5f, -80.220609495544,  97.853510967479, true},
        {96000.0, 0.8f, -26.603869f, 0.5f, -79.133402786188,  97.952804569443, true},
        {96000.0, 0.8f, -20.603869f, 0.5f, -78.215989155770,  97.758513230822, true},
        {96000.0, 0.8f, -14.603869f, 0.5f, -77.528149737899,  97.624203875896, true},
        {96000.0, 0.8f,  -8.603869f, 0.5f, -77.004561671439,  98.289469095491, true},
        {96000.0, 0.8f,  -4.603869f, 0.5f, -76.675624919709,  99.072196558121, true},
        {48000.0, 0.8f, -36.000000f, 0.66595459f, -77.202512804068, 106.812037993755, false},
        {48000.0, 0.8f, -30.000000f, 0.66595459f, -75.647217239294, 106.560727086506, false},
        {48000.0, 0.8f, -24.000000f, 0.66595459f, -74.626974737862, 106.477570022950, false},
        {48000.0, 0.2f, -12.000000f, 0.66595459f, -86.169521078737, 104.904138993336, false},
        {48000.0, 0.8f, -18.000000f, 0.66595459f, -73.785900563641, 106.480020496798, false},
        {48000.0, 0.8f, -12.000000f, 0.66595459f, -73.267311371359, 106.277905357769, false},
        {48000.0, 0.2f,  -6.000000f, 0.66595459f, -78.820903125102, 107.020699420289, false},
        {48000.0, 0.8f,  -9.000000f, 0.66595459f, -73.005278739567, 106.479510610175, false},
        {48000.0, 0.8f,  -6.000000f, 0.66595459f, -72.684399572396, 106.768369965984, false},
        {96000.0, 0.8f, -36.000000f, 0.66595459f, -77.186414195630, 97.604616779722, false},
        {96000.0, 0.8f, -24.000000f, 0.66595459f, -74.650335303332, 98.651857220974, false},
        {96000.0, 0.2f, -12.000000f, 0.66595459f, -86.410298909599, 97.167861054148, false},
        {96000.0, 0.8f, -12.000000f, 0.66595459f, -73.447941957507, 98.436663459609, false},
        {96000.0, 0.2f,  -6.000000f, 0.66595459f, -78.886313234298, 97.779477772866, false},
        {96000.0, 0.8f,  -6.000000f, 0.66595459f, -72.935442093146, 98.986422851229, false},
    }};
    constexpr double magnitudeBoundDb = 0.25;
    constexpr double phaseBoundDegrees = 3.0;
    double worstMagnitudeErrorDb = 0.0;
    double worstPhaseErrorDegrees = 0.0;
    for (const auto& point : points)
    {
        const auto measured = measureFetHarmonics(
            1000.0, point.inputDbfs, point.inputPosition, 0,
            point.sampleRate, 13,
            point.calibration ? 12.0 : 5.0,
            point.calibration ? 9.0 : 3.0,
            point.calibration ? 10.5 : 4.5,
            point.releasePosition);
        const double relativeDb = measured.h5Dbfs - measured.h1Dbfs;
        const double magnitudeErrorDb
            = relativeDb - point.referenceH5RelativeDb;
        const double relativePhaseDegrees = std::remainder(
            (std::atan2(measured.h5Imag, measured.h5Real)
                - 5.0 * std::atan2(measured.h1Imag, measured.h1Real))
                * 180.0 / static_cast<double>(kPi),
            360.0);
        const double relativeMagnitude = std::hypot(
            measured.h5Real, measured.h5Imag)
            / std::max(std::hypot(measured.h1Real, measured.h1Imag), 1.0e-30);
        const double relativeReal = relativeMagnitude * std::cos(
            relativePhaseDegrees * static_cast<double>(kPi) / 180.0);
        const double relativeImag = relativeMagnitude * std::sin(
            relativePhaseDegrees * static_cast<double>(kPi) / 180.0);
        const double phaseErrorDegrees = std::remainder(
            relativePhaseDegrees - point.referenceH5PhaseDegrees, 360.0);
        worstMagnitudeErrorDb = std::max(
            worstMagnitudeErrorDb, std::abs(magnitudeErrorDb));
        worstPhaseErrorDegrees = std::max(
            worstPhaseErrorDegrees, std::abs(phaseErrorDegrees));
        std::printf("FET dense broadband complex H5: %.0f kHz i%.1f src "
                    "%+.6f Release %.9f raw GR %.6f reference %.6f "
                    "measured %.6f error %+.6f dB phase ref %.3f "
                    "measured %.6f error %+.6f deg H5re %+.12e "
                    "H5im %+.12e %s\n",
                    point.sampleRate / 1000.0,
                    static_cast<double>(point.inputPosition),
                    static_cast<double>(point.inputDbfs),
                    static_cast<double>(point.releasePosition),
                    measured.reductionDbMean,
                    point.referenceH5RelativeDb, relativeDb,
                    magnitudeErrorDb, point.referenceH5PhaseDegrees,
                    relativePhaseDegrees, phaseErrorDegrees,
                    relativeReal, relativeImag,
                    point.calibration ? "calibration" : "campaign");
    }
    std::printf("FET dense broadband complex H5 summary: magnitude %.6f dB "
                "(bound %.2f), phase %.6f degrees (bound %.1f)\n",
                worstMagnitudeErrorDb, magnitudeBoundDb,
                worstPhaseErrorDegrees, phaseBoundDegrees);
    require(worstMagnitudeErrorDb < magnitudeBoundDb
                && worstPhaseErrorDegrees < phaseBoundDegrees,
            "vintage FET dense broadband complex H5 follows the reference drive, Release, and rate surface");
}

void testFetLowFrequencyOddHarmonicSurface()
{
    // Absolute H3 anchors from the installed reference unit. The 100 Hz set
    // spans the complete low-frequency T3 law; the 1 kHz set is the opposite
    // failure-mode guard, because this nominally low-frequency path remains
    // large enough there that an unconstrained 100 Hz fit would undo Wave 12.
    struct Point
    {
        double frequencyHz;
        float inputPosition;
        float inputDbfs;
        double reductionDb;
        double referenceH3RelativeDb;
        double previousErrorDb;          // the constant -0.0058 T3 term
    };
    // referenceH3RelativeDb, 100 Hz rows: the reference unit at Release .5, the Release this test drives them at,
    // captured 2026-11-03 (fet/fixture_truth/capture_release_half.py), replacing the Release .666 capture;
    // previousErrorDb is still what the constant term read against that capture. The 1 kHz guard rows drive Release
    // .66595459 and keep their capture at that Release.
    // reductionDb: MC-2's own envelope coordinate, re-recorded 2026-12-23 for the circuit loop; a tripwire for model
    // changes, not a reference value.
    constexpr std::array<Point, 18> points{{
        {100.0, 0.3f, -30.0f, -0.0087, -92.202142, +0.5559},
        {100.0, 0.7f, -46.0f, -0.0087, -84.454143, +0.7112},
        {100.0, 0.6f, -42.0f, -0.0087, -81.587764, +4.9007},
        {100.0, 0.3f, -24.0f, 0.0201, -80.190916, +5.5109},
        {100.0, 0.9f, -48.0f, 0.8607, -72.072476, -0.2529},
        {100.0, 0.2f, -12.0f, 2.4188, -64.915361, -1.4289},
        {100.0, 0.8f, -36.0f, 8.9390, -55.093522, +0.0783},
        {100.0, 0.8f, -30.0f, 13.8877, -53.295327, +2.3465},
        {100.0, 0.8f, -18.0f, 23.7569, -51.454582, +0.6235},
        {100.0, 0.9f,  -7.5f, 33.1971, -50.405527, -0.4754},
        {100.0, 1.0f,  -6.0f, 34.4361, -50.382845, -0.5075},
        {1000.0, 0.4f, -30.0f, -0.0087, -81.411229, -0.0501},
        {1000.0, 0.6f, -36.0f, 3.3047, -72.802041, -0.0073},
        {1000.0, 0.8f, -36.0f, 9.0584, -67.758380, -0.0895},
        {1000.0, 0.8f, -30.0f, 13.9975, -66.683950, +0.0055},
        {1000.0, 0.4f,  -9.0f, 15.1961, -66.685792, -0.0476},
        {1000.0, 0.8f, -24.0f, 18.9321, -67.067362, +0.0040},
        {1000.0, 0.8f, -12.0f, 28.7203, -66.239258, -0.0394}}};

    constexpr double kLowFrequencyBoundDb = 0.75;
    constexpr double kBroadbandGuardDb = 0.98;
    double lowFrequencyWorst = 0.0;
    double broadbandWorst = 0.0;
    for (const auto& point : points)
    {
        const auto measured = measureFetHarmonics(
            point.frequencyHz, point.inputDbfs, point.inputPosition,
            0, 48000.0, 13, 5.0, 3.0, 4.5,
            point.frequencyHz == 1000.0 ? 0.66595459f : 0.5f);
        const double relativeDb = measured.h3Dbfs - measured.h1Dbfs;
        const double error = relativeDb - point.referenceH3RelativeDb;
        if (point.frequencyHz == 100.0)
            lowFrequencyWorst = std::max(lowFrequencyWorst, std::abs(error));
        else
            broadbandWorst = std::max(broadbandWorst, std::abs(error));
        std::printf("FET low T3: %.0f Hz i%.1f %+.1f dBFS gr %.4f "
                    "(expected %.4f) reference %.6f measured %.6f "
                    "error %+.6f dB (constant T3 %+.4f)\n",
                    point.frequencyHz,
                    static_cast<double>(point.inputPosition),
                    static_cast<double>(point.inputDbfs),
                    measured.reductionDbMean, point.reductionDb,
                    point.referenceH3RelativeDb, relativeDb, error,
                    point.previousErrorDb);
        require(std::abs(measured.reductionDbMean - point.reductionDb) < 0.02,
                "vintage FET low-T3 anchors are evaluated at the reduction they were measured at");
    }
    std::printf("FET low T3: 100 Hz worst %.6f dB (bound %.2f), "
                "1 kHz guard worst %.6f dB (bound %.2f)\n",
                lowFrequencyWorst, kLowFrequencyBoundDb,
                broadbandWorst, kBroadbandGuardDb);
    require(lowFrequencyWorst < kLowFrequencyBoundDb,
            "vintage FET low-frequency H3 matches the measured reference across the reduction axis");
    require(broadbandWorst < kBroadbandGuardDb,
            "vintage FET low-frequency T3 fit does not undo the broadband H3 surface");
}

void testFetLowFrequencyFifthHarmonicSurface()
{
    // Absolute 100 Hz H5 anchors from the installed reference unit. All sit
    // above the campaign's -92 dBc floor and span the complete measured
    // low-frequency T5 law. H3 is guarded independently by
    // testFetLowFrequencyOddHarmonicSurface, which is necessary because this
    // fifth-order term also feeds the compressor loop.
    struct Point
    {
        float inputPosition;
        float inputDbfs;
        double reductionDb;
        double referenceH5RelativeDb;
        double previousErrorDb;          // the constant +0.00255 T5 term
    };
    // referenceH5RelativeDb: the reference unit at Release .5, the Release measureFetHarmonics drives here, captured
    // 2026-11-03 (fet/fixture_truth/capture_release_half.py), replacing the Release .666 capture; previousErrorDb is
    // still what the constant term read against that capture.
    // reductionDb: MC-2's own envelope coordinate, re-recorded 2026-12-23 for the circuit loop; a tripwire for model
    // changes, not a reference value.
    constexpr std::array<Point, 11> points{{
        {0.5f, -36.0f,  0.1889, -90.987147, +6.3542},
        {0.8f, -48.0f,  0.2485, -88.884948, +5.2159},
        {0.2f, -15.0f,  0.5223, -83.040411, +2.2414},
        {0.8f, -46.0f,  1.3630, -75.539205, -0.7602},
        {0.8f, -45.0f,  2.0244, -72.466079, -1.4404},
        {0.6f, -36.0f,  3.1743, -69.007902, -1.1304},
        {0.2f,  -6.0f,  6.9750, -63.150014, +0.0256},
        {0.9f, -36.0f,  9.9088, -60.754836, +0.8281},
        {0.8f, -30.0f, 13.8877, -59.678216, +2.7093},
        {0.9f, -18.0f, 24.7214, -57.669255, +0.9463},
        {1.0f,  -6.0f, 34.4361, -56.734153, +0.1356}}};

    constexpr double kBoundDb = 0.20;
    double worstError = 0.0;
    for (const auto& point : points)
    {
        const auto measured = measureFetHarmonics(
            100.0, point.inputDbfs, point.inputPosition);
        const double relativeDb = measured.h5Dbfs - measured.h1Dbfs;
        const double error = relativeDb - point.referenceH5RelativeDb;
        worstError = std::max(worstError, std::abs(error));
        std::printf("FET low T5: i%.1f %+.1f dBFS gr %.9f (expected %.4f) "
                    "reference %.6f measured %.6f error %+.6f dB "
                    "(constant T5 %+.4f)\n",
                    static_cast<double>(point.inputPosition),
                    static_cast<double>(point.inputDbfs),
                    measured.reductionDbMean, point.reductionDb,
                    point.referenceH5RelativeDb, relativeDb, error,
                    point.previousErrorDb);
        require(std::abs(measured.reductionDbMean - point.reductionDb) < 0.02,
                "vintage FET low-T5 anchors are evaluated at the reduction they were measured at");
    }
    std::printf("FET low T5: worst %.6f dB over %zu anchors (bound %.2f)\n",
                worstError, points.size(), kBoundDb);
    require(worstError < kBoundDb,
            "vintage FET low-frequency H5 matches the measured reference across the reduction axis");

    // Independent 100 Hz captures on the fast side of the Release control.
    constexpr double fastH5[] = {-68.6244, -62.3730, -58.7276, -56.2399};
    for (size_t i = 0; i < std::size(fastH5); ++i)
    {
        const float level = -36.0f + static_cast<float>(i);
        const auto measured = measureFetHarmonics(
            100.0, level, 0.5f, 0, 48000.0, 128, 5.0, 3.0, 4.5, 0.85f);
        const double error = measured.h5Dbfs - measured.h1Dbfs - fastH5[i];
        std::printf("FET fast Release %.0f dBFS H5 error %+.5f dB\n", level, error);
        requireParity(std::abs(error) < 1.0, "FET fast Release H5 stays within 1 dB at the knee");
    }
}

void testFetBroadbandFifthHarmonicSurface()
{
    // Absolute 1 kHz H5 anchors from the installed reference unit. They span
    // every scoreable reduction region of the dense campaign and are kept
    // separate from the low-frequency T5 gate because that path's finite
    // leakage cannot reproduce the nearly uniform broadband residual without
    // undoing its 100 Hz fit.
    struct Point
    {
        float inputPosition;
        float inputDbfs;
        double reductionDb;
        double referenceH5RelativeDb;
        double previousErrorDb;          // after the fitted low-T5 path
    };
    // reductionDb: MC-2's own envelope coordinate, re-recorded 2026-12-23 for the circuit loop; a tripwire for model
    // changes, not a reference value.
    constexpr std::array<Point, 10> points{{
        {0.2f, -12.0f,  2.5541, -86.169521, -3.5774},
        {0.6f, -36.0f,  3.3047, -84.117415, -3.7298},
        {0.7f, -36.0f,  5.2288, -80.818005, -3.7525},
        {0.8f, -36.0f,  9.0584, -77.202513, -3.6191},
        {0.4f, -12.0f, 12.7260, -75.951320, -3.5684},
        {0.6f, -18.0f, 17.8033, -74.841900, -3.6337},
        {0.6f, -12.0f, 22.7236, -73.960898, -3.7055},
        {0.6f,  -6.0f, 27.6091, -73.353275, -3.7455},
        {0.8f,  -9.0f, 31.1325, -73.005279, -3.7882},
        {0.8f,  -6.0f, 33.5207, -72.684400, -3.9067}}};

    constexpr double kBoundDb = 0.25;
    double worstError = 0.0;
    for (const auto& point : points)
    {
        const auto measured = measureFetHarmonics(
            1000.0, point.inputDbfs, point.inputPosition,
            0, 48000.0, 13, 5.0, 3.0, 4.5, 0.66595459f);
        const double relativeDb = measured.h5Dbfs - measured.h1Dbfs;
        const double error = relativeDb - point.referenceH5RelativeDb;
        worstError = std::max(worstError, std::abs(error));
        std::printf("FET broadband T5: i%.1f %+.1f dBFS gr %.9f "
                    "(expected %.4f) reference %.6f measured %.6f "
                    "error %+.6f dB (low T5 %+.4f)\n",
                    static_cast<double>(point.inputPosition),
                    static_cast<double>(point.inputDbfs),
                    measured.reductionDbMean, point.reductionDb,
                    point.referenceH5RelativeDb, relativeDb, error,
                    point.previousErrorDb);
        require(std::abs(measured.reductionDbMean - point.reductionDb) < 0.02,
                "vintage FET broadband-T5 anchors are evaluated at the reduction they were measured at");
    }
    std::printf("FET broadband T5: worst %.6f dB over %zu anchors "
                "(bound %.2f)\n", worstError, points.size(), kBoundDb);
    require(worstError < kBoundDb,
            "vintage FET broadband H5 matches the measured reference across the reduction axis");
}

void testFetLowFrequencyColourSurface()
{
    // The 100 Hz twin of testFetBroadbandHarmonicSurface, gating
    // `fetLowFrequencyK2`. Seven absolute anchors on the reference unit's own
    // 100 Hz second harmonic, rendered from the installed AU by
    // `probe_h2_surface.py` (the FET reference-comparison harness) and quoted as
    // H2 relative to the fundamental, which is scalar-immune.
    //
    // Why 100 Hz needs its own gate at all: at 1 kHz this table contributes
    // 49 dB down and the broadband table owns the spectrum, so
    // testFetBroadbandHarmonicSurface cannot see a low-frequency fault. It was
    // run with the pre-Wave-9 law installed and passes -- at that point the
    // 100 Hz surface was 2.07 dB out on 45 of its 91 compressing rows.
    struct Point
    {
        float inputPosition;
        float inputDbfs;
        double reductionDb;              // the fetLowFrequencyK2 argument
        double referenceH2RelativeDb;
        double previousErrorDb;          // what the pre-Wave-9 law read here
    };
    // One per region of the table, and deliberately not a flattering set: the
    // 0.9345 dB anchor is in the band this table CANNOT fix (see
    // fetLowFrequencyK2 -- the broadband table alone reads high there), so the
    // test carries the honest residual rather than sampling around it. The
    // 18.7912 and 33.3699 anchors are the two rows the sixteen-row campaign
    // grid failed on, at +1.5999 and -0.4610.
    // referenceH2RelativeDb: the reference unit at Release .5, the Release measureFetHarmonics drives here, captured
    // 2026-11-03 (fet/fixture_truth/capture_release_half.py), replacing the Release .666 capture; previousErrorDb is
    // still what the pre-Wave-9 law read against that capture.
    // reductionDb: MC-2's own envelope coordinate, re-recorded 2026-12-23 for the circuit loop; a tripwire for model
    // changes, not a reference value. The paragraph above names anchors
    // by their earlier coordinates.
    constexpr std::array<Point, 7> points{{
        {0.2f, -36.0f,  -0.009, -84.247797, -0.0168},
        {0.8f, -48.0f,   0.2485, -64.590317, +1.1667},
        {0.8f, -45.0f,   2.0244, -60.547523, -1.9758},
        {0.2f,  -6.0f,   6.9750, -52.019404, -0.6102},
        {0.6f, -24.0f,  12.7538, -48.341409, +1.9464},
        {0.8f, -24.0f,  18.8325, -46.264563, +1.5999},
        {0.8f,  -6.0f,  33.4510, -40.123754, -0.4610}}};

    // Set by what it has to catch. The law this replaced read 2.07 dB out at
    // 100 Hz and 1.97 at the third anchor; the campaign's harmonic gate is
    // 1.0 dB. 0.35 dB is 5.9x under the worst defect, 2.9x under the campaign
    // gate, and 1.8x over the worst error this build produces anywhere on the
    // 91-row 100 Hz surface (0.196 dB, rendered).
    constexpr double kBoundDb = 0.35;
    double worstError = 0.0;
    for (const auto& point : points)
    {
        const auto measured = measureFetHarmonics(
            100.0, point.inputDbfs, point.inputPosition);
        const double error = measured.h2RelativeDb - point.referenceH2RelativeDb;
        worstError = std::max(worstError, std::abs(error));
        std::printf("FET LF colour: i%.1f %+.0f dBFS gr %.4f (expected %.3f) "
                    "reference %.6f measured %.6f error %+.6f dB "
                    "(previous law %+.4f)\n",
                    static_cast<double>(point.inputPosition),
                    static_cast<double>(point.inputDbfs),
                    measured.reductionDbMean, point.reductionDb,
                    point.referenceH2RelativeDb, measured.h2RelativeDb, error,
                    point.previousErrorDb);
        // Same guard as the broadband test: an anchor is only meaningful at the
        // depth it was measured at, so a detector change must fail here rather
        // than silently re-point the assertion.
        require(std::abs(measured.reductionDbMean - point.reductionDb) < 0.02,
                "vintage FET low-frequency anchors are evaluated at the reduction they were measured at");
    }
    std::printf("FET LF colour: worst %+.6f dB over %zu anchors (bound %.2f)\n",
                worstError, points.size(), kBoundDb);
    require(worstError < kBoundDb,
            "vintage FET low-frequency colour matches the measured reference across the reduction axis");
}

// The VCA PULL/SC switch selects the measured live detector response.
// Test the actual route at three rates, then retain the original compression
// routing checks below. Reference fixtures were captured independently.
void testVcaSidechainTilt()
{
    // Exercise the live detector route through Sidechain Listen, including
    // the independent 20.02 Hz pole.
    double worst = 0.0;
    bool valid = true;
    const auto measure = [&](double rate, double hz, double referenceDb) {
        MultiCompDSP dsp;
        dsp.setMode(static_cast<int>(duskaudio::MultiCompMode::VCA));
        dsp.setOversampling(1);
        dsp.setMix(100.0f);
        dsp.setParameter(MultiCompDSP::Parameter::NoiseEnable, 0.0f);
        dsp.setParameter(MultiCompDSP::Parameter::AutoMakeup, 0.0f);
        dsp.setParameter(MultiCompDSP::Parameter::SidechainHP, 120.0f);
        dsp.setParameter(MultiCompDSP::Parameter::GlobalSidechainListen, 1.0f);
        dsp.prepare(rate, 512);
        std::array<float, 512> input{}, outputLeft{}, outputRight{};
        const float* inputs[] = {input.data(), input.data()};
        float* outputs[] = {outputLeft.data(), outputRight.data()};
        const int settle = static_cast<int>(rate);
        const int total = 2 * settle;
        double energy = 0.0;
        constexpr double pi = 3.14159265358979323846;
        for (int at = 0; at < total; at += 512)
        {
            const int count = std::min(512, total - at);
            for (int i = 0; i < count; ++i)
                input[static_cast<size_t>(i)] = static_cast<float>(
                    0.05 * std::sin(2.0 * pi * hz * (at + i) / rate));
            dsp.processBlock(inputs, outputs, 2, count);
            for (int i = 0; i < count; ++i)
                if (at + i >= settle)
                    energy += static_cast<double>(outputLeft[static_cast<size_t>(i)])
                            * outputLeft[static_cast<size_t>(i)];
        }
        const double gainDb = 10.0 * std::log10(energy / (settle * 0.00125));
        valid = valid && energy > 1.0e-20 && std::isfinite(gainDb);
        const double error = std::abs(gainDb - referenceDb);
        worst = std::max(worst, error);
        std::printf("  live VCA SC %.0f Hz host, %6.0f Hz: %+.9f dB "
                    "(reference %+.9f, error %.9f)\n",
                    rate, hz, gainDb, referenceDb, error);
    };
    for (const auto& point : duskaudio::vcaLaw::kSidechainTiltMeasured)
        measure(48000.0, point.hz, point.db);
    for (const auto& point : vcaSwitchTestFixtures::rateResponse)
        measure(point.rate, point.hz, point.db);
    std::printf("VCA live SC response worst %.9f dB (bound 0.30)\n", worst);
    requireParity(valid && worst < 0.30f,
            "VCA live detector response matches the reference within 0.30 dB at all three rates");

    auto reductionAt = [](float freq, float sidechainHp) {
        MultiCompDSP dsp;
        dsp.prepare(48000.0, 512);
        dsp.setMode(static_cast<int>(duskaudio::MultiCompMode::VCA));
        dsp.setParameter(MultiCompDSP::Parameter::NoiseEnable, 0.0f);
        dsp.setParameter(MultiCompDSP::Parameter::VcaThreshold, -27.0f);
        dsp.setParameter(MultiCompDSP::Parameter::VcaRatio, 50.4944f);
        dsp.setParameter(MultiCompDSP::Parameter::SidechainHP, sidechainHp);
        std::array<float, 512> left{}, right{}, outLeft{}, outRight{};
        const float* inputs[2] = {left.data(), right.data()};
        float* outputs[2] = {outLeft.data(), outRight.data()};
        double inSq = 0.0, outSq = 0.0;
        for (int block = 0; block < 400; ++block)
        {
            for (int i = 0; i < 512; ++i)
            {
                const float x = 0.25f * std::sin(2.0f * 3.14159265f * freq * static_cast<float>(block * 512 + i) / 48000.0f);
                left[static_cast<size_t>(i)] = x; right[static_cast<size_t>(i)] = x;
                if (block >= 300) inSq += static_cast<double>(x) * x;
            }
            dsp.processBlock(inputs, outputs, 2, 512);
            if (block >= 300)
                for (int i = 0; i < 512; ++i) outSq += static_cast<double>(outLeft[static_cast<size_t>(i)]) * outLeft[static_cast<size_t>(i)];
        }
        return 10.0 * std::log10(inSq / std::max(outSq, 1e-30));
    };
    const double lowOff = reductionAt(60.0f, 0.0f), lowOn = reductionAt(60.0f, 500.0f);
    const double highOff = reductionAt(3000.0f, 0.0f), highOn = reductionAt(3000.0f, 500.0f);
    std::printf("  VCA SC switch: 60 Hz %.2f -> %.2f dB, 3 kHz %.2f -> %.2f dB\n", lowOff, lowOn, highOff, highOn);
    require(std::abs(lowOff - highOff) < 0.3, "VCA detector is flat with the switch out");
    require(lowOn < lowOff - 3.0 && highOn > highOff + 3.0,
            "VCA PULL/SC engages a tilt: less reduction at 60 Hz, more at 3 kHz");
    std::puts("VCA sidechain tilt: response and VCA routing verified");
}

void testVcaSidechainTiltEngagementLifecycle()
{
    using namespace vcaSwitchTestFixtures;
    constexpr double rate = 48000.0;
    static constexpr int blockSize = 64; // MSVC: array extent inside the lambda
    constexpr double pi = 3.14159265358979323846;
    constexpr double dcBound = 0.2564342393964196;
    constexpr double pilotBound = 0.1227871196935979;
    double worstDc = 0.0, worstPilot = 0.0;
    bool valid = true;

    // All events are sample-timed at the captured boundaries. Each render
    // has its own -60 dB master and the same two-second silent preroll.
    const auto render = [&](const DcCase* dc, const PilotCase* pilot,
                            int polarity, bool low) {
        MultiCompDSP dsp;
        dsp.setMode(static_cast<int>(duskaudio::MultiCompMode::VCA));
        dsp.setOversampling(1);
        dsp.setMix(100.0f);
        dsp.setParameter(MultiCompDSP::Parameter::NoiseEnable, 0.0f);
        dsp.setParameter(MultiCompDSP::Parameter::AutoMakeup, 0.0f);
        dsp.setParameter(MultiCompDSP::Parameter::VcaThreshold,
                         pilot != nullptr ? -35.75f : -27.0f);
        dsp.setParameter(MultiCompDSP::Parameter::VcaRatio,
                         pilot != nullptr ? 100.0f : 50.4944f);
        dsp.setParameter(MultiCompDSP::Parameter::VcaOutput, 0.0f);
        const bool initial = pilot != nullptr ? pilot->initial : dc->initial;
        dsp.setParameter(MultiCompDSP::Parameter::SidechainHP,
                         initial ? 120.0f : 0.0f);
        dsp.prepare(rate, 512);
        std::array<float, blockSize> input{}, left{}, right{};
        const float* inputs[] = {input.data(), input.data()};
        float* outputs[] = {left.data(), right.data()};
        for (int at = 0; at < 96000; at += blockSize)
            dsp.processBlock(inputs, outputs, 2, blockSize);
        const int length = pilot != nullptr ? 144000 : 24000;
        const int latency = dsp.getLatencySamples();
        std::vector<float> result(static_cast<size_t>(length + latency));
        const double amplitude = low ? 0.001 : 1.0;
        for (int at = 0; at < length + latency; at += blockSize)
        {
            if (pilot != nullptr)
            {
                if (at == 48000 || at == 96000)
                {
                    const bool engaged = at == 48000 ? !initial : initial;
                    dsp.setParameter(MultiCompDSP::Parameter::SidechainHP,
                                     engaged ? 120.0f : 0.0f);
                }
            }
            else
            {
                for (size_t event = 0; event < dc->events.size(); ++event)
                    if (at == dc->events[event])
                        dsp.setParameter(MultiCompDSP::Parameter::SidechainHP,
                                         dc->values[event] ? 120.0f : 0.0f);
            }
            const int count = std::min(blockSize, length + latency - at);
            for (int i = 0; i < count; ++i)
            {
                const int sample = at + i;
                double value = 0.0;
                if (pilot != nullptr && sample < length)
                {
                    const double t = sample / rate;
                    value = std::pow(10.0, -18.0 / 20.0)
                          * std::sin(2.0 * pi * pilot->hz * t + pilot->phase)
                          + polarity * std::pow(10.0, pilot->pilotDb / 20.0)
                          * std::sin(2.0 * pi * 11000.0 * t);
                }
                else if (dc != nullptr && sample < dc->length)
                    value = 1.0;
                input[static_cast<size_t>(i)] = static_cast<float>(value * amplitude);
            }
            dsp.processBlock(inputs, outputs, 2, count);
            for (int i = 0; i < count; ++i)
                result[static_cast<size_t>(at + i)] = left[static_cast<size_t>(i)];
        }
        result.erase(result.begin(), result.begin() + latency);
        return result;
    };

    for (const auto& point : dcCases)
    {
        const auto main = render(&point, nullptr, 1, false);
        const auto low = render(&point, nullptr, 1, true);
        double worst = 0.0;
        for (size_t row = 0; row < dcStarts.size(); ++row)
        {
            double numerator = 0.0, denominator = 0.0;
            for (int i = 0; i < 16; ++i)
            {
                const size_t sample = static_cast<size_t>(dcStarts[row] + i);
                const double master = 1000.0 * low[sample];
                numerator += master * main[sample];
                denominator += master * master;
            }
            const double gainDb = 20.0 * std::log10(std::abs(numerator / denominator));
            valid = valid && denominator > 1.0e-30 && std::isfinite(gainDb);
            worst = std::max(worst, std::abs(gainDb - point.expected[row]));
        }
        worstDc = std::max(worstDc, worst);
        std::printf("VCA SC timed DC %s worst %.12f dB\n", point.name, worst);
    }
    for (const auto& point : pilotCases)
    {
        const auto plus = render(nullptr, &point, 1, false);
        const auto minus = render(nullptr, &point, -1, false);
        const auto plusLow = render(nullptr, &point, 1, true);
        const auto minusLow = render(nullptr, &point, -1, true);
        double worst = 0.0;
        for (size_t row = 0; row < pilotStarts.size(); ++row)
        {
            double real = 0.0, imag = 0.0, masterReal = 0.0, masterImag = 0.0;
            for (size_t i = 0; i < pilotCos.size(); ++i)
            {
                const size_t sample = static_cast<size_t>(pilotStarts[row]) + i;
                const double value = 0.5 * (static_cast<double>(plus[sample]) - minus[sample]);
                const double master = 500.0 * (static_cast<double>(plusLow[sample]) - minusLow[sample]);
                real += pilotCos[i] * value;
                imag += pilotSin[i] * value;
                masterReal += pilotCos[i] * master;
                masterImag += pilotSin[i] * master;
            }
            const double master = std::hypot(masterReal, masterImag);
            const double gainDb = 20.0 * std::log10(std::hypot(real, imag) / master);
            valid = valid && master > 1.0e-20 && std::isfinite(gainDb);
            worst = std::max(worst, std::abs(gainDb - point.expected[row]));
        }
        worstPilot = std::max(worstPilot, worst);
        std::printf("VCA SC timed pilot %s worst %.12f dB\n", point.name, worst);
    }
    std::printf("VCA SC switching: DC %.12f / %.12f, pilot %.12f / %.12f dB\n",
                worstDc, dcBound, worstPilot, pilotBound);
    require(valid && worstDc <= dcBound && worstPilot <= pilotBound,
            "VCA sample-timed SC switching matches measured reference transitions");
}

// VCA compressor parity gate. Every expected number below was measured on the
// installed reference VCA compressor (VCA reference-comparison harness, 2026-09-01)
// with the same stimuli rendered in process here: steady 1 kHz tones for the
// static law at the default threshold (-27 dB) and 4:1 position, a pedestal
// step for the attack/release timing, and an equal-RMS sine/burst/noise
// triplet for the detector's crest response. Tolerances sit just outside the
// campaign's achieved residuals so a regression, not the reference, fails.
void testVcaLawParityGates()
{
    static constexpr int kRate = 48000, kBlock = 512; // MSVC: lambda array extent
    constexpr float kCompress4to1 = 50.4944f;
    auto makeDspAt = [&](float compression, float threshold) {
        auto dsp = std::make_unique<MultiCompDSP>();
        dsp->prepare(kRate, kBlock);
        dsp->setMode(static_cast<int>(duskaudio::MultiCompMode::VCA));
        dsp->setParameter(MultiCompDSP::Parameter::NoiseEnable, 0.0f);
        dsp->setParameter(MultiCompDSP::Parameter::VcaThreshold, threshold);
        dsp->setParameter(MultiCompDSP::Parameter::VcaRatio, compression);
        dsp->setParameter(MultiCompDSP::Parameter::VcaOutput, 0.0f);
        return dsp;
    };
    // Renders `signal` (mono, duplicated to both channels) and returns the
    // left output. GR is always taken against the 1:1 render of the same
    // signal, so any output-stage constant cancels exactly as in the campaign.
    auto renderWithAt = [&](const std::vector<float>& signal, float compression,
                            float threshold) {
        auto dsp = makeDspAt(compression, threshold);
        std::vector<float> out(signal.size(), 0.0f);
        std::array<float, kBlock> l{}, r{}, ol{}, orr{};
        const float* inputs[2] = {l.data(), r.data()};
        float* outputs[2] = {ol.data(), orr.data()};
        for (size_t start = 0; start < signal.size(); start += kBlock)
        {
            const size_t n = std::min<size_t>(kBlock, signal.size() - start);
            for (size_t i = 0; i < n; ++i) { l[i] = r[i] = signal[start + i]; }
            for (size_t i = n; i < kBlock; ++i) { l[i] = r[i] = 0.0f; }
            dsp->processBlock(inputs, outputs, 2, static_cast<int>(n));
            for (size_t i = 0; i < n; ++i) out[start + i] = ol[i];
        }
        return out;
    };
    auto renderWith = [&](const std::vector<float>& signal, float compression) {
        return renderWithAt(signal, compression, -27.0f);
    };
    auto rmsDb = [](const std::vector<float>& x, size_t from, size_t to) {
        double sum = 0.0;
        for (size_t i = from; i < to; ++i) sum += static_cast<double>(x[i]) * x[i];
        return 10.0 * std::log10(std::max(sum / static_cast<double>(to - from), 1e-30));
    };
    auto tone = [&](float dbfs, float seconds) {
        std::vector<float> s(static_cast<size_t>(kRate * seconds));
        const float a = std::pow(10.0f, dbfs / 20.0f);
        for (size_t i = 0; i < s.size(); ++i) s[i] = a * std::sin(2.0f * 3.14159265f * 1000.0f * static_cast<float>(i) / kRate);
        return s;
    };

    // Static law at the default threshold, 4:1: reference GR 2.08 / 11.38 /
    // 15.94 dB at -24 / -12 / -6 dBFS (probe_static.py); campaign residuals
    // were within 0.2 dB.
    {
        const float expected[3] = {2.08f, 11.38f, 15.94f};
        const float levels[3] = {-24.0f, -12.0f, -6.0f};
        for (int i = 0; i < 3; ++i)
        {
            const auto sig = tone(levels[i], 4.0f);
            const auto unity = renderWith(sig, 0.0f), comp = renderWith(sig, kCompress4to1);
            const size_t from = static_cast<size_t>(3.0f * kRate), to = sig.size();
            const double gr = rmsDb(unity, from, to) - rmsDb(comp, from, to);
            std::printf("  VCA static %+.0f dBFS: GR %.3f dB (reference %.2f)\n", levels[i], gr, expected[i]);
            requireParity(std::abs(gr - expected[i]) < 0.35, "VCA static law matches the reference VCA within 0.35 dB at the default threshold");
        }
    }
    // Dense sweeps found that the reference's ratio-normalised residual is a
    // function of absolute detector level, shared by threshold and ratio. The
    // three 4:1 rows establish the curve; the shallow Inf rows are held-out
    // ratio checks. The final three Inf rows guard the directly measured stop
    // slope at deep reduction across three thresholds. These are steady-state
    // 1 kHz GR readings from the installed AU.
    {
        struct Anchor { float threshold, input, compression, referenceGr; };
        constexpr std::array<Anchor, 9> anchors{{
            {-55.0f, -48.0f, kCompress4to1, 4.56290f},
            {-41.25f, -40.0f, kCompress4to1, 0.14449f},
            {-27.0f, -20.0f, kCompress4to1, 5.22218f},
            {-55.0f, -48.0f, 100.0f, 6.06796f},
            {-41.25f, -40.0f, 100.0f, 0.19214f},
            {-27.0f, -20.0f, 100.0f, 6.94471f},
            {-55.0f, -6.0f, 100.0f, 49.47814f},
            {-41.25f, -6.0f, 100.0f, 35.59174f},
            {-27.0f, -6.0f, 100.0f, 21.20189f},
        }};
        double worst = 0.0;
        for (const auto& anchor : anchors)
        {
            const auto sig = tone(anchor.input, 4.0f);
            const auto unity = renderWithAt(sig, 0.0f, anchor.threshold);
            const auto comp = renderWithAt(sig, anchor.compression, anchor.threshold);
            const size_t from = static_cast<size_t>(3.0f * kRate), to = sig.size();
            const double gr = rmsDb(unity, from, to) - rmsDb(comp, from, to);
            const double error = gr - anchor.referenceGr;
            worst = std::max(worst, std::abs(error));
            std::printf("  VCA detector %+.2f thresh, %+.0f input, %.0f%%: "
                        "GR %.3f dB (reference %.3f, delta %+.3f)\n",
                        static_cast<double>(anchor.threshold),
                        static_cast<double>(anchor.input),
                        static_cast<double>(anchor.compression), gr,
                        static_cast<double>(anchor.referenceGr), error);
        }
        requireParity(worst < 0.08,
                "VCA detector calibration and stop slope match shallow/deep reference anchors");
    }
    // The original law measured every 5 %, so changing the Inf endpoint also
    // changes its unmeasured 95-100 % interpolation. A direct held-out 97.5 %
    // capture closes that gap rather than assuming the endpoint improvement
    // preserves the interval between the last two anchors.
    {
        const auto sig = tone(-6.0f, 4.0f);
        const auto unity = renderWithAt(sig, 0.0f, -27.0f);
        const auto comp = renderWithAt(sig, 97.5f, -27.0f);
        const size_t from = static_cast<size_t>(3.0f * kRate), to = sig.size();
        const double gr = rmsDb(unity, from, to) - rmsDb(comp, from, to);
        constexpr double referenceGr = 20.71833;
        const double error = gr - referenceGr;
        std::printf("  VCA detector -27.00 thresh, -6 input, 97.5%%: "
                    "GR %.3f dB (reference %.3f, delta %+.3f)\n",
                    gr, referenceGr, error);
        requireParity(std::abs(error) < 0.02,
                "VCA stop-law interpolation matches the held-out 97.5-percent anchor");
    }
    // Step response: -40 dBFS pedestal to -12 dBFS at 1 s, back at 2 s.
    // Reference attack t63 12 ms, release t37 75 ms (probe_dynamics.py);
    // the model reproduces them within 1 ms.
    {
        std::vector<float> sig(static_cast<size_t>(kRate * 4));
        for (size_t i = 0; i < sig.size(); ++i)
        {
            const float t = static_cast<float>(i) / kRate;
            const float a = (t >= 1.0f && t < 2.0f) ? std::pow(10.0f, -12.0f / 20.0f) : std::pow(10.0f, -40.0f / 20.0f);
            sig[i] = a * std::sin(2.0f * 3.14159265f * 1000.0f * static_cast<float>(i) / kRate);
        }
        const auto unity = renderWith(sig, 0.0f), comp = renderWith(sig, kCompress4to1);
        auto grAt = [&](float seconds) {
            const size_t c = static_cast<size_t>(seconds * kRate);
            return rmsDb(unity, c, c + 48) - rmsDb(comp, c, c + 48);
        };
        const double settled = grAt(1.9f);
        double t63 = -1.0, t37 = -1.0;
        for (int ms = 0; ms < 400 && t63 < 0.0; ++ms)
            if (grAt(1.0f + ms * 0.001f) >= 0.63 * settled) t63 = ms;
        for (int ms = 0; ms < 800 && t37 < 0.0; ++ms)
            if (grAt(2.0f + ms * 0.001f) <= 0.37 * settled) t37 = ms;
        std::printf("  VCA step: settled %.2f dB, attack t63 %.0f ms (reference 12), release t37 %.0f ms (reference 75)\n", settled, t63, t37);
        requireParity(std::abs(settled - 11.38) < 0.35, "VCA step settles at the reference GR");
        requireParity(std::abs(t63 - 12.0) <= 3.0 && std::abs(t37 - 75.0) <= 6.0,
                "VCA attack/release timing matches the reference VCA RMS integrator");
    }
    // Crest triplet at -20 dBFS RMS: the reference reads sine, 10 % duty
    // bursts and noise within 0.05 dB of each other (7.56 / 7.60 / 7.57).
    {
        const size_t n = static_cast<size_t>(kRate * 4);
        const float rms = std::pow(10.0f, -20.0f / 20.0f);
        std::vector<float> sine(n), burst(n), noise(n);
        uint32_t seed = 160u;
        double burstSq = 0.0, noiseSq = 0.0;
        for (size_t i = 0; i < n; ++i)
        {
            const float t = static_cast<float>(i) / kRate;
            const float carrier = std::sin(2.0f * 3.14159265f * 1000.0f * t);
            sine[i] = std::sqrt(2.0f) * rms * carrier;
            burst[i] = (std::fmod(t * 50.0f, 1.0f) < 0.10f) ? carrier : 0.0f;
            seed = seed * 1664525u + 1013904223u;
            noise[i] = (static_cast<float>(seed >> 8) / 16777216.0f) * 2.0f - 1.0f;
            burstSq += static_cast<double>(burst[i]) * burst[i]; noiseSq += static_cast<double>(noise[i]) * noise[i];
        }
        const float burstGain = rms / static_cast<float>(std::sqrt(burstSq / n)), noiseGain = rms / static_cast<float>(std::sqrt(noiseSq / n));
        for (size_t i = 0; i < n; ++i) { burst[i] *= burstGain; noise[i] *= noiseGain; }
        double gr[3];
        int k = 0;
        for (const auto* sig : {&sine, &burst, &noise})
        {
            const auto unity = renderWith(*sig, 0.0f), comp = renderWith(*sig, kCompress4to1);
            const size_t from = static_cast<size_t>(3.0f * kRate);
            gr[k++] = rmsDb(unity, from, n) - rmsDb(comp, from, n);
        }
        std::printf("  VCA crest: sine %.2f burst %.2f noise %.2f dB\n", gr[0], gr[1], gr[2]);
        require(std::abs(gr[1] - gr[0]) < 0.4 && std::abs(gr[2] - gr[0]) < 0.4,
                "VCA detector is RMS: gated bursts and noise read within 0.4 dB of a sine at equal RMS");
    }
    std::puts("VCA parity gates: static law, step timing, crest response");
}

// VCA compressor onset from silence and from quiet pedestals. Measured
// 2026-09-11 on the installed reference VCA compressor (dusk-audio-tools
// plugins/MultiComp/tests/programme_parity/vca/onset_probes2.py): a 1 kHz tone
// holds a pedestal for 1 s, then steps in phase to -12 dB RMS; Thresh
// -48.125 dB, Compress at the Inf stop, 2x oversampling. Each row is the gain
// reduction over the first four 1 ms cycles after the step. From silence the
// reference passes the first half-millisecond almost untouched, a pedestal
// shortens that, and the next cycles reduce as if that first energy never
// arrived; the previous detector reduced the first cycle 13 dB more than the
// reference. Bounds sit just outside the achieved residuals (<= 0.39 dB on the
// first cycle, <= 0.19 dB after), at both rates.
void testVcaLawOnsetGates()
{
    struct Row { int rate; float pedestalDb; std::array<double, 4> referenceGr; };
    constexpr std::array<Row, 5> rows{{
        {48000, -300.0f, {{-2.806, -23.009, -26.579, -28.426}}},
        {48000, -60.0f, {{-9.134, -24.570, -27.281, -28.883}}},
        {48000, -40.0f, {{-18.667, -25.473, -27.765, -29.212}}},
        {96000, -300.0f, {{-2.792, -22.879, -26.508, -28.375}}},
        {96000, -60.0f, {{-8.891, -24.470, -27.219, -28.836}}},
    }};
    double worstFirst = 0.0, worstLater = 0.0;
    for (const auto& row : rows)
    {
        constexpr int kBlock = 512;
        auto dsp = std::make_unique<MultiCompDSP>();
        dsp->prepare(static_cast<double>(row.rate), kBlock);
        dsp->setMode(static_cast<int>(duskaudio::MultiCompMode::VCA));
        dsp->setOversampling(1);
        dsp->setParameter(MultiCompDSP::Parameter::NoiseEnable, 0.0f);
        dsp->setParameter(MultiCompDSP::Parameter::VcaThreshold, -48.125f);
        dsp->setParameter(MultiCompDSP::Parameter::VcaRatio, 100.0f);
        dsp->setParameter(MultiCompDSP::Parameter::VcaOutput, 0.0f);
        const size_t stepAt = static_cast<size_t>(row.rate), total = stepAt + static_cast<size_t>(row.rate / 5);
        const double pedestal = row.pedestalDb < -200.0f ? 0.0 : std::pow(10.0, row.pedestalDb / 20.0) * std::sqrt(2.0);
        const double step = std::pow(10.0, -12.0 / 20.0) * std::sqrt(2.0);
        std::vector<float> in(total), out(total, 0.0f);
        for (size_t i = 0; i < total; ++i)
            in[i] = static_cast<float>((i < stepAt ? pedestal : step)
                                       * std::sin(2.0 * 3.14159265358979323846 * 1000.0 * static_cast<double>(i) / row.rate));
        std::array<float, kBlock> l{}, r{}, ol{}, orr{};
        const float* inputs[2] = {l.data(), r.data()};
        float* outputs[2] = {ol.data(), orr.data()};
        for (size_t start = 0; start < total; start += kBlock)
        {
            const size_t n = std::min<size_t>(kBlock, total - start);
            for (size_t i = 0; i < n; ++i) l[i] = r[i] = in[start + i];
            dsp->processBlock(inputs, outputs, 2, static_cast<int>(n));
            for (size_t i = 0; i < n; ++i) out[start + i] = ol[i];
        }
        const size_t latency = static_cast<size_t>(dsp->getLatencySamples());
        const size_t cycle = static_cast<size_t>(row.rate / 1000);
        std::printf("  VCA onset %d Hz, pedestal %+.0f dB:", row.rate, static_cast<double>(row.pedestalDb));
        for (size_t k = 0; k < 4; ++k)
        {
            double inSq = 0.0, outSq = 0.0;
            for (size_t i = stepAt + k * cycle; i < stepAt + (k + 1) * cycle; ++i)
            {
                inSq += static_cast<double>(in[i]) * in[i];
                outSq += static_cast<double>(out[i + latency]) * out[i + latency];
            }
            const double gr = 10.0 * std::log10(std::max(outSq, 1e-30) / inSq);
            const double error = std::abs(gr - row.referenceGr[k]);
            (k == 0 ? worstFirst : worstLater) = std::max(k == 0 ? worstFirst : worstLater, error);
            std::printf(" %.3f (ref %.3f)", gr, row.referenceGr[k]);
        }
        std::printf("\n");
    }
    std::printf("  VCA onset worst: first cycle %.3f dB, cycles 2-4 %.3f dB\n", worstFirst, worstLater);
    require(worstFirst < 0.5 && worstLater < 0.25,
            "VCA onset from silence and quiet pedestals matches the reference VCA at 48 and 96 kHz");
}

void testVcaLawOutputVoicing()
{
    // Native reference VCA compressor, measured 2026-09-16: Thresh 0 dB, Compress 0
    // (1:1), Gain 0 dB, SC Off, Mix 100%. Provenance:
    // capture set vca-programme-20260911/NOTES-20260916.md;
    // 48 kHz impulse vca-041 confirmed by -24 dBFS tones; 44.1/96 kHz
    // pilot-normalised tone probes (exact references supplied in the test brief).
    struct Row { int rate; std::array<double, 4> hz, nativeDb; };
    constexpr std::array<Row, 3> rows{{
        {44100, {{5000, 10000, 14000, 18000}}, {{0.066, 0.128, 0.060, -0.057}}},
        {48000, {{10000, 16000, 19000, 20000}}, {{0.132, 0.043, -0.039, -0.063}}},
        {96000, {{5000, 10000, 16000, 20000}}, {{0.076, 0.124, -0.026, -0.171}}},
    }};
    const auto measure = [](int rate, double hz)
    {
        constexpr int block = 512;
        auto dsp = std::make_unique<MultiCompDSP>();
        dsp->prepare(rate, block);
        dsp->setMode(static_cast<int>(duskaudio::MultiCompMode::VCA));
        dsp->setOversampling(kOversampling2xSetting);
        dsp->setParameter(MultiCompDSP::Parameter::NoiseEnable, 0.0f);
        dsp->setParameter(MultiCompDSP::Parameter::VcaThreshold, 0.0f);
        dsp->setParameter(MultiCompDSP::Parameter::VcaRatio, 1.0f);
        dsp->setParameter(MultiCompDSP::Parameter::VcaOutput, 0.0f);
        dsp->setParameter(MultiCompDSP::Parameter::SidechainHP, 0.0f);
        dsp->setParameter(MultiCompDSP::Parameter::AutoMakeup, 0.0f);
        dsp->setMix(100.0f);
        // -24 dBFS peak leaves ample headroom. Measure one second (whole
        // cycles at every probe, regardless of latency) after 0.5 s settling.
        const int settle = rate / 2, total = settle + rate;
        const double amplitude = std::pow(10.0, -24.0 / 20.0);
        std::array<float, block> l{}, r{}, ol{}, orr{};
        const float* inputs[] = {l.data(), r.data()};
        float* outputs[] = {ol.data(), orr.data()};
        double inSq = 0.0, outSq = 0.0;
        for (int start = 0; start < total; start += block)
        {
            const int n = std::min(block, total - start);
            for (int i = 0; i < n; ++i)
                l[i] = r[i] = static_cast<float>(amplitude * std::sin(
                    2.0 * 3.14159265358979323846 * hz * (start + i) / rate));
            dsp->processBlock(inputs, outputs, 2, n);
            for (int i = 0; i < n; ++i)
                if (start + i >= settle)
                {
                    inSq += static_cast<double>(l[i]) * l[i];
                    outSq += static_cast<double>(ol[i]) * ol[i];
                }
        }
        return 10.0 * std::log10(outSq / inSq);
    };
    double controlDb = 0.0;
    for (const auto& row : rows)
    {
        const double unityDb = measure(row.rate, 1000.0);
        for (size_t i = 0; i < row.hz.size(); ++i)
        {
            const double relativeDb = measure(row.rate, row.hz[i]) - unityDb;
            const double bound = row.hz[i] <= 16000.0 ? 0.04 : 0.08;
            const bool pass = std::abs(relativeDb - row.nativeDb[i]) <= bound;
            std::printf("  VCA voicing %d Hz host, %.0f Hz: %+.6f dB, native %+.3f, bound %.2f: %s\n",
                        row.rate, row.hz[i], relativeDb, row.nativeDb[i], bound, pass ? "PASS" : "FAIL");
            // Per-check require: folded booleans across many FP checks have
            // miscompiled under -ffp-contract=off in this suite.
            require(pass, "VCA output voicing matches the native reference VCA linear path at 2x");
            if (row.rate == 48000 && row.hz[i] == 10000.0) controlDb = relativeDb;
        }
    }
    std::printf("  VCA voicing 48 kHz / 10 kHz control: %+.6f dB >= +0.10: %s\n",
                controlDb, controlDb >= 0.10 ? "PASS" : "FAIL");
    require(controlDb >= 0.10, "VCA output voicing has the measured 10 kHz lift at 48 kHz");
}

void testVcaDetectorOverflowRecovery()
{
    // Finite input can overflow detector power without tripping the output
    // non-finite latch: finite output alone does not prove compression recovered.
    constexpr int rate = 48000, block = 256, burst = 480, total = 8 * rate;
    std::array<std::array<double, 2>, 2> tailDb{};
    std::array<int, 2> nonFinite{};
    double inputSquares = 0.0;
    for (int fault = 0; fault < 2; ++fault)
    {
        auto dsp = std::make_unique<MultiCompDSP>();
        dsp->prepare(rate, block);
        dsp->setMode(static_cast<int>(duskaudio::MultiCompMode::VCA));
        dsp->setOversampling(0);
        dsp->setParameter(MultiCompDSP::Parameter::NoiseEnable, 0.0f);
        dsp->setParameter(MultiCompDSP::Parameter::VcaThreshold, -40.0f);
        dsp->setParameter(MultiCompDSP::Parameter::VcaRatio, 100.0f);
        dsp->setParameter(MultiCompDSP::Parameter::VcaOutput, 0.0f);
        std::array<float, block> l{}, r{}, ol{}, orr{};
        const float* inputs[] = {l.data(), r.data()};
        float* outputs[] = {ol.data(), orr.data()};
        std::array<double, 2> squares{};
        for (int start = 0; start < total; start += block)
        {
            const int n = std::min(block, total - start);
            for (int i = 0; i < n; ++i)
            {
                const float clean = static_cast<float>(std::pow(10.0, -12.0 / 20.0)
                    * std::sin(2.0 * 3.14159265358979323846 * 1000.0 * (start + i) / rate));
                l[i] = r[i] = fault && start + i < burst ? 1.0e20f : clean;
                if (fault == 0 && start + i >= total - rate)
                    inputSquares += static_cast<double>(clean) * clean;
            }
            dsp->processBlock(inputs, outputs, 2, n);
            for (int ch = 0; ch < 2; ++ch)
                for (int i = 0; i < n; ++i)
                {
                    const double y = outputs[ch][i];
                    if (!std::isfinite(y)) ++nonFinite[fault];
                    if (start + i >= total - rate) squares[ch] += y * y;
                }
        }
        for (int ch = 0; ch < 2; ++ch)
            tailDb[fault][ch] = 10.0 * std::log10(squares[ch] / rate);
    }
    const double inputDb = 10.0 * std::log10(inputSquares / rate);
    for (int ch = 0; ch < 2; ++ch)
        std::printf("VCA overflow ch %d: input %.6f, control %.6f, fault %.6f dBFS, delta %.6f dB\n",
            ch, inputDb, tailDb[0][ch], tailDb[1][ch], tailDb[1][ch] - tailDb[0][ch]);
    std::printf("VCA overflow non-finite outputs: control %d, fault %d\n", nonFinite[0], nonFinite[1]);
    require(nonFinite[0] == 0 && nonFinite[1] == 0,
            "VCA control and overflow renders keep every output sample finite");
    for (int ch = 0; ch < 2; ++ch)
    {
        require(tailDb[0][ch] <= inputDb - 6.0,
                "VCA overflow control actually compresses by at least 6 dB");
        require(tailDb[1][ch] < inputDb - 3.0,
                "VCA compression returns after finite detector overflow");
        // Measured at 8 s: fixed delta +0.000002 dB; without the RMS
        // guard, +28.277957 dB. Allow 3 dB for recovery/platform margin.
        require(std::abs(tailDb[1][ch] - tailDb[0][ch]) <= 3.0,
                "VCA overflow recovery is within 3 dB of the control in the last second");
    }
}

void testVcaLinkHistory()
{
    using Access = duskaudio::MultiCompDSPTestAccess;
    MultiCompDSP dsp;
    dsp.setMode(static_cast<int>(duskaudio::MultiCompMode::VCA));
    dsp.setParameter(MultiCompDSP::Parameter::VcaThreshold, -36.0f);
    dsp.setOversampling(2);
    dsp.setStereoLink(100.0f);
    dsp.prepare(48000.0, 256);
    float loud[256]{}, quiet[256]{}, left[256]{}, right[256]{};
    const float* input[] = {loud, quiet};
    float* output[] = {left, right};
    for (int i = 0; i < 256; ++i) loud[i] = 0.8f * std::sin(i * 0.19634954f);
    for (int i = 0; i < 100; ++i) dsp.processBlock(input, output, 2, 256);
    const float linked = Access::vcaReduction(dsp, 0);
    const float partner = Access::vcaReduction(dsp, 1);
    dsp.setStereoLink(0.0f);
    for (int i = 0; i < 200; ++i) dsp.processBlock(input, output, 2, 256);
    const float independent = Access::vcaReduction(dsp, 1);
    dsp.setStereoLink(100.0f);
    // One frame cannot reach the read tap 33 samples back in the history.
    dsp.processBlock(input, output, 2, 1);
    const float relinked = Access::vcaReduction(dsp, 1);
    std::printf("VCA link history: linked %.6g / %.6g, independent %.6g, relinked %.6g dB\n",
                linked, partner, independent, relinked);
    require(linked < -1.0f && linked == partner && independent > -0.1f && relinked > -0.1f
            && Access::vcaReduction(dsp, 0) < -1.0f,
            "VCA shares fully linked gain but preserves independent histories when relinked");
}

void testVcaDetectorAlignment()
{
    // Same equal-RMS 50 Hz / 10% duty carrier as the live VCA compressor campaign.
    // Disabling oversampling is the control experiment: it removes the
    // upsampling delay without changing the native RMS detector law.
    double worstSpread = 0.0, worstReferenceError = 0.0;
    double worstResetResidual = 0.0;
    bool activeAndFinite = true;
    for (const int rate : {44100, 48000, 96000})
        for (const int channels : {1, 2})
        {
            std::array<double, 3> reduction{};
            for (int os = 0; os < 3; ++os)
            {
                constexpr int block = 127;
                MultiCompDSP unity, compressed;
                for (auto* dsp : {&unity, &compressed})
                {
                    dsp->setMode(static_cast<int>(duskaudio::MultiCompMode::VCA));
                    dsp->setOversampling(os);
                    dsp->setParameter(MultiCompDSP::Parameter::VcaThreshold, -27.0f);
                    dsp->setParameter(MultiCompDSP::Parameter::VcaOutput, 0.0f);
                    dsp->setParameter(MultiCompDSP::Parameter::NoiseEnable, 0.0f);
                    dsp->prepare(rate, block);
                }
                unity.setParameter(MultiCompDSP::Parameter::VcaRatio, 0.0f);
                compressed.setParameter(MultiCompDSP::Parameter::VcaRatio, 50.4944f);
                std::array<float, block> input{}, u0{}, u1{}, c0{}, c1{};
                std::array<float, block> freshStart{};
                const float* in[] = {input.data(), input.data()};
                float* u[] = {u0.data(), u1.data()};
                float* c[] = {c0.data(), c1.data()};
                double unityPower = 0.0, compressedPower = 0.0;
                const auto fillInput = [&](int start, int count) {
                    for (int i = 0; i < count; ++i)
                    {
                        const double time = static_cast<double>(start + i) / rate;
                        const bool on = std::fmod(time * 50.0, 1.0) < 0.10;
                        input[i] = on ? static_cast<float>(std::sqrt(0.2)
                            * std::sin(2.0 * 3.141592653589793 * 1000.0 * time)) : 0.0f;
                    }
                };
                for (int start = 0; start < 4 * rate; start += block)
                {
                    const int count = std::min(block, 4 * rate - start);
                    fillInput(start, count);
                    unity.processBlock(in, u, channels, count);
                    compressed.processBlock(in, c, channels, count);
                    if (start == 0) freshStart = c0;
                    for (int i = 0; i < count; ++i)
                        if (start + i >= 3 * rate)
                        {
                            unityPower += static_cast<double>(u0[i]) * u0[i];
                            compressedPower += static_cast<double>(c0[i]) * c0[i];
                        }
                }
                activeAndFinite = activeAndFinite
                    && unityPower > 1.0 && compressedPower > 0.1
                    && std::isfinite(unityPower) && std::isfinite(compressedPower);
                reduction[os] = 10.0 * std::log10(unityPower / compressedPower);
                worstReferenceError = std::max(worstReferenceError,
                    std::abs(reduction[os] - 7.60));
                compressed.reset();
                fillInput(0, block);
                compressed.processBlock(in, c, channels, block);
                for (int i = 0; i < block; ++i)
                    worstResetResidual = std::max(worstResetResidual,
                        std::abs(static_cast<double>(freshStart[i]) - c0[i]));
            }
            const double spread = *std::max_element(reduction.begin(), reduction.end())
                - *std::min_element(reduction.begin(), reduction.end());
            worstSpread = std::max(worstSpread, spread);
            std::printf("VCA detector alignment %d Hz %d ch: 1x/2x/4x %.6f/%.6f/%.6f dB, spread %.6f dB\n",
                rate, channels, reduction[0], reduction[1], reduction[2], spread);
        }
    std::printf("VCA detector alignment: worst spread %.6f dB, reference error %.6f dB, reset residual %.9f\n",
        worstSpread, worstReferenceError, worstResetResidual);
    require(activeAndFinite && worstSpread < 0.015,
        "VCA detector follows the same audio time at every oversampling factor");
    requireParity(worstReferenceError < 0.05,
        "VCA detector reads the reference burst level at every oversampling factor");
    require(worstResetResidual == 0.0,
        "VCA reset clears detector alignment history as well as RMS charge");
}

// Fresh reference VCA compressor unity-compression captures (2026-09-07): output is
// linear through +20 dB gain, including a 9.888659 peak at -0.1 dBFS input.
// The former +/-2 clamp lost 11.260670 dB RMS on that row. Use output energy
// and matched gain-off controls so the test cannot pass on silent output.
void testVcaOutputHeadroom()
{
    constexpr int blockSize = 512;
    double worstGain = 0.0, worstAbsolute = 0.0;
    for (double rate : {44100.0, 48000.0, 96000.0})
        for (int channels : {1, 2})
            for (float levelDb : {-24.0f, -12.0f, -6.0f, -0.1f})
            {
                double outputDb[2]{};
                for (int gainIndex = 0; gainIndex < 2; ++gainIndex)
                {
                    MultiCompDSP dsp;
                    dsp.setMode(static_cast<int>(duskaudio::MultiCompMode::VCA));
                    dsp.setParameter(MultiCompDSP::Parameter::NoiseEnable, 0.0f);
                    dsp.setParameter(MultiCompDSP::Parameter::VcaRatio, 0.0f);
                    dsp.setParameter(MultiCompDSP::Parameter::VcaOutput, gainIndex * 20.0f);
                    dsp.prepare(rate, blockSize);
                    std::array<float, blockSize> input{}, left{}, right{};
                    const float* inputs[] = {input.data(), input.data()};
                    float* outputs[] = {left.data(), right.data()};
                    const int samples = static_cast<int>(rate * 2.0);
                    double sum = 0.0;
                    int count = 0;
                    for (int start = 0; start < samples; start += blockSize)
                    {
                        const int n = std::min(blockSize, samples - start);
                        for (int i = 0; i < n; ++i)
                            input[static_cast<size_t>(i)] = duskaudio::decibelsToGain(levelDb)
                                * static_cast<float>(std::sin(2.0 * 3.14159265358979323846
                                    * 1000.0 * (start + i) / rate));
                        dsp.processBlock(inputs, outputs, channels, n);
                        for (int i = 0; i < n; ++i)
                            if (start + i >= static_cast<int>(rate))
                            {
                                const double sample = left[static_cast<size_t>(i)];
                                sum += sample * sample;
                                ++count;
                            }
                    }
                    outputDb[gainIndex] = 10.0 * std::log10(std::max(sum / count, 1.0e-30));
                }
                const double gainError = outputDb[1] - outputDb[0] - 20.0;
                // The reference's gain-off RMS is input peak -3.007360 dB;
                // its small fixed gain offset is included in the absolute gate.
                const double absoluteError = outputDb[1] - (levelDb + 20.0 - 3.007360);
                worstGain = std::max(worstGain, std::abs(gainError));
                worstAbsolute = std::max(worstAbsolute, std::abs(absoluteError));
                if (!std::isfinite(gainError) || !std::isfinite(absoluteError))
                    worstGain = worstAbsolute = std::numeric_limits<double>::infinity();
                std::printf("VCA headroom: %.0f Hz %d ch input %+.1f dBFS "
                            "output %.6f dBFS gain error %+.6f absolute error %+.6f dB\n",
                            rate, channels, static_cast<double>(levelDb), outputDb[1],
                            gainError, absoluteError);
            }
    require(worstGain < 0.01, "VCA output stays linear through +20 dB of gain");
    requireParity(worstAbsolute < 0.01, "VCA preserves the reference VCA output headroom at +20 dB gain");
}

// DRIVE's HARD curve: past full scale its knee fell again, and a peak over it came out quieter than one at it.
void testHardDriveIsMonotonic()
{
    double fall = 0.0;
    for (int amount = 1; amount <= 100; ++amount)
        for (const float sign : {1.0f, -1.0f})
        {
            float highest = 0.0f;
            for (int i = 0; i <= 4000; ++i)
            {
                const float y = sign * duskaudio::applyCoreDistortion(sign * static_cast<float>(i) * 0.001f,
                    duskaudio::DistortionType::Hard, static_cast<float>(amount) * 0.01f);
                fall = std::max(fall, static_cast<double>(highest - y));
                highest = std::max(highest, y);
            }
        }
    std::printf("DRIVE HARD: the output falls by %.4f at most as the input rises to 4\n", fall);
    require(fall < 1.0e-6, "DRIVE HARD never falls as its input rises");
}

// DIGITAL and MULTIBAND with nothing to compress: a gain and no more, on a signal over full scale and on one brought
// there by OUTPUT. Digital clipped at +6 dBFS and Multiband limited from +3.5 dBFS (23 % distortion here).
void testCleanModesKeepTheirHeadroom()
{
    using P = MultiCompDSP::Parameter;
    constexpr int kBlock = 256;
    constexpr double rate = 48000.0, hz = 1000.0, pi = 3.14159265358979323846, outDb = 12.0;
    for (const auto mode : {duskaudio::MultiCompMode::Digital, duskaudio::MultiCompMode::Multiband})
        for (const float outputDb : {0.0f, 18.0f})
        {
            MultiCompDSP dsp;
            dsp.setMode(static_cast<int>(mode));
            dsp.setParameter(P::DigitalRatio, 1.0f);
            dsp.setParameter(P::DigitalOutput, outputDb);
            dsp.setParameter(P::MbOutput, outputDb);
            for (int band = 0; band < duskaudio::kMultiCompBands; ++band)
                dsp.setMultibandParameter(band, MultiCompDSP::MultibandParameter::Ratio, 1.0f);
            dsp.prepare(rate, kBlock);
            const double amplitude = std::pow(10.0, (outDb - outputDb) / 20.0);
            const int from = 24000, count = 48000;
            std::array<float, kBlock> input{}, left{}, right{};
            const float* in[] = {input.data(), input.data()};
            float* out[] = {left.data(), right.data()};
            double re = 0.0, im = 0.0, power = 0.0;
            for (int start = 0; start < from + count; start += kBlock)
            {
                for (int i = 0; i < kBlock; ++i)
                    input[static_cast<size_t>(i)] = static_cast<float>(amplitude * std::sin(2.0 * pi * hz * (start + i) / rate));
                dsp.processBlock(in, out, 2, kBlock);
                for (int i = 0; i < kBlock; ++i)
                {
                    if (start + i < from || start + i >= from + count) continue;
                    const double phase = 2.0 * pi * hz * (start + i) / rate, y = left[static_cast<size_t>(i)];
                    re += y * std::cos(phase);
                    im += y * std::sin(phase);
                    power += y * y;
                }
            }
            const double tone = 2.0 * (re * re + im * im) / count;   // the fundamental's share of `power`
            const double level = 10.0 * std::log10(2.0 * power / count);
            const double distortion = 100.0 * std::sqrt(std::max(0.0, power - tone) / tone);
            std::printf("headroom, mode %d at 1:1, OUTPUT %+.0f dB: %+.3f dBFS (want %+.0f), distortion %.3f %%\n",
                        static_cast<int>(mode), static_cast<double>(outputDb), level, outDb, distortion);
            require(std::abs(level - outDb) < 0.05 && distortion < 0.1,
                    "DIGITAL and MULTIBAND leave a signal over full scale clean");
        }
}

void testPublishedGainReductionRange()
{
    MultiCompDSP dsp;
    dsp.setMode(static_cast<int>(duskaudio::MultiCompMode::Digital));
    dsp.setParameter(MultiCompDSP::Parameter::DigitalThreshold, -60.0f);
    dsp.setParameter(MultiCompDSP::Parameter::DigitalRatio, 100.0f);
    dsp.setParameter(MultiCompDSP::Parameter::DigitalKnee, 0.0f);
    dsp.setParameter(MultiCompDSP::Parameter::DigitalAttack, 0.01f);
    dsp.setParameter(MultiCompDSP::Parameter::DigitalRelease, 5000.0f);
    dsp.prepare(48000.0, 256);
    std::array<float, 256> input{}, output{};
    input.fill(2.0f);
    const float* inputs[] = {input.data()};
    float* outputs[] = {output.data()};
    for (int block = 0; block < 40; ++block) dsp.processBlock(inputs, outputs, 1, 256);
    const float reduction = dsp.getGainReduction();
    std::printf("published GR range: deep-compression reading %.9g dB\n", reduction);
    require(reduction >= -60.0f && reduction <= 0.0f,
            "published gain reduction stays inside its declared -60..0 dB range");
}

std::string sourceSection(const std::string& source, const char* begin, const char* end)
{
    const size_t first = source.find(begin);
    const size_t last = source.find(end, first == std::string::npos ? 0 : first + 1);
    require(first != std::string::npos && last != std::string::npos && last > first,
            "DSP source snapshot section exists");
    return source.substr(first, last - first);
}

size_t occurrenceCount(const std::string& text, const char* needle)
{
    size_t count = 0;
    for (size_t at = 0; (at = text.find(needle, at)) != std::string::npos; at += std::strlen(needle))
        ++count;
    return count;
}

std::string multiCompDspSource()
{
    std::string sourcePath = __FILE__;
    std::replace(sourcePath.begin(), sourcePath.end(), '\\', '/');
    const std::string suffix = "tests/MultiCompCoreTests.cpp";
    const size_t suffixPosition = sourcePath.rfind(suffix);
    require(suffixPosition != std::string::npos, "core-test source path is recognisable");
    sourcePath.replace(suffixPosition, suffix.size(), "MultiCompDSP.cpp");
    std::ifstream input(sourcePath);
    require(input.good(), "MultiCompDSP source is available to structural regression");
    std::ostringstream contents;
    contents << input.rdbuf();
    return contents.str();
}

void requireMultibandOutputSnapshotIsSingleLoad()
{
    // Loaded in outputKnobDb() alone, which processRange() calls once, ahead of either channel.
    const std::string source = multiCompDspSource();
    require(occurrenceCount(source, "params.mbOutput.load") == 1 && occurrenceCount(source, "outputKnobDb(mode)") == 1,
            "multiband output gain is loaded exactly once per block");
}

void testAtomicControlSnapshotsAreSingleLoad()
{
    const std::string source = multiCompDspSource();

    const std::string prepare = sourceSection(source, "void MultiCompDSP::prepare(",
                                               "void MultiCompDSP::reset(");
    const std::string block = sourceSection(source, "void MultiCompDSP::processBlockExternal(",
                                             "void MultiCompDSP::processLatencyHistory(");
    const std::string range = sourceSection(source, "void MultiCompDSP::processRange(",
                                             "void MultiCompDSP::processMultiband(");
    const std::string lookahead = sourceSection(source, "void MultiCompDSP::prepareLookahead(",
                                                 "void MultiCompDSP::syncModeParameters(");
    require(occurrenceCount(prepare, " = requestedConfig(") == 1, "prepare snapshots its configuration exactly once");
    // What a switch holds while it fades out (SwitchConfig) is read in one place, once a block, and nowhere else: a
    // stage that read its parameter itself would take the new value under the old audio.
    const std::string config = sourceSection(source, "MultiCompDSP::SwitchConfig MultiCompDSP::requestedConfig(",
                                             "unsigned MultiCompDSP::multibandButtons(");
    const std::string multiband = sourceSection(source, "void MultiCompDSP::processMultiband(",
                                                "std::array<float, 3> MultiCompDSP::crossoverTargets(");
    require(occurrenceCount(block, " = requestedConfig(nCh);") == 1, "audio block snapshots its configuration exactly once");
    bool readOnce = true, readElsewhere = false;
    for (const char* load : {"params.oversampling.load", "params.globalLookahead.load", "params.digitalLookahead.load",
                             "params.stereoLinkMode.load", "params.distortion.load", "params.distortionAmount.load",
                             "params.fetRatio.load", "params.fetCurve.load", "multibandButtons()"})
    {
        readOnce = readOnce && occurrenceCount(config, load) == 1;
        for (const std::string* section : {&prepare, &block, &range, &lookahead, &multiband})
            readElsewhere = readElsewhere || occurrenceCount(*section, load) != 0;
    }
    for (const char* load : {"params.mbEnabled", "params.mbSolo", "params.mbBypass"})
        for (const std::string* section : {&prepare, &block, &range, &lookahead, &multiband})
            readElsewhere = readElsewhere || occurrenceCount(*section, load) != 0;
    require(readOnce, "the configuration reads each of its parameters exactly once");
    require(!readElsewhere, "prepare and processing consume the configuration without atomic re-reads");
    std::puts("atomic snapshots: what a switch holds is loaded once per block, in requestedConfig()");
}

// Studio VCA against the reference studio VCA compressor's sample-accurate square-wave traces
// (MultiCompStudioVcaFixtures.hpp). The reference is a zero-latency digital gain; the core runs the mode at the host
// rate (audioFactorForMode() gives 1) behind the anti-alias stage's common latency, so the gain the core applied to
// input sample i is output[i + latency] / input[i]. These are gate assertions (require): the mode is the reference's
// measured laws (MultiCompStudioVcaLaw.hpp), and the rows are read from the probes those laws were measured on, so
// each bound is on the difference from the native reading at the same sample (the statics: the same 50 ms window).
constexpr int kStudioVcaSamplesPerMs = static_cast<int>(studioVcaFixtures::kSampleRate) / 1000;

struct StudioVcaSetting
{
    float thresholdDb = -40.0f, ratio = 50.0f, attackMs = 0.1805f, releaseMs = 100.0f;
    bool autoRelease = false;
    int oversampling = kOversampling2xSetting;
};

struct StudioVcaRender
{
    std::vector<float> left, right;
    int latency = 0;
};

// The probe's stimulus: a 100 Hz square at 48 kHz, positive while (n mod 480) < 240, through `steps` (each length
// truncated to whole samples, as the probe does), cut to `length` samples. Matches the probe's WAV files bit for bit
// (compared on macOS).
std::vector<float> studioVcaSquare(const studioVcaFixtures::Step* steps, size_t count, size_t length)
{
    std::vector<float> x;
    x.reserve(length);
    for (size_t s = 0; s < count && x.size() < length; ++s)
    {
        const float level = static_cast<float>(std::pow(10.0, steps[s].dbfs / 20.0));
        const size_t samples = static_cast<size_t>(steps[s].seconds * studioVcaFixtures::kSampleRate);
        for (size_t k = 0; k < samples && x.size() < length; ++k)
            x.push_back(x.size() % studioVcaFixtures::kSquarePeriod < studioVcaFixtures::kSquarePeriod / 2
                            ? level : -level);
    }
    requireStructure(x.size() == length, "Studio VCA stimulus sequence covers the render");
    return x;
}

template <size_t N>
std::vector<float> studioVcaSquare(const std::array<studioVcaFixtures::Step, N>& steps, size_t length)
{
    return studioVcaSquare(steps.data(), N, length);
}

// The first sample of step `index` of a sequence.
template <size_t N>
int studioVcaStepStart(const std::array<studioVcaFixtures::Step, N>& steps, int index)
{
    size_t start = 0;
    for (int s = 0; s < index; ++s)
        start += static_cast<size_t>(steps[static_cast<size_t>(s)].seconds * studioVcaFixtures::kSampleRate);
    return static_cast<int>(start);
}

StudioVcaRender renderStudioVca(const StudioVcaSetting& setting, const std::vector<float>& left,
                                const std::vector<float>& right)
{
    MultiCompDSP dsp;
    dsp.setMode(static_cast<int>(duskaudio::MultiCompMode::StudioVCA));
    dsp.setOversampling(setting.oversampling);
    dsp.setMix(100.0f);
    dsp.setStereoLink(100.0f);
    dsp.setParameter(MultiCompDSP::Parameter::NoiseEnable, 0.0f);
    dsp.setParameter(MultiCompDSP::Parameter::StudioVcaThreshold, setting.thresholdDb);
    dsp.setParameter(MultiCompDSP::Parameter::StudioVcaRatio, setting.ratio);
    dsp.setParameter(MultiCompDSP::Parameter::StudioVcaAttack, setting.attackMs);
    dsp.setParameter(MultiCompDSP::Parameter::StudioVcaRelease, setting.releaseMs);
    dsp.setParameter(MultiCompDSP::Parameter::StudioVcaOutput, 0.0f);
    dsp.setParameter(MultiCompDSP::Parameter::StudioVcaInput, 0.0f);
    dsp.setParameter(MultiCompDSP::Parameter::StudioVcaAutoRelease, setting.autoRelease ? 1.0f : 0.0f);
    constexpr int block = 512;
    dsp.prepare(studioVcaFixtures::kSampleRate, block);
    StudioVcaRender render;
    render.latency = dsp.getLatencySamples();
    render.left.assign(left.size(), 0.0f);
    render.right.assign(right.size(), 0.0f);
    for (size_t start = 0; start < left.size(); start += block)
    {
        const int count = static_cast<int>(std::min<size_t>(block, left.size() - start));
        const float* in[] = {left.data() + start, right.data() + start};
        float* out[] = {render.left.data() + start, render.right.data() + start};
        dsp.processBlock(in, out, 2, count);
    }
    return render;
}

// The gain (dB) the core applied to input sample i: the output `latency` samples later over the input.
double studioVcaGainDb(const std::vector<float>& input, const std::vector<float>& output, int latency, int i)
{
    requireStructure(i >= 0 && static_cast<size_t>(i + latency) < output.size()
                         && input[static_cast<size_t>(i)] != 0.0f,
                     "Studio VCA gain is read inside the render, on a non-zero input sample");
    return 20.0 * std::log10(std::abs(static_cast<double>(output[static_cast<size_t>(i + latency)])
                                      / static_cast<double>(input[static_cast<size_t>(i)])));
}

// (a) Static law: the probe's staircase at threshold -50 dBFS, attack 0.1805 ms, release 100 ms, Auto off, make-up 0,
// 2x oversampling; each step read as the mean gain of its last 50 ms, as the probe reads it. Within 0.02 dB of the
// native reading at ratio 1.5, 3 and 50 (knob 0, .4, 1) and 5 dB under, at, 10 and 30 dB over threshold.
void testStudioVcaStaticsMatchReference()
{
    namespace fx = studioVcaFixtures;
    const size_t stepSamples = static_cast<size_t>(fx::kStaircaseStepSeconds * fx::kSampleRate);
    std::vector<fx::Step> staircase;
    for (int k = 0; k <= 70; ++k)
        staircase.push_back({fx::kStaircaseFirstDbfs + k, fx::kStaircaseStepSeconds});
    const std::vector<float> input = studioVcaSquare(staircase.data(), staircase.size(),
                                                     staircase.size() * stepSamples);
    double worst = 0.0;
    for (size_t first = 0; first < fx::statics.size(); first += 4)
    {
        StudioVcaSetting setting;
        setting.thresholdDb = static_cast<float>(fx::kStaticsThresholdDb);
        setting.ratio = static_cast<float>(fx::statics[first].ratio);
        const StudioVcaRender render = renderStudioVca(setting, input, input);
        for (size_t row = first; row < first + 4; ++row)
        {
            const fx::StaticPoint& point = fx::statics[row];
            requireStructure(point.ratio == fx::statics[first].ratio, "Studio VCA statics rows come four per ratio");
            const int step = static_cast<int>(std::lround(point.inputDbfs - fx::kStaircaseFirstDbfs));
            const int end = static_cast<int>(static_cast<size_t>(step + 1) * stepSamples);
            double sum = 0.0;
            for (int i = end - fx::kStaticsReadSamples; i < end; ++i)
                sum += studioVcaGainDb(input, render.left, render.latency, i);
            const double gain = sum / fx::kStaticsReadSamples;
            worst = std::max(worst, std::abs(gain - point.gainDb));
            std::printf("Studio VCA static: ratio %4.1f (knob %.2f) %+5.1f dBFS (%+5.1f over) gain %+.5f dB, "
                        "native %+.5f, error %+.5f\n", point.ratio, point.knob, point.inputDbfs,
                        point.inputDbfs - fx::kStaticsThresholdDb, gain, point.gainDb, gain - point.gainDb);
            require(std::abs(gain - point.gainDb) <= 0.02,
                    "Studio VCA static gain is within 0.02 dB of the reference studio VCA compressor");
        }
    }
    std::printf("Studio VCA statics: worst error %.5f dB (bound 0.02)\n", worst);
}

// One trace comparison: the core's gain at each row's sample within `bound` dB of the native reading there.
template <size_t N>
void requireStudioVcaTrace(const char* name, const std::vector<float>& input, const StudioVcaRender& render,
                           int event, const std::array<studioVcaFixtures::TracePoint, N>& trace, double bound,
                           const char* message)
{
    for (const auto& point : trace)
    {
        requireStructure(point.sample == event + point.msAfter * kStudioVcaSamplesPerMs,
                         "Studio VCA trace row sits at its event + ms");
        const double gain = studioVcaGainDb(input, render.left, render.latency, point.sample);
        std::printf("Studio VCA %s: %4d ms after the event gain %+.5f dB, native %+.5f, error %+.5f (bound %.2f)\n",
                    name, point.msAfter, gain, point.gainDb, gain - point.gainDb, bound);
        require(std::abs(gain - point.gainDb) <= bound, message);
    }
}

// (b) Fixed release, 1 s: the -10 -> -40 dBFS step at threshold -40, ratio 50, attack 0.1805 ms, Auto off. Within
// 0.05 dB of the native trace 50, 300 and 900 ms into the release.
void testStudioVcaFixedReleaseMatchesReference()
{
    namespace fx = studioVcaFixtures;
    const int event = studioVcaStepStart(fx::releaseSequence, fx::kReleaseEventStep);
    const std::vector<float> input = studioVcaSquare(fx::releaseSequence,
                                                     static_cast<size_t>(event + 1000 * kStudioVcaSamplesPerMs));
    StudioVcaSetting setting;
    setting.thresholdDb = static_cast<float>(fx::kReleaseThresholdDb);
    setting.releaseMs = static_cast<float>(fx::kReleaseSeconds * 1000.0);
    const StudioVcaRender render = renderStudioVca(setting, input, input);
    requireStudioVcaTrace("release 1 s", input, render, event, fx::releaseTrace, 0.05,
                          "Studio VCA fixed release follows the reference trace within 0.05 dB");
}

// (c) Attack 35.431 ms (the reference's attack knob at .75): the -40 -> -10 dBFS step at threshold -40, ratio 50,
// release 100 ms, Auto off. Within 0.05 dB of the native trace 10, 36 and 100 ms into the attack.
void testStudioVcaAttackMatchesReference()
{
    namespace fx = studioVcaFixtures;
    const int event = studioVcaStepStart(fx::attackSequence, fx::kAttackEventStep);
    const std::vector<float> input = studioVcaSquare(fx::attackSequence,
                                                     static_cast<size_t>(event + 200 * kStudioVcaSamplesPerMs));
    StudioVcaSetting setting;
    setting.thresholdDb = static_cast<float>(fx::kAttackThresholdDb);
    setting.attackMs = static_cast<float>(fx::kAttackKnobMs);
    setting.releaseMs = static_cast<float>(fx::kAttackReleaseSeconds * 1000.0);
    const StudioVcaRender render = renderStudioVca(setting, input, input);
    requireStudioVcaTrace("attack 35.431 ms", input, render, event, fx::attackTrace, 0.05,
                          "Studio VCA attack follows the reference trace within 0.05 dB");
}

// (d) Auto Release: -10 dBFS bursts on a -40 dBFS bed at threshold -40, ratio 50, attack 0.1805 ms. The recovery after
// the 10 ms and the 3 s burst within 0.3 dB of the native trace 100, 600 and 1200 ms after each burst ends.
void testStudioVcaAutoReleaseMatchesReference()
{
    namespace fx = studioVcaFixtures;
    const int shortEnd = studioVcaStepStart(fx::autoSequence, fx::kAutoShortBurstEndStep);
    const int longEnd = studioVcaStepStart(fx::autoSequence, fx::kAutoLongBurstEndStep);
    const std::vector<float> input = studioVcaSquare(fx::autoSequence,
                                                     static_cast<size_t>(longEnd + 1300 * kStudioVcaSamplesPerMs));
    StudioVcaSetting setting;
    setting.thresholdDb = static_cast<float>(fx::kAutoThresholdDb);
    setting.releaseMs = 1000.0f;
    setting.autoRelease = true;
    const StudioVcaRender render = renderStudioVca(setting, input, input);
    requireStudioVcaTrace("Auto after 10 ms burst", input, render, shortEnd, fx::autoAfterShortBurst, 0.3,
                          "Studio VCA Auto Release recovers from a 10 ms burst within 0.3 dB of the reference");
    requireStudioVcaTrace("Auto after 3 s burst", input, render, longEnd, fx::autoAfterLongBurst, 0.3,
                          "Studio VCA Auto Release recovers from a 3 s burst within 0.3 dB of the reference");
}

// (e) Linked detector: the reference detects the louder channel's peak and applies one gain to both. At Stereo Link
// 100 % a channel 40 dB under the other (on its own at most -50 dBFS, 10 dB under the threshold, where the static law
// is still 0 dB) takes the loud channel's gain on every sample within 0.01 dB, through an attack, a hold and a release
// (threshold -40, ratio 50, attack 0.1805 ms, release 100 ms); either way round.
void testStudioVcaLinkedDetectorSharesGain()
{
    namespace fx = studioVcaFixtures;
    // The attack sequence's first 2.5 s: 1 s at -40 dBFS, 1 s at -10 dBFS, 0.5 s back at -40 dBFS.
    const int holdEnd = studioVcaStepStart(fx::attackSequence, 2);
    const std::vector<float> loud = studioVcaSquare(fx::attackSequence,
                                                    static_cast<size_t>(holdEnd + 500 * kStudioVcaSamplesPerMs));
    std::vector<float> quiet(loud.size());
    const float quietScale = static_cast<float>(std::pow(10.0, -40.0 / 20.0));
    for (size_t i = 0; i < loud.size(); ++i) quiet[i] = loud[i] * quietScale;
    for (const bool loudLeft : {true, false})
    {
        StudioVcaSetting setting;
        const StudioVcaRender render = loudLeft ? renderStudioVca(setting, loud, quiet)
                                                : renderStudioVca(setting, quiet, loud);
        const std::vector<float>& loudOut = loudLeft ? render.left : render.right;
        const std::vector<float>& quietOut = loudLeft ? render.right : render.left;
        double worst = 0.0, deepest = 0.0;
        for (int i = 0; i + render.latency < static_cast<int>(loud.size()); ++i)
        {
            const double loudGain = studioVcaGainDb(loud, loudOut, render.latency, i);
            deepest = std::min(deepest, loudGain);
            worst = std::max(worst, std::abs(studioVcaGainDb(quiet, quietOut, render.latency, i) - loudGain));
        }
        std::printf("Studio VCA link: loud %s, deepest gain %+.4f dB, quiet channel's worst difference %.6f dB\n",
                    loudLeft ? "left" : "right", deepest, worst);
        // The depth keeps the comparison from passing on two uncompressed channels.
        require(deepest < -25.0 && worst <= 0.01,
                "Studio VCA linked detector applies the loud channel's gain reduction to the quiet one");
    }
}

// (e2) Mid-Side with an external key: processBlock encodes the audio into mid and side, and the external key must be
// encoded the same way. A pure-side programme (L = -R at -50 dBFS, under the threshold) keyed by a loud pure-mid
// sidechain (L = R at -10 dBFS): the mid detector hears the key, the side detector hears nothing, so the side audio
// passes untouched (within 0.01 dB). A side detector reading the key's right channel would duck it by some 35 dB.
// And the key is heard: the mid reduces by some 30 dB (the meter must read at least 20), where an ignored or silent
// key would leave the side untouched too.
void testStudioVcaMidSideEncodesExternalKey()
{
    namespace fx = studioVcaFixtures;
    MultiCompDSP dsp;
    dsp.setMode(static_cast<int>(duskaudio::MultiCompMode::StudioVCA));
    dsp.setOversampling(kOversampling2xSetting);
    dsp.setMix(100.0f);
    dsp.setStereoLink(100.0f);
    dsp.setParameter(MultiCompDSP::Parameter::StereoLinkMode, 1.0f);   // Mid-Side
    dsp.setExternalSidechain(true);
    dsp.setParameter(MultiCompDSP::Parameter::NoiseEnable, 0.0f);
    dsp.setParameter(MultiCompDSP::Parameter::StudioVcaThreshold, -40.0f);
    dsp.setParameter(MultiCompDSP::Parameter::StudioVcaRatio, 50.0f);
    dsp.setParameter(MultiCompDSP::Parameter::StudioVcaAttack, 0.1805f);
    dsp.setParameter(MultiCompDSP::Parameter::StudioVcaRelease, 100.0f);
    dsp.setParameter(MultiCompDSP::Parameter::StudioVcaAutoRelease, 0.0f);
    constexpr int block = 512;
    dsp.prepare(fx::kSampleRate, block);
    const int latency = dsp.getLatencySamples();
    const size_t length = static_cast<size_t>(fx::kSampleRate);   // 1 s
    const float quiet = static_cast<float>(std::pow(10.0, -50.0 / 20.0));
    const float loud = static_cast<float>(std::pow(10.0, -10.0 / 20.0));
    std::vector<float> left(length), right(length), key(length), outLeft(length), outRight(length);
    for (size_t i = 0; i < length; ++i)
    {
        const bool high = i % fx::kSquarePeriod < fx::kSquarePeriod / 2;
        left[i] = high ? quiet : -quiet;
        right[i] = -left[i];
        key[i] = high ? loud : -loud;
    }
    for (size_t start = 0; start < length; start += block)
    {
        const int count = static_cast<int>(std::min<size_t>(block, length - start));
        const float* in[] = {left.data() + start, right.data() + start};
        const float* sc[] = {key.data() + start, key.data() + start};
        float* out[] = {outLeft.data() + start, outRight.data() + start};
        dsp.processBlockExternal(in, sc, out, 2, count);
    }
    double worst = 0.0;
    for (int i = static_cast<int>(length) / 2; i + latency < static_cast<int>(length); ++i)
        worst = std::max({worst, std::abs(studioVcaGainDb(left, outLeft, latency, i)),
                          std::abs(studioVcaGainDb(right, outRight, latency, i))});
    const float keyedReduction = dsp.getGainReduction();
    std::printf("Studio VCA Mid-Side external key: side programme's worst gain change %.6f dB, mid reduction "
                "%.2f dB\n", worst, keyedReduction);
    require(worst <= 0.01, "Studio VCA in Mid-Side encodes the external key: a mid-only key leaves the side alone");
    require(keyedReduction <= -20.0f, "Studio VCA in Mid-Side hears the external key on the mid");
}

// (f) Host rate: the reference has no oversampling, and the mode runs at the host rate at every Oversampling
// setting, so 1x, 2x and 4x render the same samples at the same latency, bit for bit. A stereo programme through an
// attack, a hold and an Auto release, the channels 6 dB apart (threshold -40, ratio 3, attack 7.375 ms, Auto on).
// And nothing filters between the input and its gain:
// over the last period of a settled square every sample carries the same gain (within 1e-4 dB), where an
// anti-alias filter would ring at each edge.
void testStudioVcaRunsAtHostRate()
{
    namespace fx = studioVcaFixtures;
    // The attack sequence's first 2.5 s: 1 s at -40 dBFS, 1 s at -10 dBFS, 0.5 s back at -40 dBFS.
    const int holdEnd = studioVcaStepStart(fx::attackSequence, 2);
    const std::vector<float> left = studioVcaSquare(fx::attackSequence,
                                                    static_cast<size_t>(holdEnd + 500 * kStudioVcaSamplesPerMs));
    std::vector<float> right(left.size());
    const float rightScale = static_cast<float>(std::pow(10.0, -6.0 / 20.0));
    for (size_t i = 0; i < left.size(); ++i) right[i] = left[i] * rightScale;
    StudioVcaSetting setting;
    setting.ratio = 3.0f;
    setting.attackMs = 7.375f;
    setting.releaseMs = 1000.0f;
    setting.autoRelease = true;
    std::array<StudioVcaRender, 3> renders;
    for (int os = kOversamplingOffSetting; os <= kOversampling4xSetting; ++os)
    {
        setting.oversampling = os;
        renders[static_cast<size_t>(os)] = renderStudioVca(setting, left, right);
    }
    bool identical = true;
    for (int os = kOversampling2xSetting; os <= kOversampling4xSetting; ++os)
    {
        const StudioVcaRender& render = renders[static_cast<size_t>(os)];
        const bool sameLeft = std::memcmp(render.left.data(), renders[0].left.data(),
                                          render.left.size() * sizeof(float)) == 0;
        const bool sameRight = std::memcmp(render.right.data(), renders[0].right.data(),
                                           render.right.size() * sizeof(float)) == 0;
        std::printf("Studio VCA host rate: setting %d latency %d (off: %d), samples bit-identical to off: %s\n", os,
                    render.latency, renders[0].latency, sameLeft && sameRight ? "yes" : "no");
        identical = identical && render.latency == renders[0].latency && sameLeft && sameRight;
    }
    require(identical, "Studio VCA renders the same samples at the same latency at every Oversampling setting");
    // The last period of the 1 s hold at -10 dBFS, at the default 2x setting.
    const StudioVcaRender& twice = renders[static_cast<size_t>(kOversampling2xSetting)];
    double spread = 0.0;
    for (const bool useLeft : {true, false})
    {
        const std::vector<float>& in = useLeft ? left : right;
        const std::vector<float>& out = useLeft ? twice.left : twice.right;
        double lowest = std::numeric_limits<double>::infinity(), highest = -lowest;
        for (int i = holdEnd - fx::kSquarePeriod; i < holdEnd; ++i)
        {
            const double gain = studioVcaGainDb(in, out, twice.latency, i);
            lowest = std::min(lowest, gain);
            highest = std::max(highest, gain);
        }
        spread = std::max(spread, highest - lowest);
    }
    std::printf("Studio VCA host rate: settled square, per-sample gain spread over one period %.3g dB\n", spread);
    require(spread <= 1.0e-4, "Studio VCA applies one gain per input sample, with no filter between");
}

// Report-only: every test that compares against measured reference data, and
// the mixed tests whose reference assertions use requireParity().
void testFetBlueReleasesWithoutDeepening();   // FET BLUE's tests follow below

static void runOptoParity()
{
    testOptoMeasuredGainTaper();
    testOptoMeasuredOutputCeiling();
    testVcaSidechainTiltEngagementLifecycle();
    testVcaLawOnsetGates();
    testVcaLawOutputVoicing();
    testOptoShortEventRelease();
    testOptoHalfCycleRecovery();
    testOptoHighDrivePolarity();
    testOptoShortEventCharge();
    require(reportOptoAdjacentLobePolarity(),
            "Opto adjacent-lobe polarity follows the reference at event end and through recovery");
    testOptoCrestSweep();
    testOptoBroadbandStaticLaw();
    testOptoBurstRateSweep();
    testOptoPluginLevelReferencePoints();
    testOptoDetectorFrequencyWeighting();
    testOptoReferenceOutputMemory();
    testOptoDenseProgrammeParity();
    testOptoLimitDynamics();
    testOptoMeasuredOnsets();
    testOptoLightReductionHarmonics();
    testOptoThresholdOnlyCurveCollapse();
    testOptoLimitTopBrickWall();
    testOptoOverloadCompression();
    testOptoRecoveryParity();
}

static void runSettledParity()
{
    testOptoSettledFrequencyParity();
    testOptoSoftKneeParity();
}

static void runFetParity()
{
    testFetMeasuredControlTapers();
    testFetMeasuredStaticSurface();
    testFetKneeOnsetMatchesReference();
    testFetDeepReleaseThroughKnee();
    testFetMaximumReductionSaturation();
    testFetAllButtonsSettlingWindows();
    testFetAbsoluteGainAnchors();
    testFetAllButtonsKneeTransition();
    testFetAllButtonsTimeCourse();
    testFetInternalStereoLinkReference();
    testFetDenseStereoPhaseParity();
    testFetDenseStartupRecoveryParity();
    testFetProgrammeRecovery();
    testFetAttackMatchesReferenceCurve();
    testFetHighCarrierAttackKnobAxis();
    reportFetQuietChannelAttack();
    testFetStartupPeakSurface();
}

static void runColourParity()
{
    testFetBroadbandHarmonicSurface();
    testFetBroadbandOddHarmonicSurface();
    testFetDenseBroadbandComplexH5();
    testFetLowFrequencyOddHarmonicSurface();
    testFetLowFrequencyFifthHarmonicSurface();
    testFetBroadbandFifthHarmonicSurface();
    testFetLowFrequencyColourSurface();
    testVcaSidechainTilt();
    testVcaLawParityGates();
    testVcaOutputHeadroom();
    testVcaDetectorAlignment();
    testOptoHarmonicContent();
    testOptoSampleRateParity();
    testFetStereoLinkPhaseLaw();
    testFetAttackAcceleratesWithDrive();
    testFetDenseShallowLowFrequencyH3();
    testFetDenseBroadbandComplexH3();
    testFetBlueReleasesWithoutDeepening();
}

int runParityTests(int argc, char** argv)
{
    assertMode = AssertMode::ReportRun;
    if (!DuskTests::runGroups(argc, argv, {runOptoParity, runSettledParity, runFetParity, runColourParity}))
        return 2;
    std::printf("Multi-Comp parity (report-only): %d failed assertion(s)\n", reportedFailures);
    return reportedFailures == 0 ? 0 : 1;
}

// ---- FET BLUE (mode 4): the second reference FET compressor's measured voice (MultiCompFetBlueFixtures.hpp) ----
constexpr double kFetBluePi = 3.14159265358979323846;

struct FetBlueSetting
{
    float inputPosition = 0.375f;
    int ratio = 2;          // FetBlueVoice position: 0 None, 1 2:1, 2 4:1, 3 8:1, 4 20:1
    int headroom = 3;       // 16 dB
    bool scFilter = false;
    float attackPosition = 0.5f, releasePosition = 0.66595459f;
    float outputDb = -20.0f + 40.0f * 0.62591552734375f;   // the reference's Output .6259
};

// `input` on both channels through FET BLUE at 48 kHz, the reference's knobs (Output .6259 unless the setting says
// otherwise; Attack and Release at the setting's positions, as the legacy plain values those positions read).
// Returns the left channel and the latency.
std::vector<float> renderFetBlue(const FetBlueSetting& setting, const std::vector<float>& input, int& latency)
{
    using P = MultiCompDSP::Parameter;
    MultiCompDSP dsp;
    dsp.setMode(static_cast<int>(duskaudio::MultiCompMode::FetBlue));
    dsp.setMix(100.0f);
    dsp.setParameter(P::FetInput, -20.0f + 60.0f * setting.inputPosition);
    dsp.setParameter(P::FetOutput, setting.outputDb);
    dsp.setParameter(P::FetAttack, 0.02f + 79.98f * std::pow(setting.attackPosition, 1.0f / 0.3f));
    dsp.setParameter(P::FetRelease, 50.0f + 1050.0f * setting.releasePosition);
    dsp.setParameter(P::FetBlueRatio, static_cast<float>(setting.ratio));
    dsp.setParameter(P::FetBlueHeadroom, static_cast<float>(setting.headroom));
    dsp.setParameter(P::FetBlueScFilter, setting.scFilter ? 1.0f : 0.0f);
    dsp.prepare(48000.0, 512);
    std::vector<float> left(input.size()), right(input.size());
    for (size_t position = 0; position < input.size(); position += 512)
    {
        const int count = static_cast<int>(std::min<size_t>(512, input.size() - position));
        const float* inputs[] = {input.data() + position, input.data() + position};
        float* outputs[] = {left.data() + position, right.data() + position};
        dsp.processBlock(inputs, outputs, 2, count);
    }
    latency = dsp.getLatencySamples();
    return left;
}

// With its last RATIO button released FET BLUE is back at full level 50 ms later, as the reference is, from any reduction
// and at any RELEASE. It held on to what it had for as long as RELEASE took: 15 dB half a second later at the slow end.
void testFetBlueLetsGoWithoutARatio()
{
    using P = MultiCompDSP::Parameter;
    constexpr int block = 64;
    for (const double rate : {48000.0, 192000.0})
        for (const int ratio : {1, 3, 4, 10})
            for (const float release : {50.0f, 1100.0f})
                for (const bool back : {false, true})   // 4:1 comes in again halfway
                {
                    const int change = static_cast<int>(rate) / block * block;
                    const int again = change + static_cast<int>(0.025 * rate) / block * block;
                    const int end = change + static_cast<int>(0.2 * rate) / block * block;
                    std::array<std::vector<float>, 2> out;   // without a RATIO button from the start, and from the change on
                    int latency = 0;
                    for (size_t held = 0; held < 2; ++held)
                    {
                        MultiCompDSP dsp;
                        dsp.setMode(static_cast<int>(duskaudio::MultiCompMode::FetBlue));
                        dsp.setParameter(P::NoiseEnable, 0.0f);
                        dsp.setParameter(P::FetInput, 16.0f);
                        dsp.setParameter(P::FetOutput, 0.0f);
                        dsp.setParameter(P::FetRelease, release);
                        dsp.setParameter(P::FetBlueRatio, held != 0 ? static_cast<float>(ratio) : 0.0f);
                        dsp.prepare(rate, block);
                        latency = dsp.getLatencySamples();
                        for (int at = 0; at < end; at += block)
                        {
                            if (at == change) dsp.setParameter(P::FetBlueRatio, 0.0f);
                            if (back && held != 0 && at == again) dsp.setParameter(P::FetBlueRatio, 2.0f);
                            std::array<float, block> in, left, right;
                            for (int i = 0; i < block; ++i)
                                in[static_cast<size_t>(i)] = 0.25f * std::sin(2.0f * kPi * 1000.0f
                                    * static_cast<float>(std::fmod((at + i) / rate, 1.0)));
                            const float* ins[]{in.data(), in.data()};
                            float* outs[]{left.data(), right.data()};
                            dsp.processBlock(ins, outs, 2, block);
                            require(left == right, "FET BLUE lets both channels go alike");
                            out[held].insert(out[held].end(), left.begin(), left.end());
                        }
                    }
                    // The gain over a period of the tone, against the same audio without a RATIO button.
                    const int period = static_cast<int>(rate / 1000.0);
                    const auto gain = [&](double seconds) {
                        double power[2] = {0.0, 0.0};
                        const int from = change + latency + static_cast<int>(seconds * rate);
                        for (int i = 0; i < period; ++i)
                            for (size_t held = 0; held < 2; ++held)
                            {
                                const double x = out[held][static_cast<size_t>(from + i)];
                                power[held] += x * x;
                            }
                        return 10.0 * std::log10(power[1] / power[0]);
                    };
                    const double before = gain(-0.01), half = gain(0.0235), after = gain(0.051);
                    double largestStep = 0.0, largestStepHeld = 0.0;
                    for (int i = change + latency - 8; i < end; ++i)
                    {
                        const auto step = [&](size_t held) {
                            return static_cast<double>(std::abs(out[held][static_cast<size_t>(i)] - out[held][static_cast<size_t>(i - 1)])); };
                        largestStep = std::max(largestStep, step(1));
                        largestStepHeld = std::max(largestStepHeld, step(0));
                    }
                    std::printf("FET BLUE from ratio position %2d to none%s, RELEASE %4.0f, %3.0f kHz: %+.2f dB before, %+.2f dB "
                                "halfway, %+.2f dB after 51 ms, largest step %.2f of the tone's\n", ratio, back ? " and back" : "",
                                release, rate / 1000.0, before, half, after, largestStep / largestStepHeld);
                    require(before < -10.0, "FET BLUE compresses the tone it is to let go");
                    require(half > before + 3.0 && half < -3.0, "FET BLUE lets go gradually without a RATIO button");
                    if (!back) require(std::abs(after) < 0.05, "FET BLUE is back at full level 50 ms after its last RATIO button");
                    require(largestStep < 1.05 * largestStepHeld, "FET BLUE lets go without a click");
                }
}

// The same when the oversampling changes with the RATIO button.
void testFetBlueLetsGoAtANewRate()
{
    static constexpr int block = 64;
    float gain[2]{};
    for (const int factor : {1, 2})   // the same one again, and a new one
    {
        duskaudio::MultiCompParameterState parameters;
        parameters.fetInput.store(16.0f, std::memory_order_relaxed);
        parameters.fetBlueRatio.store(3, std::memory_order_relaxed);
        duskaudio::MultiCompModes engine;
        engine.prepare(48000.0, block, 2);
        engine.setRate(48000.0, 1);
        engine.reset();
        std::array<float, block> easing{};
        std::array<float, block + duskaudio::MultiCompModes::kFetPast> follow{};
        const auto play = [&](int from, int to) {
            for (int at = from; at < to; at += block)
            {
                std::array<float, block> audio;
                for (int i = 0; i < block; ++i)
                    audio[static_cast<size_t>(i)] = 0.25f * std::sin(2.0f * kPi * 1000.0f * static_cast<float>((at + i) % 48) / 48000.0f);
                float *in[]{audio.data()}, *ease[]{easing.data()}, *followed[]{follow.data()};
                engine.reduceFetBlock(duskaudio::MultiCompMode::FetBlue, 1, parameters, 0.0f, block, in, nullptr, ease, followed);
            }
        };
        play(0, 48000);
        const float held = engine.gainReduction(duskaudio::MultiCompMode::FetBlue, 0);
        parameters.fetBlueRatio.store(0, std::memory_order_relaxed);
        engine.setRate(48000.0, factor);
        play(48000, 48000 + 2496);
        gain[factor - 1] = engine.gainReduction(duskaudio::MultiCompMode::FetBlue, 0);
        std::printf("FET BLUE to no ratio, oversampling 1x to %dx: %.2f dB before, %.2f dB after 52 ms\n", factor, held, gain[factor - 1]);
        require(held < -10.0f && std::abs(gain[factor - 1]) < 0.05f, "FET BLUE lets go when the oversampling changes with the ratio");
    }
}

// Sine steps at `hz`: `levels` dBFS each `seconds` long, after 0.5 s of silence.
std::vector<float> fetBlueSteps(double hz, const std::vector<float>& levels, double seconds)
{
    const size_t step = static_cast<size_t>(seconds * 48000.0), start = 24000;
    std::vector<float> x(start + levels.size() * step, 0.0f);
    for (size_t k = 0; k < levels.size(); ++k)
        for (size_t i = 0; i < step; ++i)
        {
            const size_t n = start + k * step + i;
            x[n] = static_cast<float>(std::pow(10.0, levels[k] / 20.0)
                                      * std::sin(2.0 * kFetBluePi * hz * static_cast<double>(n) / 48000.0));
        }
    return x;
}

// The `hz` component's amplitude of y (read `latency` later) and of x over [from, to) samples.
double fetBlueLockIn(const std::vector<float>& x, double hz, size_t from, size_t to, int latency = 0)
{
    double re = 0.0, im = 0.0;
    for (size_t n = from; n < to; ++n)
    {
        const double phase = 2.0 * kFetBluePi * hz * static_cast<double>(n) / 48000.0;
        const double v = x[n + static_cast<size_t>(latency)];
        re += v * std::cos(phase); im -= v * std::sin(phase);
    }
    return 2.0 * std::sqrt(re * re + im * im) / static_cast<double>(to - from);
}

// The settled gain (dB) of step k of fetBlueSteps(.., seconds): its last 0.3 s but 20 ms.
double fetBlueStepGainDb(const std::vector<float>& x, const std::vector<float>& y, int latency, double hz, size_t k,
                         double seconds)
{
    const size_t step = static_cast<size_t>(seconds * 48000.0), end = 24000 + (k + 1) * step - 960;
    const size_t from = end - 14400 + 960;
    return 20.0 * std::log10(fetBlueLockIn(y, hz, from, end, latency) / fetBlueLockIn(x, hz, from, end));
}

std::vector<float> fetBlueStaircaseLevels()
{
    std::vector<float> levels;
    for (int level = -60; level <= 0; level += 2) levels.push_back(static_cast<float>(level));
    return levels;
}

// Statics: the settled reduction on the 1 kHz staircase at 2:1, 4:1 and 20:1, Input .375.
void testFetBlueStaticsMatchReference()
{
    namespace fx = fetBlueFixtures;
    const std::vector<float> levels = fetBlueStaircaseLevels();
    const std::vector<float> input = fetBlueSteps(1000.0, levels, 0.6);
    double worst = 0.0;
    for (const int ratio : {1, 2, 4})
    {
        FetBlueSetting setting; setting.ratio = ratio;
        int latency = 0;
        const std::vector<float> output = renderFetBlue(setting, input, latency);
        const double floor = fetBlueStepGainDb(input, output, latency, 1000.0, 0, 0.6);
        for (const auto& row : fx::statics)
        {
            if (row.ratio != ratio) continue;
            const size_t k = static_cast<size_t>(std::lround((row.levelDbfs + 60.0f) / 2.0f));
            const double reduction = fetBlueStepGainDb(input, output, latency, 1000.0, k, 0.6) - floor;
            worst = std::max(worst, std::abs(reduction - row.reductionDb));
            std::printf("FET BLUE static: ratio position %d %+5.1f dBFS reduction %+7.3f dB, reference %+7.3f\n",
                        ratio, row.levelDbfs, reduction, row.reductionDb);
            require(std::abs(reduction - row.reductionDb) <= fx::kStaticsBoundDb,
                    "FET BLUE's settled reduction is within 0.3 dB of the reference");
        }
    }
    std::printf("FET BLUE statics: worst %.3f dB (bound %.2f)\n", worst, fx::kStaticsBoundDb);
}

// Attack at its slow stop: a sample there brings hardly more charge than FET BLUE loses of each (lostAt() in
// MultiCompFetCircuit.hpp), so at some reductions the gain stays put until the level is up to 2.5 dB higher. A 1 kHz tone
// at -26, -20, -14 and -8 dBFS, each held for 2.5 s: the output it settles at, within 0.1 dB of the reference (2026-12-23).
void testFetBlueSettlesAtTheSlowStop()
{
    constexpr double seconds = 2.5;
    struct Row { int ratio; std::array<double, 4> outputDb; };
    constexpr std::array<Row, 3> reference{{{0, {{-18.171, -12.305, -6.632, -1.445}}},
                                            {2, {{-22.881, -21.661, -20.671, -19.510}}},
                                            {4, {{-20.378, -19.754, -19.253, -18.921}}}}};
    const std::vector<float> levels{-26.0f, -20.0f, -14.0f, -8.0f};
    std::vector<float> input = fetBlueSteps(1000.0, levels, seconds);
    input.resize(input.size() + 9600, 0.0f);
    for (const Row& row : reference)
    {
        FetBlueSetting setting;
        setting.ratio = row.ratio; setting.inputPosition = 0.5f;
        setting.attackPosition = 0.0f; setting.releasePosition = 0.5f;
        int latency = 0;
        const std::vector<float> output = renderFetBlue(setting, input, latency);
        for (size_t k = 0; k < levels.size(); ++k)
        {
            const size_t end = 24000 + (k + 1) * static_cast<size_t>(seconds * 48000.0);
            double sum = 0.0;
            for (size_t n = end - 9600; n < end - 4800; ++n) sum += static_cast<double>(output[n]) * output[n];
            const double level = 10.0 * std::log10(2.0 * sum / 4800.0);
            std::printf("FET BLUE slow stop: ratio position %d %+5.1f dBFS settles at %+8.3f dBFS, reference %+8.3f\n",
                        row.ratio, levels[k], level, row.outputDb[k]);
            require(std::abs(level - row.outputDb[k]) <= 0.1,
                    "FET BLUE settles within 0.1 dB of the reference with Attack at its slow stop");
        }
    }
}

// Release from the slow end: after a burst the reduction lets go without deepening first (the reference's readings
// at Release 0, where a tail population still filling from the fast charge deepened it by up to 1.2 dB). Mechanism:
// 50 and 150 ms after the burst the reduction is no deeper than at its end, and 300 ms after it every ratio has let
// go of some of it. Reference accuracy (requireParity): each reading within the campaign's 1.00 dB cell bar, on a
// held-out burst (fixtures: releaseFromSlowEnd).
void testFetBlueReleasesWithoutDeepening()
{
    namespace fx = fetBlueFixtures;
    constexpr double hz = 2000.0;
    constexpr size_t start = 24000, burst = 12000, total = start + burst + 72000;
    std::vector<float> input(total);
    for (size_t n = 0; n < total; ++n)
    {
        const double amplitude = n >= start && n < start + burst ? 0.6 : 0.01;
        input[n] = static_cast<float>(amplitude
                                      * std::sin(2.0 * kFetBluePi * hz * static_cast<double>(n) / 48000.0));
    }
    constexpr size_t end = 750;   // the frame the burst ends at (750.0 ms)
    double worst = 0.0;
    for (const auto& row : fx::releaseFromSlowEnd)
    {
        FetBlueSetting setting;
        setting.ratio = row.ratio; setting.inputPosition = 0.5f;
        setting.attackPosition = 0.126f; setting.releasePosition = 0.0f;
        int latency = 0;
        const std::vector<float> output = renderFetBlue(setting, input, latency);
        const auto frame = [&](size_t m) {
            return 20.0 * std::log10(fetBlueLockIn(output, hz, 48 * m, 48 * m + 48, latency)
                                     / fetBlueLockIn(input, hz, 48 * m, 48 * m + 48));
        };
        std::vector<double> bed;
        for (size_t m = 100; m < 480; ++m) bed.push_back(frame(m));
        std::sort(bed.begin(), bed.end());
        const double reference = 0.5 * (bed[bed.size() / 2 - 1] + bed[bed.size() / 2]);
        const std::array<std::pair<size_t, float>, 4> readings{{
            {end - 2, row.endDb}, {end + 50, row.after50Db}, {end + 150, row.after150Db}, {end + 300, row.after300Db}}};
        for (const auto& [m, expected] : readings)
        {
            const double gain = frame(m) - reference;
            worst = std::max(worst, std::abs(gain - expected));
            std::printf("FET BLUE release from the slow end: ratio position %d frame %4zu ms gain %+7.2f dB, "
                        "reference %+7.2f\n", row.ratio, m, gain, expected);
            requireParity(std::abs(gain - expected) <= fx::kReleaseBoundDb,
                          "FET BLUE releases from the slow end within 1 dB of the reference");
        }
        const double endGain = frame(end - 2) - reference;
        for (const size_t m : {end + 50, end + 150})
            require(frame(m) - reference >= endGain,
                    "FET BLUE's reduction does not deepen after a burst's end at Release 0");
        require(frame(end + 300) - reference > endGain,
                "FET BLUE lets go of its reduction within 300 ms of a burst's end at Release 0");
    }
    std::printf("FET BLUE release from the slow end: worst %.2f dB (bound %.2f)\n", worst, fx::kReleaseBoundDb);
}

// The timing of two Ratio buttons pressed together: how far the reduction still grows behind a hit, how it lets go, and
// an onset out of silence, on a held-out capture (fixtures: pairTiming). Every row's readings lie within the cell bar
// rms, and where the reference's reduction is still growing 50 ms behind the hit, so is the core's.
void testFetBluePairsTimeAsTheReferenceDoes()
{
    namespace fx = fetBlueFixtures;
    constexpr double hz = 2000.0;
    std::vector<float> input;
    for (const auto& segment : fx::pairProgramme)
    {
        const double amplitude = segment.levelDbfs < -200.0f ? 0.0 : std::pow(10.0, segment.levelDbfs / 20.0);
        for (long left = std::lround(segment.seconds * 48000.0f); left > 0; --left)
            input.push_back(static_cast<float>(
                amplitude * std::sin(2.0 * kFetBluePi * hz * static_cast<double>(input.size()) / 48000.0)));
    }
    input.resize(input.size() + 4800, 0.0f);   // room for the latency behind the last frame
    double worst = 0.0;
    for (const auto& row : fx::pairTiming)
    {
        const auto& knobs = fx::pairKnobs[static_cast<size_t>(row.knobs)];
        FetBlueSetting setting;
        setting.ratio = row.ratio; setting.inputPosition = knobs.input;
        setting.attackPosition = knobs.attack; setting.releasePosition = knobs.release;
        int latency = 0;
        const std::vector<float> output = renderFetBlue(setting, input, latency);
        const auto frame = [&](size_t m) {
            return 20.0 * std::log10(fetBlueLockIn(output, hz, 48 * m, 48 * m + 48, latency)
                                     / fetBlueLockIn(input, hz, 48 * m, 48 * m + 48));
        };
        const double bed = frame(850);
        double sum = 0.0;
        std::array<double, fx::pairFramesMs.size()> gains{};
        std::printf("FET BLUE pair %2d knobs %d:", row.ratio, row.knobs);
        for (size_t k = 0; k < gains.size(); ++k)
        {
            gains[k] = frame(fx::pairFramesMs[k]) - bed;
            sum += (gains[k] - row.gainsDb[k]) * (gains[k] - row.gainsDb[k]);
            std::printf(" %+.2f (%+.2f)", gains[k], gains[k] - row.gainsDb[k]);
        }
        const double rms = std::sqrt(sum / static_cast<double>(gains.size()));
        worst = std::max(worst, rms);
        std::printf(" rms %.2f dB\n", rms);
        require(rms <= fx::kPairBoundDb, "FET BLUE's button pairs time their reduction as the reference does");
        require(row.gainsDb[1] > row.gainsDb[0] - 0.5f || gains[1] < gains[0],
                "a button pair's reduction goes on growing behind a hit at a slow Release");
    }
    std::printf("FET BLUE pairs: worst row %.2f dB rms (bound %.2f)\n", worst, fx::kPairBoundDb);
}

// The first milliseconds of a hit on two Ratio buttons with ATTACK at its slow stop, where the gain comes down while the
// element still carries the whole hit: the output sample by sample against the reference's (fixtures: pairHits).
void testFetBluePairsTakeAHitAsTheReferenceDoes()
{
    namespace fx = fetBlueFixtures;
    constexpr int rest = 48000, apart = 24480, up = 48, level = 240, down = 192;
    constexpr size_t pulses = 28, read = 6;   // -39 to 0 dBFS in steps of 3 dB, up and down; the last levels are read
    const auto startOf = [&](size_t pulse) { return static_cast<size_t>(rest) + pulse * static_cast<size_t>(apart); };
    std::vector<float> input(startOf(pulses), 0.0f);
    for (size_t pulse = 0; pulse < pulses; ++pulse)
        for (int i = 0; i < up + level + down; ++i)
        {
            const double shape = i < up ? 0.5 - 0.5 * std::cos(kFetBluePi * i / up)
                               : i < up + level ? 1.0 : 0.5 + 0.5 * std::cos(kFetBluePi * (i - up - level) / down);
            input[startOf(pulse) + static_cast<size_t>(i)] = static_cast<float>(
                (pulse % 2 == 0 ? shape : -shape) * std::pow(10.0, 0.05 * (-39.0 + 3.0 * static_cast<double>(pulse / 2))));
        }
    double worst = 0.0;
    for (size_t first = 0; first < fx::pairHits.size(); first += read)
    {
        FetBlueSetting setting;
        setting.ratio = fx::pairHits[first].ratio;
        setting.inputPosition = 0.7f; setting.attackPosition = 0.0f; setting.releasePosition = 0.8f;
        int latency = 0;
        const std::vector<float> output = renderFetBlue(setting, input, latency);
        const auto gain = [&](size_t pulse, int sample) {
            const size_t at = startOf(pulse) + static_cast<size_t>(sample);
            return at + static_cast<size_t>(latency) < output.size()
                ? static_cast<double>(output[at + static_cast<size_t>(latency)]) / static_cast<double>(input[at]) : 0.0;
        };
        const double atRest = gain(0, up + level / 2);   // sample 168
        for (size_t k = 0; k < read; ++k)
        {
            const auto& row = fx::pairHits[first + k];
            const size_t pulse = 2 * static_cast<size_t>(std::lround((row.levelDbfs + 39.0f) / 3.0f)) + (row.negative ? 1 : 0);
            require(row.ratio == setting.ratio && pulse < pulses, "the pair hits stand ratio by ratio, each on a pulse");
            std::printf("FET BLUE pair %2d hit of %+.0f dBFS, %s:", row.ratio, row.levelDbfs, row.negative ? "down" : "up");
            for (size_t at = 0; at < fx::pairHitSamples.size(); ++at)
            {
                const double db = 20.0 * std::log10(gain(pulse, fx::pairHitSamples[at]) / atRest), off = db - row.gainsDb[at];
                std::printf(" %+.2f (%+.2f)", db, off);
                worst = std::isfinite(off) ? std::max(worst, std::abs(off)) : std::numeric_limits<double>::infinity();
            }
            std::printf("\n");
        }
    }
    std::printf("FET BLUE pairs' hits: worst %.2f dB (bound %.2f)\n", worst, fx::kPairHitBoundDb);
    require(worst <= fx::kPairHitBoundDb, "FET BLUE's button pairs take a hit at the slow Attack stop as the reference does");
}

// Headroom: a drive offset (its reduction curve moves 4 dB a step; the reference's rows at 8 and 24 dB).
void testFetBlueHeadroomMovesTheDrive()
{
    namespace fx = fetBlueFixtures;
    const std::vector<float> levels = fetBlueStaircaseLevels();
    const std::vector<float> input = fetBlueSteps(1000.0, levels, 0.6);
    std::array<double, 7> linearGain{};
    for (const int step : {3, 1, 5})
    {
        FetBlueSetting setting; setting.headroom = step;
        int latency = 0;
        const std::vector<float> output = renderFetBlue(setting, input, latency);
        const double floor = fetBlueStepGainDb(input, output, latency, 1000.0, 0, 0.6);
        linearGain[static_cast<size_t>(step)] = floor;
        for (const auto& row : fx::headroom)
        {
            if (row.step != step) continue;
            const size_t k = static_cast<size_t>(std::lround((row.levelDbfs + 60.0f) / 2.0f));
            const double reduction = fetBlueStepGainDb(input, output, latency, 1000.0, k, 0.6) - floor;
            std::printf("FET BLUE headroom step %d %+5.1f dBFS reduction %+7.3f dB, reference %+7.3f\n", step,
                        row.levelDbfs, reduction, row.reductionDb);
            require(std::abs(reduction - row.reductionDb) <= fx::kStaticsBoundDb,
                    "FET BLUE's Headroom moves its reduction curve as the reference's does");
        }
    }
    const double linearSpread = std::max(std::abs(linearGain[1] - linearGain[3]), std::abs(linearGain[5] - linearGain[3]));
    std::printf("FET BLUE headroom: linear gain moves %.5f dB across 8 / 16 / 24 dB\n", linearSpread);
    require(linearSpread <= 0.001, "FET BLUE's Headroom leaves the gain below threshold where it was");
}

// The linear gain of every Ratio position re 4:1.
void testFetBlueRatioGainsMatchReference()
{
    namespace fx = fetBlueFixtures;
    const std::vector<float> input = fetBlueSteps(1000.0, {-60.0f}, 0.6);
    std::array<double, 11> gain{};
    for (int ratio = 0; ratio < 11; ++ratio)
    {
        FetBlueSetting setting; setting.ratio = ratio;
        int latency = 0;
        const std::vector<float> output = renderFetBlue(setting, input, latency);
        gain[static_cast<size_t>(ratio)] = fetBlueStepGainDb(input, output, latency, 1000.0, 0, 0.6);
    }
    for (int ratio = 0; ratio < 11; ++ratio)
    {
        const double relative = gain[static_cast<size_t>(ratio)] - gain[2];
        std::printf("FET BLUE ratio position %2d: linear gain %+.4f dB re 4:1, reference %+.4f\n", ratio, relative,
                    fx::ratioGainsDb[static_cast<size_t>(ratio)]);
        require(std::abs(relative - fx::ratioGainsDb[static_cast<size_t>(ratio)]) <= fx::kRatioGainBoundDb,
                "FET BLUE's linear gain per Ratio position is the reference's");
    }
}

// The amplifier with the gain element out: gain change, H2 and H3 at 1 kHz.
void testFetBlueAmplifierMatchesReference()
{
    namespace fx = fetBlueFixtures;
    std::vector<float> levels;
    for (int level = -40; level <= 0; level += 4) levels.push_back(static_cast<float>(level));
    const std::vector<float> input = fetBlueSteps(1000.0, levels, 1.0);
    FetBlueSetting setting; setting.ratio = 0;
    int latency = 0;
    const std::vector<float> output = renderFetBlue(setting, input, latency);
    const double floor = fetBlueStepGainDb(input, output, latency, 1000.0, 0, 1.0);
    for (const auto& row : fx::amplifier)
    {
        const size_t k = static_cast<size_t>(std::lround((row.levelDbfs + 40.0f) / 4.0f));
        const size_t end = 24000 + (k + 1) * 48000 - 960, from = end - 14400 + 960;
        const double h1 = fetBlueLockIn(output, 1000.0, from, end, latency);
        const double h2 = 20.0 * std::log10(fetBlueLockIn(output, 2000.0, from, end, latency) / h1);
        const double h3 = 20.0 * std::log10(fetBlueLockIn(output, 3000.0, from, end, latency) / h1);
        const double change = fetBlueStepGainDb(input, output, latency, 1000.0, k, 1.0) - floor;
        std::printf("FET BLUE amplifier %+5.1f dBFS: gain change %+.3f dB (reference %+.2f), H2 %.1f dBc (%.1f), "
                    "H3 %.1f dBc (%.1f)\n", row.levelDbfs, change, row.gainChangeDb, h2, row.h2Dbc, h3, row.h3Dbc);
        require(std::abs(change - row.gainChangeDb) <= fx::kAmplifierGainBoundDb
                    && std::abs(h2 - row.h2Dbc) <= fx::kAmplifierHarmonicBoundDb
                    && std::abs(h3 - row.h3Dbc) <= fx::kAmplifierHarmonicBoundDb,
                "FET BLUE's amplifier compresses and colours as the reference's does");
    }
}

// The gain element's own distortion, at every Ratio position that has it in circuit: the second and third harmonics it
// adds change size and sign with the reduction, against the amplifier's. An element that only turned the signal down
// left 35 of the 50 rows over the bound, the worst by 10 dB.
void testFetBlueElementColoursAsTheReferenceDoes()
{
    namespace fx = fetBlueFixtures;
    const std::vector<float> levels{-32.0f, -24.0f, -16.0f, -8.0f, 0.0f};
    const std::vector<float> input = fetBlueSteps(5000.0, levels, 0.6);
    const auto shown = [](double dbc) { return std::max(dbc, static_cast<double>(fx::kElementFloorDbc)); };
    double worst = 0.0;
    int over = 0;
    for (int ratio = 1; ratio <= 10; ++ratio)
    {
        FetBlueSetting setting; setting.ratio = ratio; setting.inputPosition = 0.5f;
        int latency = 0;
        const std::vector<float> output = renderFetBlue(setting, input, latency);
        for (const auto& row : fx::element)
        {
            if (row.ratio != ratio) continue;
            const size_t k = static_cast<size_t>(std::lround((row.levelDbfs + 32.0f) / 8.0f));
            const size_t end = 24000 + (k + 1) * 28800 - 960, from = end - 14400 + 960;
            const double h1 = fetBlueLockIn(output, 5000.0, from, end, latency);
            require(std::isfinite(h1) && h1 > 1.0e-5, "FET BLUE passes the tone its harmonics are measured on");
            const double h2 = 20.0 * std::log10(fetBlueLockIn(output, 10000.0, from, end, latency) / h1);
            const double h3 = 20.0 * std::log10(fetBlueLockIn(output, 15000.0, from, end, latency) / h1);
            const double off = std::max(std::abs(shown(h2) - shown(row.h2Dbc)), std::abs(shown(h3) - shown(row.h3Dbc)));
            std::printf("FET BLUE element: ratio position %2d %+5.1f dBFS H2 %6.1f dBc (reference %6.1f), H3 %6.1f dBc "
                        "(%6.1f), %.2f dB off\n", ratio, row.levelDbfs, h2, row.h2Dbc, h3, row.h3Dbc, off);
            worst = std::isfinite(off) ? std::max(worst, off) : std::numeric_limits<double>::infinity();
            over += !(off <= fx::kElementBoundDb);
        }
    }
    std::printf("FET BLUE element: %d of %zu rows over %.2f dB, worst %.2f dB\n", over, fx::element.size(),
                fx::kElementBoundDb, worst);
    require(over == 0, "FET BLUE's gain element adds the reference's second and third harmonics at every reduction");
}

// The element's curve at crests far over the settled levels, where the law read off settled tones takes too much away
// unless its compressing term stops growing: up to 2 dB off at 2:1.
void testFetBlueElementKeepsLargeCrests()
{
    namespace fx = fetBlueFixtures;
    constexpr std::array<float, 6> peaks{{0.05f, 0.25f, 0.5f, 1.0f, 2.0f, 4.0f}};
    constexpr double pi = 3.14159265358979323846;
    constexpr int reach = 48, first = 24000, apart = 7200;
    std::vector<float> input(static_cast<size_t>(first + 12 * apart), 0.0f);
    for (int k = 0; k < 12; ++k)
        for (int i = -reach; i <= reach; ++i)
        {
            const double t = i / 48000.0, w = t / 1.0e-4;
            input[static_cast<size_t>(first + k * apart + i)] = static_cast<float>(
                (k % 2 == 0 ? 1.0 : -1.0) * peaks[static_cast<size_t>(k / 2)] * std::cos(2.0 * pi * 2500.0 * t) * std::exp(-0.5 * w * w));
        }
    double worst = 0.0;
    for (const auto& row : fx::elementCrests)
    {
        FetBlueSetting setting; setting.ratio = row.ratio; setting.inputPosition = 0.5f; setting.attackPosition = 0.0f;
        int latency = 0;
        const std::vector<float> output = renderFetBlue(setting, input, latency);
        std::array<double, 12> crest{};
        for (int k = 0; k < 12; ++k)
            for (int i = -4; i <= 4; ++i)
                crest[static_cast<size_t>(k)] = std::max(crest[static_cast<size_t>(k)], (k % 2 == 0 ? 1.0 : -1.0)
                    * static_cast<double>(output[static_cast<size_t>(first + k * apart + latency + i)]));
        require(std::all_of(crest.begin(), crest.end(), [](double c) { return std::isfinite(c) && c > 1.0e-5; }),
                "FET BLUE passes every crest");
        for (int k = 2; k < 12; ++k)
        {
            const double gain = 20.0 * std::log10(crest[static_cast<size_t>(k)] / crest[static_cast<size_t>(k % 2)]
                                                  * peaks[0] / peaks[static_cast<size_t>(k / 2)]);
            const double reference = row.crestsDb[static_cast<size_t>(k - 2)];
            std::printf("FET BLUE element: ratio position %d crest of %+.2f: %+.2f dB (reference %+.2f), %+.2f\n", row.ratio,
                        (k % 2 == 0 ? 1.0f : -1.0f) * peaks[static_cast<size_t>(k / 2)], gain, reference, gain - reference);
            const double off = std::abs(gain - reference);
            worst = std::isfinite(off) ? std::max(worst, off) : std::numeric_limits<double>::infinity();
        }
    }
    std::printf("FET BLUE element's crests: worst %.2f dB off\n", worst);
    require(worst <= fx::kElementCrestBoundDb, "FET BLUE's gain element passes crests far over the threshold as the reference's does");
}

// The curve of the element and its amplifier never folds back: at every reduction a larger input gives a larger output,
// however far over the settled levels the signal stands.
void testFetBlueElementNeverFoldsBack()
{
    using Lane = duskaudio::lanes::Lane1;
    int checked = 0, falls = 0;
    for (float reductionDb = -2.5f; reductionDb < 45.0f; reductionDb += 0.017f)   // from under its first knot to over its last
    {
        float previous = duskaudio::FetBlueCurve::bend<Lane>(-24.0f, reductionDb);
        for (int i = -2399; i <= 2400; ++i)
        {
            const float y = duskaudio::FetBlueCurve::bend<Lane>(0.01f * static_cast<float>(i), reductionDb);
            ++checked;
            // (Level where it is held; a rounding step is not a fall.)
            falls += !(y >= previous - 2.0e-6f * std::abs(previous));
            previous = y;
        }
    }
    std::printf("FET BLUE element's curve: %d steps, %d of them down\n", checked, falls);
    require(checked > 1000000 && falls == 0, "FET BLUE's gain element never turns a rising signal down");
}

// The first milliseconds of a hit: on a ramp from rest there is no carrier, so the gain can be read at every sample. With
// one charging time through the knee the two-button pairs held on to 2 dB too much for 0.1 ms.
void testFetOnsetMatchesReference()
{
    namespace fx = fetBlueFixtures;
    static constexpr int rate = 48000, block = 256, ramps = 30;
    // 0.06, 0.08, 0.11, 0.15, 0.2 of full scale in 0.25 to 8 ms each, a second apart as the reference heard them.
    constexpr std::array<float, 5> tops{{0.06f, 0.08f, 0.11f, 0.15f, 0.2f}};
    constexpr std::array<double, 6> rises{{0.25, 0.5, 1.0, 2.0, 4.0, 8.0}};
    const auto startOf = [](int k) { return rate / 2 + k * rate; };
    std::vector<float> input(static_cast<size_t>(startOf(ramps)), 0.0f);
    for (int k = 0; k < ramps; ++k)
    {
        const int rise = static_cast<int>(std::lround(48.0 * rises[static_cast<size_t>(k % 6)])), hold = 144, fall = 96;
        for (int i = 0; i < rise + hold + fall; ++i)
        {
            const double shape = i < rise ? static_cast<double>(i) / rise : i < rise + hold ? 1.0
                : 0.5 + 0.5 * std::cos(3.14159265358979323846 * (i - rise - hold) / fall);
            input[static_cast<size_t>(startOf(k) + i)] = static_cast<float>(-tops[static_cast<size_t>(k / 6)] * shape);
        }
    }
    double worst = 0.0, worstRow = 0.0;
    std::vector<float> output;
    int latency = 0;
    for (size_t at = 0; at < fx::onsets.size(); ++at)
    {
        const auto& row = fx::onsets[at];
        if (at == 0 || row.blue != fx::onsets[at - 1].blue || row.ratio != fx::onsets[at - 1].ratio)
        {
            if (row.blue)
            {
                FetBlueSetting setting;
                setting.inputPosition = 0.5f;
                setting.ratio = row.ratio;
                setting.releasePosition = 1.0f;
                output = renderFetBlue(setting, input, latency);
            }
            else
            {
                MultiCompDSP dsp;
                prepareReferenceFet(dsp, rate, block, 0.5f, 0.625915527f, row.ratio);
                dsp.setParameter(MultiCompDSP::Parameter::FetRelease, fetReleasePlain(1.0f));
                dsp.prepare(rate, block);
                latency = dsp.getLatencySamples();
                output.assign(input.size(), 0.0f);
                for (size_t from = 0; from < input.size(); from += block)
                {
                    const int count = static_cast<int>(std::min<size_t>(block, input.size() - from));
                    const float* in[] = {input.data() + from};
                    float* out[] = {output.data() + from};
                    dsp.processBlock(in, out, 1, count);
                }
            }
        }
        const int start = startOf(24 + (row.riseMs == 2 ? 3 : 4));
        double sum = 0.0;
        for (size_t i = 0; i < fx::onsetMs.size(); ++i)
        {
            const auto n = static_cast<size_t>(start + std::lround(48.0f * fx::onsetMs[i]));
            const double gain = 20.0 * std::log10(std::abs(static_cast<double>(output[n + static_cast<size_t>(latency)]) / input[n]));
            const double error = std::isfinite(gain) ? gain - row.gainDb[i] : 100.0;
            if (std::abs(error) > 0.25)
                std::printf("  FET %s ratio position %d, %d ms, at %.2f ms: %+.2f dB\n", row.blue ? "BLUE" : "BLACK",
                            row.ratio, row.riseMs, static_cast<double>(fx::onsetMs[i]), error);
            sum += error * error;
            worst = std::max(worst, std::abs(error));
        }
        worstRow = std::max(worstRow, std::sqrt(sum / static_cast<double>(fx::onsetMs.size())));
    }
    std::printf("FET onsets: worst moment %.2f dB off the reference, worst ramp %.2f dB rms\n", worst, worstRow);
    require(worst < 1.0 && worstRow < 0.4, "both FET modes start to reduce as the references do");
}

// FET BLACK's curve ahead of Output does fold back: driven past its negative crest the output drops a little and is held
// there. What the reference holds at All, however hard a tone drives it, by the reduction (single tones, 2026-12-24, each
// level good to 0.3%). The curve that stopped at the crest held 3.6% too much at rest on that side.
void testFetBlackColourHoldsAsTheReferenceDoes()
{
    using Voice = duskaudio::FetBlackVoice;
    using Lane = duskaudio::lanes::Lane1;
    struct Held { double reductionDb, negative, positive; };
    constexpr std::array<Held, 16> reference{{
        {0.0, 2.3175, 2.733}, {0.4, 2.386, 2.795}, {0.8, 2.466, 2.863}, {1.2, 2.503, 2.895}, {1.6, 2.514, 2.896},
        {2.0, 2.495, 2.891}, {2.8, 2.437, 2.872}, {3.6, 2.365, 2.829}, {4.8, 2.266, 2.772}, {6.0, 2.225, 2.749},
        {7.2, 2.236, 2.758}, {8.8, 2.297, 2.795}, {10.4, 2.369, 2.837}, {12.0, 2.410, 2.861}, {14.0, 2.421, 2.867},
        {16.4, 2.383, 2.849}}};
    const auto settingsAt = [](int ratio) {
        duskaudio::FetControls controls;
        controls.ratio = ratio;
        float inputDb = 0.0f, outputDb = 0.0f;
        return Voice::settings(controls, 1.0, inputDb, outputDb);
    };
    const auto nepers = [](double db) { return db / duskaudio::fetCircuit::Loop::kDbPerNeper; };
    // In units of the level the loop holds, as the table is.
    const auto output = [](const Voice::Settings& settings, double x, double reduction) {
        return Voice::colour<Lane>(settings, x / settings.scale, reduction) / settings.inverse; };

    const Voice::Settings all = settingsAt(Voice::kRatios - 1);
    double sum = 0.0, worst = 0.0;
    for (const Held& row : reference)
        for (const double side : {-1.0, 1.0})
        {
            const double held = side < 0.0 ? row.negative : row.positive;
            const double off = side * output(all, 20.0 * side, nepers(row.reductionDb)) / held - 1.0;
            sum += off * off;
            worst = std::max(worst, std::abs(off));
        }
    const double rms = std::sqrt(sum / (2.0 * reference.size()));
    double crest = 0.0;
    for (int i = 0; i <= 8000; ++i) crest = std::max(crest, -output(all, -0.001 * i, 0.0));
    const double restFall = 1.0 + output(all, -20.0, 0.0) / crest;
    std::printf("FET BLACK's held levels at All: %.2f%% rms off, worst %.2f%%; at rest the negative side falls %.2f%% off its "
                "crest\n", 100.0 * rms, 100.0 * worst, 100.0 * restFall);
    require(std::isfinite(rms) && rms <= 0.012 && worst <= 0.026,
            "FET BLACK's colour holds a clipped signal at the reference's levels");
    require(restFall >= 0.025, "FET BLACK's colour falls back from its negative crest at rest, as the reference does");

    // Nowhere does it fall back further than that, or change a signal's polarity.
    int checked = 0;
    double fall = 0.0;
    bool keepsPolarity = true;
    for (int ratio = 0; ratio < Voice::kRatios; ++ratio)
    {
        const Voice::Settings settings = settingsAt(ratio);
        for (int tenth = 0; tenth <= 400; ++tenth)
            for (const double side : {-1.0, 1.0})
            {
                double highest = 0.0;
                for (int i = 1; i <= 1200; ++i)
                {
                    const double y = side * output(settings, 0.005 * i * side, nepers(0.1 * tenth));
                    ++checked;
                    highest = std::max(highest, y);
                    fall = std::max(fall, 1.0 - y / highest);
                    keepsPolarity = keepsPolarity && y > 0.0;
                }
            }
    }
    std::printf("FET BLACK colour: %d points, largest fall from a crest %.2f%%\n", checked, 100.0 * fall);
    require(checked > 1000000 && keepsPolarity && fall <= 0.04,
            "FET BLACK's colour never falls back further than the reference's");
}

// What a charging sample loses at All gives the ripple of the reduction under low notes its shape. Two pairs of tones
// rise from -48 to 0 dBFS in 10 s each, 61 + 97 Hz and 43 + 71 Hz, at the slow Attack stop, Input .6: what the second pair
// leaves between 1.5 and 6 kHz, dB in 200 ms from 17 s on, every 0.4 s, on the reference (2026-12-24). Without the loss it
// comes out up to 1.3 dB short.
void testFetBlackAllLosesChargeAsTheReferenceDoes()
{
    constexpr std::array<float, 14> reference{{-99.86f, -99.16f, -97.40f, -96.53f, -95.90f, -95.94f, -95.54f,
                                               -95.49f, -94.67f, -95.37f, -95.99f, -95.65f, -94.69f, -95.64f}};
    constexpr double rate = 48000.0, pi = 3.14159265358979323846;
    constexpr int block = 256, rise = 480000, read = 9600, firstBin = 300, lastBin = 1200;   // 5 Hz a bin
    constexpr std::array<int, 2> starts{{72000, 600000}};
    constexpr std::array<std::array<double, 2>, 2> pairs{{{{61.0, 97.0}}, {{43.0, 71.0}}}};
    std::vector<float> input(static_cast<size_t>(starts[1] + rise), 0.0f);
    for (size_t pair = 0; pair < pairs.size(); ++pair)
        for (int i = 0; i < rise; ++i)
        {
            const double t = i / rate;
            const double level = std::pow(10.0, 0.05 * (-48.0 + 4.8 * t)) * std::min(1.0, (rise - i) / 480.0) / 1.8;
            input[static_cast<size_t>(starts[pair] + i)] = static_cast<float>(
                level * (std::sin(2.0 * pi * pairs[pair][0] * t) + 0.8 * std::sin(2.0 * pi * pairs[pair][1] * t)));
        }

    MultiCompDSP dsp;
    prepareReferenceFet(dsp, rate, block, 0.6f, 0.625915527f, 4);
    dsp.setParameter(MultiCompDSP::Parameter::FetAttack, fetAttackPlain(0.0f));
    dsp.setParameter(MultiCompDSP::Parameter::FetRelease, fetReleasePlain(0.665954590f));
    dsp.prepare(rate, block);
    std::vector<float> output(input.size() + block);
    std::array<float, block> quiet{};
    for (size_t at = 0; at + block <= input.size(); at += block)
    {
        const float* inputs[] = {input.data() + at, quiet.data()};
        std::array<float, block> other{};
        float* outputs[] = {output.data() + at, other.data()};
        dsp.processBlock(inputs, outputs, 2, block);
    }

    const int latency = dsp.getLatencySamples();
    double sum = 0.0, worst = 0.0;
    std::printf("FET BLACK All, 1.5 to 6 kHz under two rising low tones:");
    for (size_t k = 0; k < reference.size(); ++k)
    {
        const float* from = output.data() + 816000 + 19200 * static_cast<int>(k) + latency;
        double power = 0.0, window = 0.0;
        std::vector<double> held(read);
        for (int i = 0; i < read; ++i)
        {
            const double w = 0.5 - 0.5 * std::cos(2.0 * pi * i / read);
            held[static_cast<size_t>(i)] = w * from[i];
            window += w * w;
        }
        for (int bin = firstBin; bin < lastBin; ++bin)
        {
            const double turn = 2.0 * std::cos(2.0 * pi * bin / read);
            double one = 0.0, two = 0.0;
            for (const double x : held) { const double now = x + turn * one - two; two = one; one = now; }
            power += one * one + two * two - turn * one * two;
        }
        const double db = 10.0 * std::log10(2.0 * power / (read * window)), off = db - reference[k];
        std::printf(" %+.2f", off);
        sum += off * off;
        worst = std::isfinite(off) ? std::max(worst, std::abs(off)) : std::numeric_limits<double>::infinity();
    }
    const double rms = std::sqrt(sum / static_cast<double>(reference.size()));
    std::printf(" dB off, rms %.2f, worst %.2f\n", rms, worst);
    require(worst <= 0.2 && rms <= 0.1, "FET BLACK's All leaves the reference's ripple on low notes");
}

// Past its fitted table the amplifier holds its end values, so driving it harder never takes level away or turns
// a crest over. Extended along its end pieces' tangents, the positive side turned down past the table and crossed
// zero. Ratio None (the gain element out), Input fully clockwise, Output 0 dB, Headroom 28 dB (its maximum, the
// hardest drive): a 1 kHz staircase from -24 to +12 dBFS in 3 dB steps, each step's settled part read. The output's
// fundamental never falls as the input rises, and at the input's crests (n = 12 and 36 mod 48) the output keeps the
// input's polarity. The fundamental is read on a second staircase 3 Hz lower: 1 kHz divides the sample rate, so what
// folds of a clipped 1 kHz tone lands on its fundamental, which then moves by 0.0005 dB either way.
void testFetBlueAmplifierHoldsPastItsTable()
{
    std::vector<float> levels;
    for (int level = -24; level <= 12; level += 3) levels.push_back(static_cast<float>(level));
    constexpr double seconds = 0.6;
    const std::vector<float> input = fetBlueSteps(1000.0, levels, seconds);
    FetBlueSetting setting;
    setting.ratio = 0; setting.inputPosition = 1.0f; setting.outputDb = 0.0f; setting.headroom = 6;
    int latency = 0;
    const std::vector<float> output = renderFetBlue(setting, input, latency);
    constexpr double fundamentalHz = 299.0 * 48000.0 / 14400.0;   // 299 cycles in the samples each step is read over
    const std::vector<float> rising = renderFetBlue(setting, fetBlueSteps(fundamentalHz, levels, seconds), latency);
    const size_t step = static_cast<size_t>(seconds * 48000.0);
    double previous = 0.0, worstFallDb = 0.0;
    float lowestPositiveCrest = std::numeric_limits<float>::infinity();
    float highestNegativeCrest = -std::numeric_limits<float>::infinity();
    for (size_t k = 0; k < levels.size(); ++k)
    {
        const size_t end = 24000 + (k + 1) * step - 960, from = end - 14400 + 960;
        requireStructure(end + static_cast<size_t>(latency) <= output.size(), "the staircase covers every read step");
        const double fundamental = fetBlueLockIn(rising, fundamentalHz, end - 14400, end, latency);
        float positiveCrest = std::numeric_limits<float>::infinity();
        float negativeCrest = -std::numeric_limits<float>::infinity();
        for (size_t n = from; n < end; ++n)
        {
            const float y = output[n + static_cast<size_t>(latency)];
            if (n % 48 == 12) positiveCrest = std::min(positiveCrest, y);
            if (n % 48 == 36) negativeCrest = std::max(negativeCrest, y);
        }
        if (k > 0) worstFallDb = std::max(worstFallDb, 20.0 * std::log10(previous / fundamental));
        std::printf("FET BLUE amplifier past its table: input %+5.1f dBFS fundamental %+8.3f dBFS (step %+7.3f dB), "
                    "output at the crests %+.4f / %+.4f\n", levels[k], 20.0 * std::log10(fundamental),
                    k > 0 ? 20.0 * std::log10(fundamental / previous) : 0.0, positiveCrest, negativeCrest);
        lowestPositiveCrest = std::min(lowestPositiveCrest, positiveCrest);
        highestNegativeCrest = std::max(highestNegativeCrest, negativeCrest);
        previous = fundamental;
    }
    std::printf("FET BLUE amplifier past its table: largest fall %.4f dB, lowest positive crest %+.4f, highest "
                "negative crest %+.4f\n", worstFallDb, lowestPositiveCrest, highestNegativeCrest);
    require(worstFallDb <= 0.0, "FET BLUE's output fundamental never falls as its amplifier is driven harder");
    require(lowestPositiveCrest > 0.0f && highestNegativeCrest < 0.0f,
            "FET BLUE's amplifier keeps the input's polarity at every drive");
}

// The SC Filter: the settled gain with it in minus out, -10 dBFS tones, 4:1, Input .5.
void testFetBlueScFilterTiltsTheDetector()
{
    namespace fx = fetBlueFixtures;
    for (const auto& row : fx::scFilter)
    {
        const std::vector<float> input = fetBlueSteps(row.hz, {-10.0f}, 1.0);
        std::array<double, 2> gain{};
        for (const bool on : {false, true})
        {
            FetBlueSetting setting; setting.inputPosition = 0.5f; setting.scFilter = on;
            int latency = 0;
            const std::vector<float> output = renderFetBlue(setting, input, latency);
            gain[on ? 1 : 0] = fetBlueStepGainDb(input, output, latency, row.hz, 0, 1.0);
        }
        std::printf("FET BLUE SC Filter %5.0f Hz: in minus out %+.2f dB, reference %+.2f\n", row.hz,
                    gain[1] - gain[0], row.onMinusOffDb);
        require(std::abs(gain[1] - gain[0] - row.onMinusOffDb) <= fx::kScFilterBoundDb,
                "FET BLUE's SC Filter tilts the detector as the reference's does");
    }
}

// The SC Filter's effect on the settled level of a -10 dBFS tone, in minus out (dB): 4:1, Input .5.
double fetBlueScFilterEffectDb(double rate, int oversampling, double hz)
{
    using P = MultiCompDSP::Parameter;
    constexpr int kBlock = 512;
    std::array<double, 2> power{};
    for (const bool on : {false, true})
    {
        MultiCompDSP dsp;
        dsp.setMode(static_cast<int>(duskaudio::MultiCompMode::FetBlue));
        dsp.setOversampling(oversampling);
        dsp.setParameter(P::FetInput, 10.0f);
        dsp.setParameter(P::FetBlueRatio, 2.0f);
        dsp.setParameter(P::FetBlueScFilter, on ? 1.0f : 0.0f);
        dsp.prepare(rate, kBlock);
        const int count = static_cast<int>(rate * 1.2), measure = static_cast<int>(rate * 0.9);
        std::array<float, kBlock> input{}, left{}, right{};
        const float* in[] = {input.data(), input.data()};
        float* out[] = {left.data(), right.data()};
        for (int start = 0; start < count; start += kBlock)
        {
            const int n = std::min(kBlock, count - start);
            for (int i = 0; i < n; ++i)
                input[static_cast<size_t>(i)] = static_cast<float>(std::pow(10.0, -0.5)
                    * std::sin(2.0 * kFetBluePi * hz * (start + i) / rate));
            dsp.processBlock(in, out, 2, n);
            for (int i = 0; i < n; ++i)
                if (start + i >= measure)
                    power[on ? 1 : 0] += static_cast<double>(left[static_cast<size_t>(i)]) * left[static_cast<size_t>(i)];
        }
    }
    return 10.0 * std::log10(power[1] / power[0]);
}

// The same filter at every rate the voice runs at, against 48 kHz at 2X, where it was measured. Designed at each rate
// on its own, its top shelf warped with the rate and the reduction moved by up to 2.1 dB.
void testFetBlueScFilterHoldsAtEveryRate()
{
    double worst = 0.0;
    for (const double hz : {100.0, 1000.0, 4100.0})
    {
        const double measured = fetBlueScFilterEffectDb(48000.0, kOversampling2xSetting, hz);
        for (const double rate : {44100.0, 48000.0, 96000.0})
            for (const int oversampling : {kOversamplingOffSetting, kOversampling2xSetting, kOversampling4xSetting})
            {
                const double effect = fetBlueScFilterEffectDb(rate, oversampling, hz);
                std::printf("FET BLUE SC Filter %5.0f Hz at %5.0f Hz x%d: in minus out %+.2f dB (48 kHz x2 %+.2f)\n", hz, rate,
                            1 << oversampling, effect, measured);
                worst = std::isfinite(effect) ? std::max(worst, std::abs(effect - measured))
                                              : std::numeric_limits<double>::infinity();
            }
    }
    std::printf("FET BLUE SC Filter: worst %.2f dB off its 48 kHz x2 effect\n", worst);
    require(worst < 0.5, "FET BLUE's SC Filter does the same at every rate and OVERSAMPLING setting");
}

static int runCoreTests(int argc, char** argv);

int main(int argc, char** argv)
{
    if (argc == 2 && std::strcmp(argv[1], "--golden-digital") == 0)
    { testGoldenVectors(static_cast<int>(duskaudio::MultiCompMode::Digital)); return 0; }
    if (argc == 2 && std::strcmp(argv[1], "--golden-multiband") == 0)
    { testGoldenVectors(static_cast<int>(duskaudio::MultiCompMode::Multiband)); return 0; }
    if (argc == 2 && std::strcmp(argv[1], "--multiband-topology") == 0)
    { testMultibandEnabledTopology(); testMultibandGainCurve(); testMultibandGainConversions(); testMultibandTargetsBlock(); testMultibandBlockPeakMeters(); return 0; }
    if (argc == 2 && std::strcmp(argv[1], "--same-rate-reprepare") == 0)
    { testSameRateReprepare(); return 0; }
    if (argc == 2 && std::strcmp(argv[1], "--settled-glides") == 0)
    { testSettledGlides(); return 0; }
    if (argc == 2 && std::strcmp(argv[1], "--wide-classic") == 0)
    { testClassicOversamplerByteIdentity(); return 0; }
    if (argc == 2 && std::strcmp(argv[1], "--wide-response") == 0)
    { testWideOversamplerResponse(); return 0; }
    if (argc == 2 && std::strcmp(argv[1], "--host-latency") == 0)
    {
        testHostLatencyIsConstantAcrossModes();
        testMultibandDryPaddedToHostLatency();
        testVcaMonoToStereoClearsLatencyPads();
        testBypassAndListenLinesHoldBothLookaheads();
        std::puts("Multi-Comp host latency tests: PASS");
        return 0;
    }
    // Each also runs under --host-latency and in the default run; separately
    // reachable so the break-first proof can show each one failing on a core
    // that fails the one before it.
    if (argc == 2 && std::strcmp(argv[1], "--host-latency-multiband-dry") == 0)
    { testMultibandDryPaddedToHostLatency(); return 0; }
    if (argc == 2 && std::strcmp(argv[1], "--host-latency-vca-mono") == 0)
    { testVcaMonoToStereoClearsLatencyPads(); return 0; }
    if (argc == 2 && std::strcmp(argv[1], "--host-latency-lines") == 0)
    { testBypassAndListenLinesHoldBothLookaheads(); return 0; }
    if (argc == 2 && std::strcmp(argv[1], "--wide-latency") == 0)
    { testWideDigitalLatencyContract(); return 0; }
    // Also in the default run; separately reachable for its break-first proof against the FET presets copied as times.
    if (argc == 2 && std::strcmp(argv[1], "--fet-preset-dials") == 0)
    { testFetPresetsSetTheirDials(); return 0; }
    // Also in the default run; separately reachable for its break-first proof against the core that rounded Digital's
    // lookahead at the mode rate.
    if (argc == 2 && std::strcmp(argv[1], "--digital-lookahead-latency") == 0)
    { testDigitalLookaheadDelayMatchesReportedLatency(); return 0; }
    // Also in the default run; separately reachable for their break-first proof against the core whose sidechain
    // low shelves ran in float.
    if (argc == 2 && std::strcmp(argv[1], "--sidechain-low-shelf") == 0)
    {
        testSidechainLowShelfHoldsItsResponse();
        testBusSidechainLowShelfAtEveryModeRate();
        return 0;
    }
    // The second alone, so its proof can show it failing on a core that fails the first before reaching it.
    if (argc == 2 && std::strcmp(argv[1], "--bus-sidechain-low-shelf") == 0)
    { testBusSidechainLowShelfAtEveryModeRate(); return 0; }
    // Each also in the default run; separately reachable for its break-first proof.
    if (argc == 2 && std::strcmp(argv[1], "--sidechain-high-shelf") == 0)
    { testSidechainHighShelfHoldsItsResponse(); return 0; }
    if (argc == 2 && std::strcmp(argv[1], "--bus-sidechain-high-shelf") == 0)
    { testBusSidechainHighShelfAtEveryModeRate(); return 0; }
    if (argc == 2 && std::strcmp(argv[1], "--crossover-high-rates") == 0)
    { testCrossoverFlatnessAtHighRates(); return 0; }
    if (argc == 2 && std::strcmp(argv[1], "--drive-hard") == 0)
    { testHardDriveIsMonotonic(); return 0; }
    if (argc == 2 && std::strcmp(argv[1], "--clean-headroom") == 0)
    { testCleanModesKeepTheirHeadroom(); return 0; }
    if (argc == 2 && std::strcmp(argv[1], "--fet-blue-sc-filter-rates") == 0)
    { testFetBlueScFilterHoldsAtEveryRate(); return 0; }
    if (argc == 2 && std::strcmp(argv[1], "--fet-transient") == 0)
    { testFetTransientEasesTheReduction(); return 0; }
    if (argc == 2 && std::strcmp(argv[1], "--fet-transient-low-tone") == 0)
    { testFetTransientLeavesALowToneClean(); return 0; }
    if (argc == 2 && std::strcmp(argv[1], "--fet-transient-comes-in") == 0)
    { testFetTransientComesInWithoutAFalseHit(); return 0; }
    if (argc == 2 && std::strcmp(argv[1], "--opto-low-reduction") == 0)
    { testOptoPeakReductionHasNoStep(); return 0; }
    if (argc == 2 && std::strcmp(argv[1], "--wide-opto") == 0)
    { testOptoWideDetectorCharge(); return 0; }
    if (argc == 2 && std::strcmp(argv[1], "--wide-vca") == 0)
    { testVcaWideOutputOnset(); return 0; }

    if (argc == 2 && std::strcmp(argv[1], "--analog-link") == 0)
    { testAnalogStereoLinkSharesEnvelope(); return 0; }
    if (argc == 2 && std::strcmp(argv[1], "--bus-reset") == 0)
    {
        testLinkedBusResetDeterminism();
        testLinkedBusResetDeterminism(false, true);
        testLinkedBusResetDeterminism(true);
        testLinkedBusResetDeterminism(true, true);
        testLinkedBusResetDeterminism(true, false, 0);
        testLinkedBusResetDeterminism(true, true, 0);
        return 0;
    }
    if (argc == 2 && std::strcmp(argv[1], "--opto-link-antiphase") == 0)
    { testOptoLinkedAntiphaseLowTone(); return 0; }
    if (argc == 2 && std::strcmp(argv[1], "--opto-link-quadrature") == 0)
    { testOptoLinkedQuadratureLowTone(); return 0; }
    if (argc == 2 && std::strcmp(argv[1], "--high-rate-filters") == 0)
    { testOptoHighRateBandwidth(); testHighRateLowCornerFiltersStayStable(); return 0; }
    if (argc == 2 && std::strcmp(argv[1], "--long-release") == 0)
    { testLongReleaseSettlesAtHighRates(); return 0; }
    if (argc == 2 && std::strcmp(argv[1], "--mode-reentry") == 0)
    { testModeReentryStartsFromRest(); return 0; }
    if (argc == 2 && std::strcmp(argv[1], "--oversampling-rise") == 0)
    { testOversamplingRiseDoesNotReplayStaleAudio(); return 0; }
    if (argc >= 2 && std::strcmp(argv[1], "--parity") == 0)
        return runParityTests(argc - 1, argv + 1);
    if (argc == 2 && std::strcmp(argv[1], "--opto-adjacent-lobe") == 0)
        return reportOptoAdjacentLobePolarity() ? 0 : 1;
    if (argc == 2 && std::strcmp(argv[1], "--fet-quiet-channel-attack") == 0)
    {
        reportFetQuietChannelAttack();
        return 0;
    }
    if (argc == 2 && std::strcmp(argv[1], "--opto-light-reduction") == 0)
    { testOptoLightReductionHarmonics(); return 0; }
    if (argc == 2 && std::strcmp(argv[1], "--hidden-controls") == 0)
    { testHiddenControlsStayOutOfModesWithoutThem(); return 0; }
    if (argc == 2 && std::strcmp(argv[1], "--global-lookahead-scope") == 0)
    { testGlobalLookaheadOnlyInDigitalModes(); return 0; }
    if (argc == 2 && std::strcmp(argv[1], "--opto-high-drive") == 0)
    { testOptoHighDrivePolarity(); return 0; }
    if (argc == 2 && std::strcmp(argv[1], "--opto-recovery") == 0)
    {
        testOptoRecoveryParity();
        return 0;
    }
    if (argc == 2 && std::strcmp(argv[1], "--opto-frequency") == 0)
    {
        testOptoSettledFrequencyParity();
        return 0;
    }
    if (argc == 2 && std::strcmp(argv[1], "--opto-knee") == 0)
    {
        testOptoSoftKneeParity();
        return 0;
    }
    if (argc == 2 && std::strcmp(argv[1], "--opto-onset") == 0)
    { testOptoLoudOnsetFromEitherHalfWave(); return 0; }
    if (argc == 2 && std::strcmp(argv[1], "--opto-reset") == 0)
    {
        testOptoResetClearsSpectralAndEventState();
        return 0;
    }
    // Also in the default run below; separately reachable so the break-first proof can run it against the parent
    // core without the rest of the suite.
    if (argc == 2 && std::strcmp(argv[1], "--fet-blue") == 0)
    {
        testFetBlueStaticsMatchReference();
        testFetBlueHeadroomMovesTheDrive();
        testFetBlueRatioGainsMatchReference();
        testFetBlueAmplifierMatchesReference();
        testFetBlueLetsGoWithoutARatio();
        testFetBlueLetsGoAtANewRate();
        testFetBlueElementColoursAsTheReferenceDoes();
        testFetBlueElementKeepsLargeCrests();
        testFetBlueElementNeverFoldsBack();
        testFetBlackColourHoldsAsTheReferenceDoes();
        testFetBlackAllLosesChargeAsTheReferenceDoes();
        testFetOnsetMatchesReference();
        testFetBlueAmplifierHoldsPastItsTable();
        testFetBlueScFilterTiltsTheDetector();
        testFetBlueSettlesAtTheSlowStop();
        testFetBlueReleasesWithoutDeepening();
        testFetBluePairsTimeAsTheReferenceDoes();
        testFetBluePairsTakeAHitAsTheReferenceDoes();
        std::puts("Multi-Comp FET BLUE reference tests: PASS");
        return 0;
    }
    // Also under --fet-blue and in the default run; separately reachable for their break-first proofs.
    if (argc == 2 && std::strcmp(argv[1], "--fet-blue-amplifier-hold") == 0)
    { testFetBlueAmplifierHoldsPastItsTable(); return 0; }
    if (argc == 2 && std::strcmp(argv[1], "--fet-black-held") == 0)
    { testFetBlackColourHoldsAsTheReferenceDoes(); return 0; }
    if (argc == 2 && std::strcmp(argv[1], "--fet-black-loss") == 0)
    { testFetBlackAllLosesChargeAsTheReferenceDoes(); return 0; }
    if (argc == 2 && std::strcmp(argv[1], "--rate-refresh") == 0)
    { testHardwareRateRefreshAfterOversamplingChange(); return 0; }
    if (argc == 2 && std::strcmp(argv[1], "--fet-blue-no-ratio") == 0)
    { testFetBlueLetsGoWithoutARatio(); testFetBlueLetsGoAtANewRate(); return 0; }
    if (argc == 2 && std::strcmp(argv[1], "--fet-blue-element") == 0)
    { testFetBlueElementColoursAsTheReferenceDoes(); return 0; }
    if (argc == 2 && std::strcmp(argv[1], "--fet-blue-element-crests") == 0)
    { testFetBlueElementKeepsLargeCrests(); return 0; }
    if (argc == 2 && std::strcmp(argv[1], "--fet-blue-pairs") == 0)
    { testFetBluePairsTimeAsTheReferenceDoes(); return 0; }
    if (argc == 2 && std::strcmp(argv[1], "--fet-blue-pair-hits") == 0)
    { testFetBluePairsTakeAHitAsTheReferenceDoes(); return 0; }
    if (argc == 2 && std::strcmp(argv[1], "--studio-vca") == 0)
    {
        testStudioVcaStaticsMatchReference();
        testStudioVcaFixedReleaseMatchesReference();
        testStudioVcaAttackMatchesReference();
        testStudioVcaAutoReleaseMatchesReference();
        testStudioVcaLinkedDetectorSharesGain();
        testStudioVcaMidSideEncodesExternalKey();
        testStudioVcaRunsAtHostRate();
        std::puts("Multi-Comp Studio VCA reference tests: PASS");
        return 0;
    }
    if (argc == 2 && std::strcmp(argv[1], "--vca-alignment") == 0)
    {
        testVcaDetectorAlignment();
        std::puts("Multi-Comp VCA detector alignment: PASS");
        return 0;
    }
    if (argc == 2 && std::strcmp(argv[1], "--vca-headroom") == 0)
    {
        testVcaOutputHeadroom();
        std::puts("Multi-Comp VCA headroom test: PASS");
        return 0;
    }
    if (argc == 2 && std::strcmp(argv[1], "--vca") == 0)
    {
        testVcaSidechainTilt();
        testVcaSidechainTiltEngagementLifecycle();
        testVcaLinkHistory();
        testVcaLawParityGates();
        testVcaLawOnsetGates();
        testVcaLawOutputVoicing();
        testVcaDetectorOverflowRecovery();
        testVcaOutputHeadroom();
        std::puts("Multi-Comp VCA parity tests: PASS");
        return 0;
    }
    if (argc == 2 && std::strcmp(argv[1], "--opto-dense") == 0)
    {
        testOptoDenseProgrammeParity();
        std::puts("Multi-Comp Opto dense-programme parity test: PASS");
        return 0;
    }
    if (argc == 2 && std::strcmp(argv[1], "--golden") == 0)
    {
        testGoldenVectors();
        std::puts("Multi-Comp golden-vector test: PASS");
        return 0;
    }
    if (argc == 2 && std::strcmp(argv[1], "--fet-tapers") == 0)
    {
        testFetMeasuredControlTapers();
        std::puts("Multi-Comp FET taper test: PASS");
        return 0;
    }
    if (argc == 2 && std::strcmp(argv[1], "--fet-static") == 0)
    {
        testFetMeasuredStaticSurface();
        std::puts("Multi-Comp FET static test: PASS");
        return 0;
    }
    if (argc == 2 && std::strcmp(argv[1], "--fet-knee-onset") == 0)
    {
        testFetKneeOnsetMatchesReference();
        std::puts("Multi-Comp FET knee-onset test: PASS");
        return 0;
    }
    if (argc == 2 && std::strcmp(argv[1], "--fet-knee-release") == 0)
    {
        testFetDeepReleaseThroughKnee();
        std::puts("Multi-Comp FET deep release through the knee test: PASS");
        return 0;
    }
    if (argc == 2 && std::strcmp(argv[1], "--fet-max-gr") == 0)
    {
        testFetMaximumReductionSaturation();
        std::puts("Multi-Comp FET maximum-reduction test: PASS");
        return 0;
    }
    if (argc == 2 && std::strcmp(argv[1], "--fet-all-settling") == 0)
    {
        testFetAllButtonsSettlingWindows();
        std::puts("Multi-Comp FET All-buttons settling test: PASS");
        return 0;
    }
    if (argc == 2 && std::strcmp(argv[1], "--fet-absolute-gain") == 0)
    {
        testFetAbsoluteGainAnchors();
        testFetMeasuredCurveAllButtons();
        std::puts("Multi-Comp FET absolute-gain anchor test: PASS");
        return 0;
    }
    // Separately reachable so the Measured arm can be shown to hold while the
    // Modern-arm anchor above is deliberately broken -- `require` aborts on the
    // first failure, so a leak test needs the two runnable independently.
    if (argc == 2 && std::strcmp(argv[1], "--fet-measured-curve-all") == 0)
    {
        testFetMeasuredCurveAllButtons();
        std::puts("Multi-Comp FET Measured-curve All-buttons test: PASS");
        return 0;
    }
    // Likewise separate: the knee assertions and the plateau anchor guard
    // different entries of the same table, so each has to be runnable while the
    // other is deliberately broken.
    if (argc == 2 && std::strcmp(argv[1], "--fet-all-knee") == 0)
    {
        testFetAllButtonsKneeTransition();
        std::puts("Multi-Comp FET All-buttons knee test: PASS");
        return 0;
    }
    if (argc == 2 && std::strcmp(argv[1], "--fet-all-time") == 0)
    {
        testFetAllButtonsTimeCourse();
        std::puts("Multi-Comp FET All-buttons time-course test: PASS");
        return 0;
    }
    if (argc == 2 && std::strcmp(argv[1], "--fet-all-transient") == 0)
    {
        testFetAllButtonsHoldTheirLawWithTransient();
        std::puts("Multi-Comp FET All-buttons TRANSIENT test: PASS");
        return 0;
    }
    if (argc == 2 && std::strcmp(argv[1], "--fet-block") == 0)
    {
        testFetRippleLines();
        testFetBlockSizeInvariance();
        testFetBlockOutputRamp();
        std::puts("Multi-Comp FET block-size test: PASS");
        return 0;
    }
    if (argc == 2 && std::strcmp(argv[1], "--fet-reset") == 0)
    {
        testFetResetClearsProgrammeAndColourState();
        std::puts("Multi-Comp FET reset test: PASS");
        return 0;
    }
    if (argc == 2 && std::strcmp(argv[1], "--fet-stereo") == 0)
    {
        testFetAllButtonsNativeLink();
        testFetInternalStereoLinkReference();
        std::puts("Multi-Comp FET stereo-link test: PASS");
        return 0;
    }
    if (argc == 2 && std::strcmp(argv[1], "--fet-stereo-phase") == 0)
    {
        testFetStereoLinkPhaseLaw();
        std::puts("Multi-Comp FET stereo phase-law test: PASS");
        return 0;
    }
    if (argc == 2 && std::strcmp(argv[1], "--fet-stereo-dense") == 0)
    {
        testFetDenseStereoPhaseParity();
        std::puts("Multi-Comp FET dense stereo-phase test: PASS");
        return 0;
    }
    if (argc == 2 && std::strcmp(argv[1], "--fet-programme-recovery") == 0)
    {
        testFetProgrammeRecovery();
        std::puts("Multi-Comp FET programme recovery regression test: PASS");
        return 0;
    }
    if (argc == 2 && std::strcmp(argv[1], "--fet-c6-late-recovery") == 0)
    {
        testFetDenseStartupRecoveryParity(true);
        std::puts("Multi-Comp FET C6 late recovery test: PASS");
        return 0;
    }
    if (argc == 2 && std::strcmp(argv[1], "--fet-recovery-dense") == 0)
    {
        testFetDenseStartupRecoveryParity();
        std::puts("Multi-Comp FET dense recovery test: PASS");
        return 0;
    }
    if (argc == 2 && std::strcmp(argv[1], "--fet-recovery-state") == 0)
    {
        testFetLoopStateLifecycle();
        std::puts("Multi-Comp FET loop-state lifecycle test: PASS");
        return 0;
    }
    if (argc == 2 && std::strcmp(argv[1], "--fet-h2-surface") == 0)
    {
        reportFetBroadbandK2Surface();
        return 0;
    }
    if (argc == 2 && std::strcmp(argv[1], "--fet-envelope-trace") == 0)
    {
        reportFetEnvelopeTrace();
        return 0;
    }
    if (argc == 2 && std::strcmp(argv[1], "--fet-detector-fr") == 0)
    {
        reportFetDetectorFrequencyNull();
        return 0;
    }
    if (argc == 2 && std::strcmp(argv[1], "--fet-h2") == 0)
    {
        testFetBroadbandHarmonicSurface();
        std::puts("Multi-Comp FET broadband H2 surface test: PASS");
        return 0;
    }
    if (argc == 2 && std::strcmp(argv[1], "--fet-h3") == 0)
    {
        testFetBroadbandOddHarmonicSurface();
        std::puts("Multi-Comp FET broadband H3 surface test: PASS");
        return 0;
    }
    if (argc == 2 && std::strcmp(argv[1], "--fet-low-h3-dense") == 0)
    {
        testFetDenseShallowLowFrequencyH3();
        std::puts("Multi-Comp FET dense shallow low-frequency H3 test: PASS");
        return 0;
    }
    if (argc == 2 && std::strcmp(argv[1], "--fet-broadband-h3-dense") == 0)
    {
        testFetDenseBroadbandComplexH3();
        std::puts("Multi-Comp FET dense broadband complex H3 test: PASS");
        return 0;
    }
    if (argc == 2 && std::strcmp(argv[1], "--fet-broadband-h5-dense") == 0)
    {
        testFetDenseBroadbandComplexH5();
        std::puts("Multi-Comp FET dense broadband complex H5 test: PASS");
        return 0;
    }
    if (argc == 2 && std::strcmp(argv[1], "--fet-low-h3") == 0)
    {
        testFetLowFrequencyOddHarmonicSurface();
        std::puts("Multi-Comp FET low-frequency H3 surface test: PASS");
        return 0;
    }
    if (argc == 2 && std::strcmp(argv[1], "--fet-low-h5") == 0)
    {
        testFetLowFrequencyFifthHarmonicSurface();
        std::puts("Multi-Comp FET low-frequency H5 surface test: PASS");
        return 0;
    }
    if (argc == 2 && std::strcmp(argv[1], "--fet-h5") == 0)
    {
        testFetBroadbandFifthHarmonicSurface();
        std::puts("Multi-Comp FET broadband H5 surface test: PASS");
        return 0;
    }
    // Separate from --fet-h2 on purpose: the two tables are independently
    // breakable and each has to be runnable while the other is deliberately
    // faulted, which is how the coverage-hole justification is demonstrated.
    if (argc == 2 && std::strcmp(argv[1], "--fet-lf") == 0)
    {
        testFetLowFrequencyColourSurface();
        std::puts("Multi-Comp FET low-frequency colour test: PASS");
        return 0;
    }
    if (argc == 2 && std::strcmp(argv[1], "--fet-attack-drive") == 0)
    {
        reportFetAttackDriveAxis();
        testFetAttackMatchesReferenceCurve();
        testFetAttackAcceleratesWithDrive();
        std::puts("Multi-Comp FET attack drive test: PASS");
        return 0;
    }
    if (argc == 2 && std::strcmp(argv[1], "--fet-attack-knob") == 0)
    {
        testFetHighCarrierAttackKnobAxis();
        std::puts("Multi-Comp FET high-carrier attack-knob test: PASS");
        return 0;
    }
    if (argc == 2 && std::strcmp(argv[1], "--fet-startup-peak") == 0)
    {
        testFetStartupPeakSurface();
        std::puts("Multi-Comp FET startup-peak test: PASS");
        return 0;
    }
    if (argc == 2 && std::strcmp(argv[1], "--fet-rate-gain") == 0)
    {
        testFetSampleRateFlatGain();
        std::puts("Multi-Comp FET sample-rate flat-gain test: PASS");
        return 0;
    }
    if (argc == 2 && std::strcmp(argv[1], "--fet-startup-neighbours") == 0)
    {
        testFetStartupCeilingNeighbours();
        std::puts("Multi-Comp FET startup-neighbour test: PASS");
        return 0;
    }
    if (argc == 2 && std::strcmp(argv[1], "--fet-startup-state") == 0)
    {
        testFetStartupStateLifecycleAndCounterSaturation();
        std::puts("Multi-Comp FET startup-state test: PASS");
        return 0;
    }
    // Also in the default run below; separately reachable so the break-first
    // proof can run it against another MultiCompDSP.cpp without the rest of
    // the suite.
    if (argc == 2 && std::strcmp(argv[1], "--bypass-toggle") == 0)
    {
        testBypassToggleResumesWithoutGlitch();
        std::puts("Multi-Comp bypass-toggle continuity test: PASS");
        return 0;
    }
    // Also in the default run below; separately reachable so the break-first proof can run it against the core
    // whose prepare() started the bypass ramp at "processed".
    if (argc == 2 && std::strcmp(argv[1], "--bypass-activation") == 0)
    {
        testBypassAtActivationEmitsAlignedDry();
        std::puts("Multi-Comp bypass-at-activation test: PASS");
        return 0;
    }
    // Also in the default run below; separately reachable so the break-first
    // proof can run them against the core without the mode-switch duck.
    // Also in the default run and in --mode-switch-duck; one at a time for their break-first proofs against the
    // core whose duck covered only factor-changing mode switches.
    if (argc == 2 && std::strcmp(argv[1], "--oversampling-change-duck") == 0)
    {
        testOversamplingChangeIsDucked();
        std::puts("Multi-Comp Oversampling-change duck test: PASS");
        return 0;
    }
    if (argc == 2 && std::strcmp(argv[1], "--fet-all-switch-duck") == 0)
    {
        testFetAllButtonsSwitchIsDucked();
        std::puts("Multi-Comp FET All-buttons switch duck test: PASS");
        return 0;
    }
    if (argc == 2 && std::strcmp(argv[1], "--latency-switch-duck") == 0)
    {
        testLatencyMovingSwitchDucksTheDryPaths();
        std::puts("Multi-Comp latency-moving switch duck test: PASS");
        return 0;
    }
    if (argc == 2 && std::strcmp(argv[1], "--lookahead-ramp") == 0)
    {
        testLookaheadRampNeverGates();
        std::puts("Multi-Comp lookahead ramp test: PASS");
        return 0;
    }
    if (argc == 2 && std::strcmp(argv[1], "--lookahead-switch-duck") == 0)
    {
        testLookaheadMovesWithTheSwitch();
        testLookaheadRampNeverGates();
        std::puts("Multi-Comp lookahead switch duck tests: PASS");
        return 0;
    }
    // Also in the default run and in --mode-switch-duck; one at a time for their break-first proofs against the
    // core whose switch duck the PR #344 review questioned.
    if (argc == 2 && std::strcmp(argv[1], "--latency-report-switch") == 0)
    {
        testLatencyReportFollowsTheSwitch();
        std::puts("Multi-Comp latency report through a switch test: PASS");
        return 0;
    }
    if (argc == 2 && std::strcmp(argv[1], "--latency-report-during-block") == 0)
    {
        testLatencyReportFollowsRequestsMadeDuringABlock();
        std::puts("Multi-Comp latency report with requests made during a block test: PASS");
        return 0;
    }
    if (argc == 2 && std::strcmp(argv[1], "--listen-every-switch") == 0)
    {
        testListenFollowsEveryModeSwitch();
        std::puts("Multi-Comp Listen through every mode switch test: PASS");
        return 0;
    }
    if (argc == 2 && std::strcmp(argv[1], "--auto-gain-switch-duck") == 0)
    {
        testAutoGainIgnoresTheSwitchDuck();
        std::puts("Multi-Comp auto gain through a switch duck test: PASS");
        return 0;
    }
    if (argc == 2 && std::strcmp(argv[1], "--listen-chain-switch-duck") == 0)
    {
        testListenFadesAcrossSidechainChainChange();
        std::puts("Multi-Comp listen chain switch duck test: PASS");
        return 0;
    }
    if (argc == 2 && std::strcmp(argv[1], "--latency-retarget-duck") == 0)
    {
        testLatencyPathsArmedMidFadeStartAtUnity();
        std::puts("Multi-Comp latency retarget duck test: PASS");
        return 0;
    }
    if (argc == 2 && std::strcmp(argv[1], "--mode-switch-duck") == 0)
    {
        testEveryModeSwitchIsDucked();
        testModeSwitchDuckRearmsAndSurvivesRecovery();
        testModeSwitchDuckPaddedToHostLatency();
        testModeSwitchKeepsDryPathsAtHostLatency();
        testOversamplingChangeIsDucked();
        testFetAllButtonsSwitchIsDucked();
        testLatencyMovingSwitchDucksTheDryPaths();
        testLookaheadMovesWithTheSwitch();
        testLookaheadRampNeverGates();
        testLatencyReportFollowsTheSwitch();
        testLatencyReportFollowsRequestsMadeDuringABlock();
        testAutoGainIgnoresTheSwitchDuck();
        testListenFadesAcrossSidechainChainChange();
        testListenFollowsEveryModeSwitch();
        testLatencyPathsArmedMidFadeStartAtUnity();
        std::puts("Multi-Comp mode-switch duck tests: PASS");
        return 0;
    }
    // The second alone: its checks have to be shown failing on cores that
    // fail the first before reaching it (no duck at all, a duck that never
    // fades back in).
    if (argc == 2 && std::strcmp(argv[1], "--mode-switch-duck-edges") == 0)
    {
        testModeSwitchDuckRearmsAndSurvivesRecovery();
        std::puts("Multi-Comp mode-switch duck edge test: PASS");
        return 0;
    }
    return runCoreTests(argc, argv);
}

static void runOptoGates()
{
    testOptoPeakReductionHasNoStep();
    testOptoDriveApplicability();
    testVcaSidechainTilt();
    testVcaLawParityGates();
    testVcaDetectorOverflowRecovery();
    testVcaOutputHeadroom();
    testVcaDetectorAlignment();
    testVcaLinkHistory();
    testGoldenVectors();
    reportOptoPedestalEventGrid();
    testOptoPedestalEventHarnessInvariants();
    testOptoHarmonicContent();
    reportOptoCrestResponse();
    testOptoNoiseFloorDoesNotPrechargeEvent();
    testOptoEventChargeHasNoAbsoluteFloorCliff();
    testOptoNoiseFloorDoesNotPrechargeRepeatedEvent();
    testOptoFloorHistoryDoesNotChangeEventCharge();
    testOptoTrueSilenceRetainsExposureForRelease();
    testOptoSubBassFloorContinuity();
    reportOptoAttackCrossings();
    reportOptoReleaseLocalTaus();
    testOptoInactivePeakReduction();
    testOptoMeterMatchesOutputReduction();
    testOptoOverloadOrderingAndMonotonicity();
    testOptoSampleRateParity();
    testOptoLoudOnsetFromEitherHalfWave();
    testOptoResetClearsSpectralAndEventState();
    testAtomicControlSnapshotsAreSingleLoad();
}

static void runFetGates()
{
    testFetMeasuredCurveAllButtons();
    testFetRippleLines();
    testFetBlockSizeInvariance();
    testFetBlockOutputRamp();
    testFetResetClearsProgrammeAndColourState();
    testFetAllButtonsNativeLink();
    testFetAllButtonsHoldTheirLawWithTransient();
    testFetTransientEasesTheReduction();
    testFetTransientLeavesALowToneClean();
    testFetTransientComesInWithoutAFalseHit();
    testFetStereoLinkPhaseLaw();
    testFetLoopStateLifecycle();
    testFetAttackAcceleratesWithDrive();
    testFetStartupStateLifecycleAndCounterSaturation();
    testFetStartupCeilingNeighbours();
    testFetSampleRateFlatGain();
    testFetDenseShallowLowFrequencyH3();
    testFetDenseBroadbandComplexH3();
}

static void runSignalGates()
{
    testHardDriveIsMonotonic();
    testCleanModesKeepTheirHeadroom();
    testPublishedGainReductionRange();
    testAllModesAreMonoSafe();
    testOversamplingBlockSizeInvariance();
    testBypassCompletesDuringSidechainListen();
    testMultibandSoloMasksDryReference();
    testMultibandGainCurve();
    testMultibandGainConversions();
    testMultibandTargetsBlock();
    testMultibandBlockPeakMeters();
    testMultibandDetectorHistory();
    testFlatKeySkipsInexactShelf();
    testFlatKeyKeepsShelfTail();
    testInputMeterWithAliasedBuffers();
    testSingleBandModeClearsMultibandGainReductionMeters();
    testMultibandMidSideMixAndAutoMakeupDomains();
    testMultibandAutomationUsesOneStereoSnapshot();
    testOversampledDetectorHasNativeRateStepTiming();
    testTruePeakOversampledPhaseInterpolation();
    testTruePeakReadsASteadyToneAtItsPeak();
    testCrossoverAutomationContinuity();
    testFourTimesHighFrequencyMixCoherence();
    testMultibandEnabledTopology();
    testSettledBypassClearsGainReductionMeters();
    testSidechainListenClearsGainReductionMeters();
    testSidechainListenSwitchIsSmoothed();
    testSidechainListenCrossfadeIsLatencyAligned();
    testAutoGainResetsOnModeChange();
    testAutoGainNeutralisesManualOutput();
    testAutoGainBypassSettleBoundary();
    testAutoGainEffectiveExternalSidechain();
    testHardwareRateRefreshAfterOversamplingChange();
    testOptoExposureTimebaseSurvivesRateChange();
    testOptoFastChargeIsOversamplingInvariant();
    testOptoStereoDetectorIsolation();
    testOptoExternalKeyRouting();
    testPrepareAtDefaultRateAndFactor();
    testCrossoverFlatness();
    testCrossoverFlatnessAtHighRates();
    testStaticCurves();
    testOptoChargesOnAfterStep();
    testEnvelopeAndReset();
    testMixBypassAndBlockEdges();
    testBypassToggleResumesWithoutGlitch();
    testBypassAtActivationEmitsAlignedDry();
    testClassicOversamplerByteIdentity();
    testWideOversamplerResponse();
    testWideDigitalLatencyContract();
    testDigitalLookaheadDelayMatchesReportedLatency();
    testFetPresetsSetTheirDials();
    testOptoWideDetectorCharge();
    testVcaWideOutputOnset();
    testLatencyMixBypassAndDigitalStereo();
    testAnalogStereoLinkSharesEnvelope();
    testSplitOversamplingMatchesFunctorPath();
    testAlternatingOversamplingPaths();
    testVcaAndBusInternalDetectorControls();
    testLinkedBusResetDeterminism();
    testLinkedBusResetDeterminism(false, true);
    testLinkedBusResetDeterminism(true);
    testLinkedBusResetDeterminism(true, true);
    testLinkedBusResetDeterminism(true, false, 0);
    testLinkedBusResetDeterminism(true, true, 0);
    testOptoInternalStereoLinkUsesSignedMaximum();
    testOptoLinkedAntiphaseLowTone();
    testOptoLinkedQuadratureLowTone();
    testDigitalLookaheadMixAlignment();
    testMultibandMixAlignment();
    testSidechainEq();
    testSidechainLowShelfHoldsItsResponse();
    testSidechainHighShelfHoldsItsResponse();
    testBusSidechainLowShelfAtEveryModeRate();
    testBusSidechainHighShelfAtEveryModeRate();
    testMultibandBypassAndZeroLatency();
    testHostLatencyIsConstantAcrossModes();
    testMultibandDryPaddedToHostLatency();
    testVcaMonoToStereoClearsLatencyPads();
    testBypassAndListenLinesHoldBothLookaheads();
    testReprepareMultiband();
    testSameRateReprepare();
    testSettledGlides();
    testOptoHighRateBandwidth();
    testHighRateLowCornerFiltersStayStable();
    testLongReleaseSettlesAtHighRates();
}

static void runSwitchAndVoiceGates()
{
    testSwitchDoesNotDetectOnReducedAudio();
    testModeReentryStartsFromRest();
    testOversamplingRiseDoesNotReplayStaleAudio();
    testEveryModeSwitchIsDucked();
    testModeSwitchDuckRearmsAndSurvivesRecovery();
    testModeSwitchDuckPaddedToHostLatency();
    testModeSwitchKeepsDryPathsAtHostLatency();
    testOversamplingChangeIsDucked();
    testFetAllButtonsSwitchIsDucked();
    testLatencyMovingSwitchDucksTheDryPaths();
    testLookaheadMovesWithTheSwitch();
    testLookaheadRampNeverGates();
    testLatencyReportFollowsTheSwitch();
    testLatencyReportFollowsRequestsMadeDuringABlock();
    testAutoGainIgnoresTheSwitchDuck();
    testListenFadesAcrossSidechainChainChange();
    testListenFollowsEveryModeSwitch();
    testLatencyPathsArmedMidFadeStartAtUnity();
    testHiddenControlsStayOutOfModesWithoutThem();
    testGlobalLookaheadOnlyInDigitalModes();
    testStudioVcaStaticsMatchReference();
    testStudioVcaFixedReleaseMatchesReference();
    testStudioVcaAttackMatchesReference();
    testStudioVcaAutoReleaseMatchesReference();
    testStudioVcaLinkedDetectorSharesGain();
    testStudioVcaMidSideEncodesExternalKey();
    testStudioVcaRunsAtHostRate();
    testFetBlueStaticsMatchReference();
    testFetBlueHeadroomMovesTheDrive();
    testFetBlueRatioGainsMatchReference();
    testFetBlueAmplifierMatchesReference();
    testFetBlueLetsGoWithoutARatio();
    testFetBlueLetsGoAtANewRate();
    testFetBlueElementColoursAsTheReferenceDoes();
    testFetBlueElementKeepsLargeCrests();
    testFetBlueElementNeverFoldsBack();
    testFetBlackColourHoldsAsTheReferenceDoes();
    testFetBlackAllLosesChargeAsTheReferenceDoes();
    testFetOnsetMatchesReference();
    testFetBlueAmplifierHoldsPastItsTable();
    testFetBlueScFilterTiltsTheDetector();
    testFetBlueScFilterHoldsAtEveryRate();
    testFetBlueSettlesAtTheSlowStop();
    testFetBlueReleasesWithoutDeepening();
    testFetBluePairsTimeAsTheReferenceDoes();
    testFetBluePairsTakeAHitAsTheReferenceDoes();
}

static int runCoreTests(int argc, char** argv)
{
    assertMode = AssertMode::GateRun;
    if (!DuskTests::runGroups(argc, argv, {runOptoGates, runFetGates, runSignalGates, runSwitchAndVoiceGates}))
        return 2;
    std::puts("Multi-Comp core tests: PASS");
    return 0;
}
