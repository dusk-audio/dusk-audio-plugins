// Copyright (C) 2026 Dusk Audio - GNU GPL v3.0 or later (see repository LICENSE).
//
// RuntimeTestSupport.hpp - what the runtime tests share (GH #184, migration
// plan step 2): the friend that reaches the runtime's internals, the [PASS] /
// [FAIL] reporter the step-1 tests also print, and reading comparisons.
#pragma once

#include "SpectrumAnalyzerRuntime.hpp"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>

namespace duskaudio::spectrum
{
// Friend of SpectrumAnalyzerRuntime.
struct SpectrumRuntimeTestAccess
{
    static std::mutex& workerMutex(SpectrumAnalyzerRuntime& r) { return r.workerMutex_; }
    static std::mutex& lifecycleMutex(SpectrumAnalyzerRuntime& r) { return r.lifecycleMutex_; }

    static std::uint64_t queuedRecords(const SpectrumAnalyzerRuntime& r)
    {
        return r.capture_.publishedRecords() - r.capture_.consumedRecords();
    }

    static int maxRecordFrames(const SpectrumAnalyzerRuntime& r) { return r.capture_.maxRecordFrames(); }

    // The live analysis clock (frames analysed or skipped this generation).
    static std::int64_t analysedClock(SpectrumAnalyzerRuntime& r)
    {
        const std::lock_guard<std::mutex> lock(r.workerMutex_);
        return r.analysis_.clock();
    }

    // The live analysers' readings, read under the worker lock.
    static AnalyzerSnapshot liveReadings(SpectrumAnalyzerRuntime& r)
    {
        AnalyzerSnapshot s;
        std::memset(static_cast<void*>(&s), 0, sizeof s);
        const std::lock_guard<std::mutex> lock(r.workerMutex_);
        r.analysis_.read(s);
        return s;
    }

    // What a worker pass does before it publishes: drain the queue into the
    // live analysis. Returns the records analysed; publishes nothing.
    static int analyseWithoutPublishing(SpectrumAnalyzerRuntime& r)
    {
        const std::lock_guard<std::mutex> lock(r.workerMutex_);
        int analysed = 0;
        CaptureRecord record {};
        while (r.capture_.next(record, r.scratchL_.data(), r.scratchR_.data()))
        {
            if (record.generation != r.adopted_.generation)
                continue;
            r.analyseLocked(record);
            ++analysed;
        }
        return analysed;
    }
};
} // namespace duskaudio::spectrum

namespace runtime_test
{
using namespace duskaudio::spectrum;

inline int failures = 0;

inline void check(bool ok, const std::string& what)
{
    std::printf("%s %s\n", ok ? "[PASS]" : "[FAIL]", what.c_str());
    std::fflush(stdout);
    if (!ok)
        ++failures;
}

inline bool sameBits(float a, float b) { return std::memcmp(&a, &b, sizeof(float)) == 0; }

inline AnalyzerSnapshot blankSnapshot()
{
    AnalyzerSnapshot s;
    std::memset(static_cast<void*>(&s), 0, sizeof s);
    return s;
}

// The runtime's latest publication; a failed load is a test failure.
inline AnalyzerSnapshot latest(const SpectrumAnalyzerRuntime& r)
{
    AnalyzerSnapshot s = blankSnapshot();
    if (!r.snapshot(s))
        check(false, "snapshot() returned a publication");
    return s;
}

// What SpectrumAnalysis::read fills: every reading, both traces, the frame
// count and the FFT size, compared bit for bit.
inline bool sameReadings(const AnalyzerSnapshot& a, const AnalyzerSnapshot& b)
{
    return a.fftFrames == b.fftFrames && a.fftSize == b.fftSize
        && sameBits(a.momentary, b.momentary) && sameBits(a.shortTerm, b.shortTerm)
        && sameBits(a.integrated, b.integrated) && sameBits(a.loudnessRange, b.loudnessRange)
        && sameBits(a.kLevelL, b.kLevelL) && sameBits(a.kLevelR, b.kLevelR)
        && sameBits(a.kLevelMono, b.kLevelMono) && sameBits(a.kPeakHoldL, b.kPeakHoldL)
        && sameBits(a.kPeakHoldR, b.kPeakHoldR) && sameBits(a.truePeakL, b.truePeakL)
        && sameBits(a.truePeakR, b.truePeakR) && a.clipped == b.clipped
        && sameBits(a.correlation, b.correlation) && sameBits(a.correlationRaw, b.correlationRaw)
        && sameBits(a.outputLevelL, b.outputLevelL) && sameBits(a.outputLevelR, b.outputLevelR)
        && sameBits(a.rmsLevel, b.rmsLevel)
        && std::memcmp(a.display.data(), b.display.data(), sizeof a.display) == 0
        && std::memcmp(a.peakHold.data(), b.peakHold.data(), sizeof a.peakHold) == 0;
}

inline std::unique_ptr<SpectrumAnalyzerRuntime> manualRuntime(int captureFrames = SpectrumCapture::kDefaultFrames,
                                                              int captureRecords = SpectrumCapture::kDefaultRecords)
{
    SpectrumAnalyzerRuntime::Options options;
    options.startWorker = false;
    options.captureFrames = captureFrames;
    options.captureRecords = captureRecords;
    return std::make_unique<SpectrumAnalyzerRuntime>(options);
}

inline int finish(const char* holds, const char* broken)
{
    std::printf("\n%s (%d failure%s)\n", failures == 0 ? holds : broken, failures, failures == 1 ? "" : "s");
    return failures == 0 ? 0 : 1;
}
} // namespace runtime_test
