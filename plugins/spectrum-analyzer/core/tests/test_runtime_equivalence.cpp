// Copyright (C) 2026 Dusk Audio - GNU GPL v3.0 or later (see repository LICENSE).
//
// Runtime equivalence test (GH #184, migration plan step 2). Fed the same input
// with the same controls, the runtime (capture -> worker -> snapshot) reads
// exactly what the core reads under the JUCE adapter today: every meter, the
// output peak/RMS meter, the clip latch, the frame count and both full
// 2048-bin spectrum traces, bit for bit, after every block of the step-1
// programme (tests/CaptureStimulus.hpp) at 44.1, 48 and 96 kHz.
//
// LegacyAdapter transcribes SpectrumAnalyzerProcessor (Source/PluginProcessor.cpp
// and .h): prepareToPlay, releaseResources, processBlock with its output peak/RMS
// meter, parameterChanged and the two reset calls, plus the editor timer the
// step-1 capture test models (one processFFT() per tick, tick k due once k/30 s
// of audio has been fed, the frame taken on its tick). It is written apart from
// SpectrumAnalysis, which the runtime runs, so the runtime is checked against
// the adapter rather than against itself. A tripwire hashes the four adapter
// bodies (the step-1 capture test's constants) and checks the header lines the
// transcription relies on, so an adapter edit fails here first.
//
// Scenarios, per rate:
//   A  descriptor defaults, 10 ms blocks, worker thread running: the adapter's
//      reset calls at 13.05 s, release at 14 s, then prepared at another rate
//      and fed 3 s more
//   B  every spectrum control moved (Mid, 8192 points, smoothing 0.9, slope +3,
//      decay 6, peak hold On for 0.5 s), same schedule, no worker thread
//   C  irregular blocks (1..1024 frames, every 16th up to 4096): a control
//      change every 31 blocks cycling through all ten controls, the reset calls
//      at block 400, prepared again without a release at block 600, released
//      at the end. A change or reset is followed by the next block before the
//      next comparison, so one carried out after that block would show. Once
//      with no worker thread (every change lands exactly between two blocks)
//      and once with the worker thread running
//
// Usage: SpectrumCoreRuntimeEquivalenceTest <Source/PluginProcessor.cpp> <Source/PluginProcessor.h>
//            [--only <sample rate>]

#include "CaptureStimulus.hpp"
#include "RuntimeTestSupport.hpp"
#include "SourceText.hpp"

#include "ChannelRouter.h"
#include "CorrelationMeter.h"
#include "FFTProcessor.h"
#include "KSystemMeter.h"
#include "LUFSMeter.h"
#include "TruePeakDetector.h"

#include "../../../shared-daf/dsp/DuskDenormals.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

using namespace runtime_test;
using spectrum_capture::StereoProgramme;

namespace
{
//==============================================================================
// SpectrumAnalyzerProcessor's DSP, transcribed. Member names are the adapter's.
class LegacyAdapter
{
public:
    // prepareToPlay(sampleRate, samplesPerBlock); `stored` stands in for the
    // APVTS values its listeners are re-applied from.
    void prepareToPlay(int sampleRate, int samplesPerBlock, const ControlValues& stored)
    {
        currentSampleRate = sampleRate;

        // Prepare all DSP components
        fftProcessor.prepare(sampleRate, samplesPerBlock);
        lufsMeter.prepare(sampleRate, 2);
        kSystemMeter.prepare(sampleRate);
        truePeakDetector.prepare(sampleRate, 2);
        correlationMeter.prepare(sampleRate);

        // Resize routing buffers
        routedL.resize(static_cast<size_t>(samplesPerBlock));
        routedR.resize(static_cast<size_t>(samplesPerBlock));

        // RMS decay coefficient (for 300ms integration at sample rate)
        float integrationTimeSec = 0.3f;
        float samplesForIntegration = static_cast<float>(sampleRate) * integrationTimeSec;
        rmsDecay = 1.0f - (1.0f / samplesForIntegration);

        // Initialize from current parameter values
        for (const unsigned id : { PARAM_CHANNEL_MODE, PARAM_FFT_RESOLUTION, PARAM_SMOOTHING, PARAM_SLOPE,
                                   PARAM_DECAY_RATE, PARAM_PEAK_HOLD, PARAM_PEAK_HOLD_TIME, PARAM_K_SYSTEM_TYPE })
            parameterChanged(id, stored[id]);

        fed = 0;
        ticks = 0;
        frames = 0;
    }

