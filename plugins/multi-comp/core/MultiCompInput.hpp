// Copyright (C) 2026 Dusk Audio, GNU GPL v3.0 or later.
// Input sample validation shared by the JUCE (Multi-Comp) and DAF (Multi-Comp 2) processors.
#pragma once

#include <algorithm>
#include <cstdint>
#include <cstring>

namespace duskaudio
{
// Input ceiling, applied by both Multi-Comp processors before any filter, envelope or delay line keeps a
// sample. A non-finite sample latches that state: in the JUCE processor one NaN or Inf kept a channel's output
// non-finite from then on (#426). A finite sample at or above 2^10 (+60.2 dBFS) is not audio either, and in
// Multi-Comp 2 it is as destructive while leaving every output sample finite, so output-only recovery never
// fires: a 10 ms burst at 1e20 overflows the squared detector powers to inf (the Opto cell then holds 0 dB of
// reduction until a host reset), and a burst anywhere from ~1e10 up parks the double envelopes and the
// sub-audio audio-path high-passes so high that they take tens of seconds to drain. For IEEE 754 binary32 the
// biased exponent of 2^10 is 0x89, so (bits & 0x7f800000) >= 0x89 << 23 if and only if |x| >= 1024 or x is
// non-finite. Exact: nothing below the ceiling is touched. Per sample, not per block, so the result does not
// depend on the host's block size; a burst that straddles the ceiling keeps its sub-ceiling samples. Both
// processors run the guard ahead of their bypass paths too, so a settled bypass also emits silence there.
constexpr float kInputCeiling = 1024.0f;                           // 2^10, +60.2 dBFS
constexpr std::uint32_t kInputCeilingExponentBits = 0x89u << 23;   // |x| >= kInputCeiling

inline bool blockIsAllAudio(const float* samples, int numSamples) noexcept
{
    std::uint32_t worstExponent = 0;
    for (int i = 0; i < numSamples; ++i)
    {
        std::uint32_t bits = 0;
        std::memcpy(&bits, samples + i, sizeof(bits));
        worstExponent = std::max(worstExponent, bits & 0x7f800000u);
    }
    return worstExponent < kInputCeilingExponentBits;
}

// One sample: itself, or silence if it is non-finite or at or above the ceiling.
inline float audioOrSilence(float sample) noexcept
{
    std::uint32_t bits = 0;
    std::memcpy(&bits, &sample, sizeof(bits));
    return (bits & 0x7f800000u) >= kInputCeilingExponentBits ? 0.0f : sample;
}

inline void copyWithoutNonAudio(const float* source, float* destination, int numSamples) noexcept
{
    for (int i = 0; i < numSamples; ++i)
        destination[i] = audioOrSilence(source[i]);
}

} // namespace duskaudio
