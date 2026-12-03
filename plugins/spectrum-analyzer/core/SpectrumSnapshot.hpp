// Copyright (C) 2026 Dusk Audio - GNU GPL v3.0 or later (see repository LICENSE).
//
// SpectrumSnapshot.hpp - what a Spectrum Analyzer UI reads (GH #184, migration
// plan step 2): one complete analysis state, published by the runtime's worker
// through duskaudio::SeqLock and copied out whole by any reader. A reader never
// touches the live analysers; see SpectrumAnalyzerRuntime.hpp.
#pragma once

#include "FFTProcessor.h"
#include "SpectrumAnalyzerParams.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <type_traits>

namespace duskaudio::spectrum
{
// The ten saved controls, indexed by ParameterId.
using ControlValues = std::array<float, PARAM_COUNT>;

inline ControlValues defaultControlValues() noexcept
{
    ControlValues values {};
    for (unsigned i = 0; i < PARAM_COUNT; ++i)
        values[i] = parameterSpecs[i].defaultValue;
    return values;
}

struct AnalyzerSnapshot
{
    // Identity. `serial` counts publications (the runtime's constructor makes
    // the first). A generation starts at every prepare() and release().
    std::uint64_t serial;
    std::uint64_t generation;
    double sampleRate;              // the generation's rate; 0 before the first prepare
    std::int64_t position;          // stream frames since the generation began, through the last analysed block
    std::int64_t fftFrames;         // spectrum frames since the generation began

    // Continuity. A gap is stream audio the analysis never received (the
    // capture queue was full). The readings below are computed from the
    // received audio only and are never presented as uninterrupted: these
    // fields say which of them span a gap.
    std::uint64_t gapCount;         // gaps this generation
    std::int64_t droppedFrames;     // frames missing from the analysis this generation
    std::int64_t lastGapPosition;   // stream position where analysis resumed after the latest gap; -1 for none
    bool integratedSpansGap;        // integrated loudness and LRA: a gap since the generation or the last integrated reset
    bool truePeakSpansGap;          // true-peak holds and clip latch: a gap since the generation or the last peak reset
    bool momentarySpansGap;         // the 400 ms momentary window reaches back across a gap
    bool shortTermSpansGap;         // the 3 s short-term window reaches back across a gap

    bool prepared;                  // the generation captures audio (false after release() or an invalid prepare())
    bool clipped;                   // true-peak clip latch

    // Reset requests the worker has applied (or that a new generation subsumed).
    std::uint64_t integratedResets;
    std::uint64_t truePeakResets;

    // The control values the analysis was computed with.
    ControlValues controls;
    std::int32_t fftSize;

    // Readings, exactly the analysers' getters (Source/PluginProcessor.h exposes
    // the same ones to the legacy editor).
    float momentary, shortTerm, integrated, loudnessRange;      // LUFS, LUFS, LUFS, LU
    float kLevelL, kLevelR, kLevelMono, kPeakHoldL, kPeakHoldR; // dB on the applied K scale
    float truePeakL, truePeakR;                                 // dBTP
    float correlation, correlationRaw;                          // displayed (smoothed), raw
    float outputLevelL, outputLevelR, rmsLevel;                 // dB: last block's sample peaks, RMS
    std::array<float, FFTProcessor::DISPLAY_BINS> display;      // dB per display bin
    std::array<float, FFTProcessor::DISPLAY_BINS> peakHold;     // dB per display bin

    // FNV-1a over every byte before this field. The worker zeroes the whole
    // object before filling it, so padding is deterministic; a reader can check
    // that what it copied is one complete publication.
    std::uint64_t digest;
};

static_assert(std::is_trivially_copyable<AnalyzerSnapshot>::value,
              "AnalyzerSnapshot travels through duskaudio::SeqLock");
static_assert(offsetof(AnalyzerSnapshot, digest) + sizeof(std::uint64_t) == sizeof(AnalyzerSnapshot),
              "the digest must be the last field and cover everything before it");

inline std::uint64_t snapshotDigest(const AnalyzerSnapshot& s) noexcept
{
    const auto* bytes = reinterpret_cast<const unsigned char*>(&s);
    std::uint64_t h = 1469598103934665603ull;
    for (std::size_t i = 0; i < offsetof(AnalyzerSnapshot, digest); ++i)
    {
        h ^= bytes[i];
        h *= 1099511628211ull;
    }
    return h;
}

inline bool snapshotIntact(const AnalyzerSnapshot& s) noexcept { return snapshotDigest(s) == s.digest; }
} // namespace duskaudio::spectrum