    void releaseResources()
    {
        fftProcessor.reset();
        lufsMeter.reset();
        kSystemMeter.reset();
        truePeakDetector.reset();
        correlationMeter.reset();

        fed = 0;
        ticks = 0;
        frames = 0;
    }

    // Only the eight listened controls reach this; displayMin/displayMax have
    // no listener.
    void parameterChanged(unsigned parameterID, float newValue)
    {
        if (parameterID == PARAM_CHANNEL_MODE)
        {
            channelRouter.setMode(static_cast<ChannelRouter::Mode>(static_cast<int>(newValue)));
        }
        else if (parameterID == PARAM_FFT_RESOLUTION)
        {
            int resIndex = static_cast<int>(newValue);
            FFTProcessor::Resolution res;
            switch (resIndex)
            {
                case 0: res = FFTProcessor::Resolution::Low; break;
                case 1: res = FFTProcessor::Resolution::Medium; break;
                case 2: res = FFTProcessor::Resolution::High; break;
                default: res = FFTProcessor::Resolution::Medium;
            }
            fftProcessor.setResolution(res);
            fftSize = 1 << static_cast<int>(res);
        }
        else if (parameterID == PARAM_SMOOTHING)
        {
            fftProcessor.setSmoothing(newValue);
        }
        else if (parameterID == PARAM_SLOPE)
        {
            fftProcessor.setSlope(newValue);
        }
        else if (parameterID == PARAM_DECAY_RATE)
        {
            fftProcessor.setDecayRate(newValue);
        }
        else if (parameterID == PARAM_PEAK_HOLD)
        {
            fftProcessor.setPeakHoldEnabled(newValue > 0.5f);
        }
        else if (parameterID == PARAM_PEAK_HOLD_TIME)
        {
            fftProcessor.setPeakHoldTime(newValue);
        }
        else if (parameterID == PARAM_K_SYSTEM_TYPE)
        {
            kSystemMeter.setType(static_cast<KSystemMeter::Type>(static_cast<int>(newValue)));
        }
    }

    // processBlock (stereo input, both channels present), then the editor
    // timer's ticks now due.
    void processBlock(const float* inputL, const float* inputR, int numSamples)
    {
        {
            const duskaudio::ScopedFlushDenormals noDenormals;

            // Apply channel routing
            channelRouter.process(inputL, inputR, routedL.data(), routedR.data(), numSamples);

            // Push to FFT processor
            fftProcessor.pushSamples(routedL.data(), routedR.data(), numSamples);

            // Process LUFS metering (always on original stereo input)
            lufsMeter.process(inputL, inputR, numSamples);

            // Process K-System metering
            kSystemMeter.process(inputL, inputR, numSamples);

            // Process true peak detection
            const float* channels[2] = {inputL, inputR};
            truePeakDetector.process(channels, numSamples);

            // Process correlation metering
            correlationMeter.process(inputL, inputR, numSamples);

            // Calculate output levels and RMS
            float peakL = 0.0f, peakR = 0.0f;

            for (int i = 0; i < numSamples; ++i)
            {
                float absL = std::abs(inputL[i]);
                float absR = std::abs(inputR[i]);

                peakL = std::max(peakL, absL);
                peakR = std::max(peakR, absR);

                // RMS accumulation
                rmsAccumL = rmsAccumL * rmsDecay + (inputL[i] * inputL[i]) * (1.0f - rmsDecay);
                rmsAccumR = rmsAccumR * rmsDecay + (inputR[i] * inputR[i]) * (1.0f - rmsDecay);
            }

            // Convert to dB and store
            outputLevelL = gainToDecibels(peakL, -100.0f);
            outputLevelR = gainToDecibels(peakR, -100.0f);

            float rmsLinear = std::sqrt((rmsAccumL + rmsAccumR) * 0.5f);
            rmsLevel = gainToDecibels(rmsLinear, -100.0f);
        }

        fed += numSamples;
        while ((ticks + 1) * currentSampleRate <= fed * 30)
        {
            timerCallback();
            ++ticks;
        }
    }

