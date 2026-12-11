// Copyright (C) 2026 Dusk Audio - GNU GPL v3.0 or later (see repository LICENSE).
// Third-party components in the built plugins (DAF - ISC; Dear ImGui - MIT; and
// others) are attributed in plugins/shared-daf/THIRD_PARTY_LICENSES.md.
//
// DuskSpectrumRing.hpp - the recent-samples ring an editor's analyser reads.

#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>

namespace duskaudio
{

// Lock-free single-producer / single-consumer sample ring for UI spectrum taps.
// The audio thread push()es; the UI snapshot()s the most recent kSize samples.
class SpectrumRing
{
public:
    static constexpr int kSize = 4096; // power of two
    void reset() noexcept
    {
        for (auto& v : buf) v.store(0.0f, std::memory_order_relaxed);
        writePos.store(0, std::memory_order_relaxed);
    }
    void push(float x) noexcept
    {
        const std::uint32_t w = writePos.load(std::memory_order_relaxed);
        buf[(size_t)(w & (kSize - 1))].store(x, std::memory_order_relaxed);
        writePos.store(w + 1, std::memory_order_release); // unsigned wrap is well-defined
    }
    // Samples pushed so far (wrapping). An editor that sees it stand still knows the
    // host has stopped processing.
    std::uint32_t writeCount() const noexcept { return writePos.load(std::memory_order_acquire); }
    // Copy the most recent n samples (oldest-first) into dst. UI thread.
    void snapshot(float* dst, int n) const noexcept
    {
        if (n > kSize) n = kSize;
        const std::uint32_t w = writePos.load(std::memory_order_acquire);
        for (int i = 0; i < n; ++i)
            dst[i] = buf[(size_t)((w - (std::uint32_t)n + (std::uint32_t)i) & (kSize - 1))].load(std::memory_order_relaxed);
    }

private:
    // Per-element atomics (relaxed). The writePos release/acquire still orders
    // index coordination; making each slot atomic removes the formal data race
    // on the float storage when the audio push() overlaps a UI snapshot() (a
    // torn read is UB even though it degrades to a benign spectrum glitch).
    std::atomic<float> buf[kSize] = {};
    // Unsigned so the monotonic increment wraps with well-defined modular
    // semantics on long runs (a signed int would overflow into UB after
    // ~2^31 pushes, ~12 h at 48 kHz). The power-of-two mask indexing is
    // unchanged: two's-complement masking gave the same indices.
    std::atomic<std::uint32_t> writePos { 0 };
};

} // namespace duskaudio
