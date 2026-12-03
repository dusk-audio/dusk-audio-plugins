// Copyright (C) 2026 Dusk Audio - GNU GPL v3.0 or later (see repository LICENSE).
//
// SpectrumCapture.hpp - the audio side of the Spectrum Analyzer runtime (GH
// #184, migration plan step 2). It copies each host block's stereo input into
// bounded storage preallocated at construction, as one record stamped with its
// lifecycle generation and its position on that generation's sample clock. It
// only reads the audio: the caller's buffers pass through bit-exact because
// nothing here can write them. The audio side never allocates, locks, waits,
// analyses or performs I/O.
//
// Storage is one single-producer single-consumer queue: two SpectrumRing
// sample rings (left, right) that always advance together, plus a ring of
// block records. A block is stored whole or not at all. When it does not fit
// (the worker has fallen behind), it is dropped and counted, and the sample
// clock still advances over it, so the next record's position shows the gap.
// A block longer than maxRecordFrames() is stored as consecutive records of at
// most that length; the worker analyses each record as one block.
//
// Lifecycle: beginGeneration() (control thread, audio stopped) publishes a new
// generation and whether it captures. The audio thread adopts it at the start
// of its next block and restarts its clock at zero, so records of different
// generations never share a timeline; the worker discards records of a
// generation it has left.
//
// Threads: capture() is the producer (one audio thread), next() the consumer
// (the runtime's worker, or flush() under the worker's lock). The producer
// checks free space before writing, so SpectrumRing's truncate-on-full path is
// never taken; the rings' own acquire/release indices, and the record index
// published after both sample writes, order the copies.
#pragma once

#include "SpectrumRing.hpp"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <vector>

namespace duskaudio::spectrum
{
struct CaptureRecord
{
    std::uint64_t generation;   // lifecycle generation the audio thread was in
    std::int64_t start;         // clock position of the first frame: frames since the generation began
    std::int32_t frames;        // 1 .. maxRecordFrames()
};

class SpectrumCapture
{
public:
    static constexpr int kDefaultFrames = 131072;     // per channel: 2.7 s at 48 kHz, 0.68 s at 192 kHz
    static constexpr int kDefaultRecords = 4096;
    static constexpr int kMaxRecordFrames = 65536;

    explicit SpectrumCapture(int frameCapacity = kDefaultFrames, int recordCapacity = kDefaultRecords)
        : frameCapacity_(std::max(1, frameCapacity)),
          maxRecordFrames_(std::min(kMaxRecordFrames, frameCapacity_)),
          left_(frameCapacity_ + 1),        // a SpectrumRing holds one slot less than its size
          right_(frameCapacity_ + 1),
          records_(static_cast<std::size_t>(std::max(1, recordCapacity)))
    {
    }

    SpectrumCapture(const SpectrumCapture&) = delete;
    SpectrumCapture& operator=(const SpectrumCapture&) = delete;

    int frameCapacity() const noexcept { return frameCapacity_; }
    int recordCapacity() const noexcept { return static_cast<int>(records_.size()); }
    int maxRecordFrames() const noexcept { return maxRecordFrames_; }

    // Control thread, audio stopped. Generation numbers must stay below 2^63.
    void beginGeneration(std::uint64_t generation, bool capturing) noexcept
    {
        lifecycle_.store((generation << 1) | (capturing ? 1u : 0u), std::memory_order_release);
    }

    // Audio thread. Returns the frames stored (numFrames unless some were
    // dropped or the generation does not capture).
    int capture(const float* left, const float* right, int numFrames) noexcept
    {
        if (numFrames <= 0 || left == nullptr || right == nullptr)
            return 0;

        const std::uint64_t word = lifecycle_.load(std::memory_order_acquire);
        if (word != audioWord_)
        {
            audioWord_ = word;
            clock_ = 0;
        }
        if ((word & 1u) == 0)
            return 0;

        int stored = 0;
        for (int offset = 0; offset < numFrames;)
        {
            const int count = std::min(numFrames - offset, maxRecordFrames_);
            const std::uint64_t write = recordWrite_.load(std::memory_order_relaxed);
            const bool fits = write - recordRead_.load(std::memory_order_acquire) < records_.size()
                           && count <= frameCapacity_ - std::max(left_.numReady(), right_.numReady());
            if (fits)
            {
                left_.write(left + offset, count);
                right_.write(right + offset, count);
                records_[write % records_.size()] = { word >> 1, clock_, count };
                recordWrite_.store(write + 1, std::memory_order_release);
                stored += count;
            }
            else
            {
                droppedFrames_.fetch_add(count, std::memory_order_relaxed);
            }
            clock_ += count;
            offset += count;
        }
        return stored;
    }

    // Consumer. Moves the oldest record and its samples into `left`/`right`
    // (room for maxRecordFrames() each). False when nothing is queued.
    bool next(CaptureRecord& record, float* left, float* right) noexcept
    {
        const std::uint64_t read = recordRead_.load(std::memory_order_relaxed);
        if (read == recordWrite_.load(std::memory_order_acquire))
            return false;
        const CaptureRecord queued = records_[read % records_.size()];
        // The producer wrote both channels before publishing the record, so
        // both hold it; checking first keeps the two rings in step regardless.
        if (left_.numReady() < queued.frames || right_.numReady() < queued.frames)
            return false;
        left_.read(left, queued.frames);
        right_.read(right, queued.frames);
        recordRead_.store(read + 1, std::memory_order_release);
        record = queued;
        return true;
    }

    // Records published so far (consumer: everything below this is readable).
    std::uint64_t publishedRecords() const noexcept { return recordWrite_.load(std::memory_order_acquire); }
    std::uint64_t consumedRecords() const noexcept { return recordRead_.load(std::memory_order_acquire); }

    // Frames dropped because the queue was full, since construction (any thread).
    std::int64_t droppedFrames() const noexcept { return droppedFrames_.load(std::memory_order_relaxed); }

private:
    const int frameCapacity_;
    const int maxRecordFrames_;
    SpectrumRing left_;
    SpectrumRing right_;
    std::vector<CaptureRecord> records_;
    std::atomic<std::uint64_t> recordWrite_ { 0 };
    std::atomic<std::uint64_t> recordRead_ { 0 };

    std::atomic<std::uint64_t> lifecycle_ { 0 };   // (generation << 1) | capturing
    std::atomic<std::int64_t> droppedFrames_ { 0 };
    static_assert(std::atomic<std::uint64_t>::is_always_lock_free && std::atomic<std::int64_t>::is_always_lock_free,
                  "the audio side must never take a lock");

    // Audio thread only.
    std::uint64_t audioWord_ = 0;
    std::int64_t clock_ = 0;
};
} // namespace duskaudio::spectrum