    // The editor's timerCallback, as far as the analysis goes.
    void timerCallback()
    {
        fftProcessor.processFFT();
        if (fftProcessor.isDataReady())
        {
            ++frames;
            fftProcessor.clearDataReady();
        }
    }

    void resetIntegratedLoudness() { lufsMeter.resetIntegrated(); }
    void resetPeakHold() { truePeakDetector.resetPeakHold(); }

    // The first reading in which `s` differs from the adapter's objects; empty
    // when every reading, both traces, the frame count and the position agree.
    std::string mismatch(const AnalyzerSnapshot& s) const
    {
        const struct { const char* name; float adapter, runtime; } fields[] = {
            { "momentary", lufsMeter.getMomentaryLUFS(), s.momentary },
            { "short-term", lufsMeter.getShortTermLUFS(), s.shortTerm },
            { "integrated", lufsMeter.getIntegratedLUFS(), s.integrated },
            { "LRA", lufsMeter.getLoudnessRange(), s.loudnessRange },
            { "K level L", kSystemMeter.getKLevelL(), s.kLevelL },
            { "K level R", kSystemMeter.getKLevelR(), s.kLevelR },
            { "K level mono", kSystemMeter.getKLevelMono(), s.kLevelMono },
            { "K peak hold L", kSystemMeter.getPeakHoldL(), s.kPeakHoldL },
            { "K peak hold R", kSystemMeter.getPeakHoldR(), s.kPeakHoldR },
            { "true peak L", truePeakDetector.getTruePeakDB(0), s.truePeakL },
            { "true peak R", truePeakDetector.getTruePeakDB(1), s.truePeakR },
            { "correlation", correlationMeter.getSmoothedCorrelation(), s.correlation },
            { "correlation raw", correlationMeter.getCorrelation(), s.correlationRaw },
            { "output L", outputLevelL, s.outputLevelL },
            { "output R", outputLevelR, s.outputLevelR },
            { "RMS", rmsLevel, s.rmsLevel },
        };
        for (const auto& f : fields)
            if (!sameBits(f.adapter, f.runtime))
                return std::string(f.name) + " " + std::to_string(f.runtime) + " vs adapter " + std::to_string(f.adapter);
        if (truePeakDetector.hasClipped() != s.clipped)
            return "clip latch";
        if (frames != s.fftFrames || fftSize != s.fftSize)
            return "frames " + std::to_string(s.fftFrames) + " (N=" + std::to_string(s.fftSize) + ") vs adapter "
                 + std::to_string(frames) + " (N=" + std::to_string(fftSize) + ")";
        if (fed != s.position)
            return "position " + std::to_string(s.position) + " vs adapter " + std::to_string(fed);
        if (std::memcmp(fftProcessor.getMagnitudes().data(), s.display.data(), sizeof s.display) != 0)
            return "spectrum trace";
        if (std::memcmp(fftProcessor.getPeakHold().data(), s.peakHold.data(), sizeof s.peakHold) != 0)
            return "peak-hold trace";
        return {};
    }

private:
    // juce::Decibels::gainToDecibels for float.
    static float gainToDecibels(float gain, float minusInfinityDb)
    {
        return gain > 0.0f ? std::max(minusInfinityDb, static_cast<float>(std::log10(gain)) * 20.0f) : minusInfinityDb;
    }

    FFTProcessor fftProcessor;
    LUFSMeter lufsMeter;
    KSystemMeter kSystemMeter;
    TruePeakDetector truePeakDetector;
    CorrelationMeter correlationMeter;
    ChannelRouter channelRouter;

    std::vector<float> routedL;
    std::vector<float> routedR;

    float outputLevelL { -100.0f };
    float outputLevelR { -100.0f };
    float rmsLevel { -100.0f };

    float rmsAccumL = 0.0f;
    float rmsAccumR = 0.0f;
    float rmsDecay = 0.999f;

    long long currentSampleRate = 44100;

    // The editor timer.
    long long fed = 0, ticks = 0;
    std::int64_t frames = 0;
    int fftSize = 4096;
};

//==============================================================================
// The adapter bodies LegacyAdapter transcribes, hashed as in
// tests/test_core_capture.cpp (same normalisation, same constants), and the
// header lines it relies on.
struct AdapterFunction
{
    const char* signature;
    std::uint64_t hash;
};

constexpr AdapterFunction kAdapterFunctions[] = {
    { "SpectrumAnalyzerProcessor::prepareToPlay(",    0xe254e1c02d2009ddull },
    { "SpectrumAnalyzerProcessor::releaseResources(", 0x54dc21bcf7bbe3daull },
    { "SpectrumAnalyzerProcessor::processBlock(",     0x2e94f76a8dd6040full },
    { "SpectrumAnalyzerProcessor::parameterChanged(", 0xc622e054c12e4813ull },
};

constexpr const char* kAdapterHeaderLines[] = {
    "void resetIntegratedLoudness() { lufsMeter.resetIntegrated(); }",
    "void resetPeakHold() { truePeakDetector.resetPeakHold(); }",
    "std::atomic<float> outputLevelL{-100.0f};",
    "std::atomic<float> outputLevelR{-100.0f};",
    "std::atomic<float> rmsLevel{-100.0f};",
    "float rmsAccumL = 0.0f;",
    "float rmsAccumR = 0.0f;",
    "float rmsDecay = 0.999f;",
};

void checkAdapterUnchanged(const std::string& cppPath, const std::string& headerPath)
{
    try
    {
        const std::string code = source_text::stripComments(source_text::readFile(cppPath));
        for (const auto& f : kAdapterFunctions)
        {
            const std::uint64_t h = source_text::fnv1a64(
                source_text::normaliseWhitespace(source_text::functionBody(code, f.signature)));
            char buf[400];
            std::snprintf(buf, sizeof(buf), "[adapter] %s...) body %s (hash 0x%016llx)", f.signature,
                          h == f.hash ? "matches the one LegacyAdapter transcribes"
                                      : "changed: re-check LegacyAdapter and SpectrumAnalysis against it",
                          (unsigned long long)h);
            check(h == f.hash, buf);
        }
        const std::string header = source_text::normaliseWhitespace(
            source_text::stripComments(source_text::readFile(headerPath)));
        for (const char* line : kAdapterHeaderLines)
            check(source_text::countOccurrences(header, line) == 1,
                  std::string("[adapter] PluginProcessor.h still declares `") + line + "`");
    }
    catch (const source_text::SourceError& e)
    {
        check(false, "[adapter] cannot read the adapter: " + e.message);
    }
}

//==============================================================================
std::unique_ptr<SpectrumAnalyzerRuntime> makeRuntime(bool workerThread)
{
    SpectrumAnalyzerRuntime::Options options;
    options.startWorker = workerThread;
    return std::make_unique<SpectrumAnalyzerRuntime>(options);
}

void setControls(SpectrumAnalyzerRuntime& r, const ControlValues& values)
{
    for (unsigned id = 0; id < PARAM_COUNT; ++id)
        r.setControl(id, values[id]);
}

ControlValues setBControls()
{
    ControlValues c = defaultControlValues();
    c[PARAM_CHANNEL_MODE] = 2.0f;      // Mid
    c[PARAM_FFT_RESOLUTION] = 2.0f;    // 8192
    c[PARAM_SMOOTHING] = 0.9f;
    c[PARAM_SLOPE] = 3.0f;
    c[PARAM_DECAY_RATE] = 6.0f;
    c[PARAM_PEAK_HOLD] = 1.0f;
    c[PARAM_PEAK_HOLD_TIME] = 0.5f;
    return c;
}

// Compares after one step; counts and remembers the first mismatch.
struct Comparison
{
    explicit Comparison(std::string name) : tag(std::move(name)) {}

    std::string tag;
    long compared = 0;
    std::string firstMismatch;

    void step(SpectrumAnalyzerRuntime& r, const LegacyAdapter& adapter, bool prepared, const std::string& where)
    {
        r.flush();
        const AnalyzerSnapshot s = latest(r);
        std::string why = adapter.mismatch(s);
        if (why.empty() && s.prepared != prepared)
            why = "prepared flag";
        if (why.empty() && (s.gapCount != 0 || s.droppedFrames != 0))
            why = "a gap was reported";
        if (why.empty() && !snapshotIntact(s))
            why = "digest";
        ++compared;
        if (!why.empty() && firstMismatch.empty())
            firstMismatch = where + ": " + why;
    }

    void report(const std::string& what)
    {
        check(firstMismatch.empty(), tag + " " + what + ": " + std::to_string(compared) + " states compared"
                                         + (firstMismatch.empty() ? ", all bit-identical" : ", first mismatch at " + firstMismatch));
    }
};

// Scenarios A and B: 10 ms blocks over the 14 s programme, the adapter's reset
// calls at 13.05 s, release at 14 s, then 3 s at another rate.
void scheduleScenario(int rate, const StereoProgramme& programme, const ControlValues& controls, bool workerThread,
                      const char* name)
{
    const int block = rate / 100;
    auto runtime = makeRuntime(workerThread);
    LegacyAdapter adapter;
    Comparison c { std::string("[equivalence sr=") + std::to_string(rate) + " " + name + "]" };

    setControls(*runtime, controls);
    runtime->prepare(rate, block);
    adapter.prepareToPlay(rate, block, controls);
    c.step(*runtime, adapter, true, "prepared");

    const int blocks = static_cast<int>(programme.left.size()) / block;
    for (int b = 0; b < blocks; ++b)
    {
        const std::size_t at = static_cast<std::size_t>(b) * static_cast<std::size_t>(block);
        runtime->capture(programme.left.data() + at, programme.right.data() + at, block);
        adapter.processBlock(programme.left.data() + at, programme.right.data() + at, block);
        c.step(*runtime, adapter, true, "block " + std::to_string(b + 1));
        if (b + 1 == 1305)
        {
            runtime->resetIntegratedLoudness();
            runtime->resetTruePeakHold();
            adapter.resetIntegratedLoudness();
            adapter.resetPeakHold();
            c.step(*runtime, adapter, true, "reset calls at 13.05 s");
        }
    }
    runtime->release();
    adapter.releaseResources();
    c.step(*runtime, adapter, false, "released");

    const int other = rate == 44100 ? 96000 : 44100;
    const StereoProgramme otherProgramme = spectrum_capture::makeProgramme(other);
    runtime->prepare(other, other / 100);
    adapter.prepareToPlay(other, other / 100, controls);
    c.step(*runtime, adapter, true, "prepared at " + std::to_string(other));
    for (int b = 0; b < 300; ++b)
    {
        const std::size_t at = static_cast<std::size_t>(b) * static_cast<std::size_t>(other / 100);
        runtime->capture(otherProgramme.left.data() + at, otherProgramme.right.data() + at, other / 100);
        adapter.processBlock(otherProgramme.left.data() + at, otherProgramme.right.data() + at, other / 100);
        c.step(*runtime, adapter, true, std::to_string(other) + " Hz block " + std::to_string(b + 1));
    }
    c.report(std::string("10 ms blocks, the reset calls, release, then 3 s at ") + std::to_string(other) + " Hz"
             + (workerThread ? " (worker thread running)" : " (no worker thread)"));
}

// A new value for control `id`, different from `current` and on its grid.
float nextValue(unsigned id, float current, unsigned step)
{
    const ParameterSpec& p = parameterSpecs[id];
    if (p.kind != ParameterKind::Continuous)
        return static_cast<float>((static_cast<unsigned>(current) + 1u) % p.numLabels);
    const int steps = static_cast<int>(std::lround((p.maximum - p.minimum) / p.step));
    const int index = static_cast<int>(std::lround((current - p.minimum) / p.step));
    const int next = (index + 1 + static_cast<int>(step * 7u) % steps) % (steps + 1);
    return p.minimum + static_cast<float>(next) * p.step;
}

// Scenario C: irregular blocks, control changes, resets, a prepare without a
// release, and a release at the end.
void irregularScenario(int rate, const StereoProgramme& programme, bool workerThread)
{
    constexpr int maxBlock = 4096;
    auto runtime = makeRuntime(workerThread);
    LegacyAdapter adapter;
    Comparison c { std::string("[equivalence sr=") + std::to_string(rate) + (workerThread ? " C threaded]" : " C]") };

    ControlValues controls = defaultControlValues();
    runtime->prepare(rate, maxBlock);
    adapter.prepareToPlay(rate, maxBlock, controls);
    c.step(*runtime, adapter, true, "prepared");

    std::uint32_t lcg = 0x5EED0002u + static_cast<std::uint32_t>(rate);
    std::size_t at = 0;
    int changes = 0, resets = 0, prepares = 0;
    bool controlsSeen = true, changed = false;
    for (int b = 1; at < programme.left.size(); ++b)
    {
        lcg = lcg * 1664525u + 1013904223u;
        const unsigned span = b % 16 == 0 ? static_cast<unsigned>(maxBlock) : 1024u;
        const int n = static_cast<int>(std::min<std::size_t>(1 + (lcg >> 8) % span, programme.left.size() - at));
        runtime->capture(programme.left.data() + at, programme.right.data() + at, n);
        adapter.processBlock(programme.left.data() + at, programme.right.data() + at, n);
        at += static_cast<std::size_t>(n);
        c.step(*runtime, adapter, true, "block " + std::to_string(b) + " (" + std::to_string(n) + " frames)"
                                            + (changed ? ", the first after a change" : ""));
        if (changed)
            controlsSeen = controlsSeen && latest(*runtime).controls == controls;
        changed = false;

        if (b % 31 == 0)
        {
            const unsigned id = static_cast<unsigned>(changes % PARAM_COUNT);
            const float value = nextValue(id, controls[id], static_cast<unsigned>(changes));
            controls[id] = value;
            runtime->setControl(id, value);
            if (id != PARAM_DISPLAY_MIN && id != PARAM_DISPLAY_MAX)
                adapter.parameterChanged(id, value);
            ++changes;
            changed = true;
        }
        if (b == 400)
        {
            runtime->resetIntegratedLoudness();
            runtime->resetTruePeakHold();
            adapter.resetIntegratedLoudness();
            adapter.resetPeakHold();
            ++resets;
            changed = true;
        }
        if (b == 600)
        {
            runtime->prepare(rate, maxBlock);
            adapter.prepareToPlay(rate, maxBlock, controls);
            ++prepares;
            c.step(*runtime, adapter, true, "prepared again at block 600");
        }
    }
    runtime->release();
    adapter.releaseResources();
    c.step(*runtime, adapter, false, "released");
    c.report("irregular blocks, " + std::to_string(changes) + " control changes (each of the ten at least "
             + std::to_string(changes / static_cast<int>(PARAM_COUNT)) + " times), " + std::to_string(resets)
             + " reset calls, " + std::to_string(prepares) + " prepare without release, release"
             + (workerThread ? " (worker thread running)" : " (no worker thread)"));
    check(changes >= 3 * static_cast<int>(PARAM_COUNT) && resets == 1 && prepares == 1,
          c.tag + " the schedule ran: every control changed at least 3 times, the reset calls and the prepare happened");
    check(controlsSeen, c.tag + " every snapshot after a change carries the ten control values as set");
}
} // namespace

int main(int argc, char** argv)
{
    int only = 0;
    if (argc == 5 && std::string(argv[3]) == "--only")
        only = std::atoi(argv[4]);
    else if (argc != 3)
    {
        std::printf("usage: %s <Source/PluginProcessor.cpp> <Source/PluginProcessor.h> [--only <sample rate>]\n", argv[0]);
        return 2;
    }

    checkAdapterUnchanged(argv[1], argv[2]);
    for (const int rate : { 44100, 48000, 96000 })
    {
        if (only != 0 && rate != only)
            continue;
        const StereoProgramme programme = spectrum_capture::makeProgramme(rate);
        scheduleScenario(rate, programme, defaultControlValues(), true, "A");
        scheduleScenario(rate, programme, setBControls(), false, "B");
        irregularScenario(rate, programme, false);
        irregularScenario(rate, programme, true);
    }
    return finish("RUNTIME EQUIVALENT", "RUNTIME DIVERGES");
}
