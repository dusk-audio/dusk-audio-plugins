// Copyright (C) 2026 Dusk Audio - GNU GPL v3.0 or later (see repository LICENSE).
//
// SpectrumAnalyzerRuntime.hpp - capture -> worker -> snapshot for the Spectrum
// Analyzer (GH #184, migration plan step 2). Framework-free; a native shell
// owns one per plugin instance.
//
// Threads and ownership:
//   audio      capture() only: copies the input into SpectrumCapture's bounded
//              queue (never writes the audio; no allocation, lock, wait, FFT
//              or analysis).
//   worker     owns SpectrumAnalysis (FFT/display chain, LUFS with its gated
//              history and LRA scratch, K-System, true peak, correlation,
//              output peak/RMS) and every operation on it: lifecycle adoption,
//              control changes, reset requests, analysis, publication. It
//              wakes every kWorkerPeriod, drains the queue and publishes one
//              AnalyzerSnapshot per pass that changed anything.
//   UI         snapshot() copies the latest publication out of a
//              duskaudio::SeqLock: one complete analysis state, never torn,
//              never the live analysers. Any number of readers may come and
//              go; none of them can block the worker or the audio thread.
//   host       prepare()/release() publish a new generation (sample rate, max
//              block, capturing or not) and return at once; the audio thread
//              adopts it at its next block, the worker at its next pass. The
//              host stops audio around these calls; a block that races them is
//              filed under the generation it saw and discarded if stale.
//   any        setControl() and the reset requests are wait-free (atomics),
//              so a host may call them from its audio thread too. The worker
//              carries them out at the start of its next pass, before it
//              analyses any more audio: every block captured after a change
//              or request is analysed with it (blocks still queued from
//              before it may be too).
//
// The analysis is the step-1 core as the JUCE adapter drives it, replayed block
// for block in the host's own partition (SpectrumAnalysis.hpp), so a snapshot
// at a stream position equals the synchronous core at that position; the
// display ticks run on the stream clock (k/30 s), not on a wall clock.
//
// Gaps: when the queue is full the capture drops whole blocks and its clock
// runs on. The worker sees the jump, advances the display clock over it and
// counts it; the snapshot carries the count, the missing frames, where the
// analysis resumed, and which readings span the gap (AnalyzerSnapshot). Nothing
// is fabricated for the missing audio and nothing is reset because of it.
#pragma once

#include "SpectrumAnalysis.hpp"
#include "SpectrumCapture.hpp"
#include "SpectrumSnapshot.hpp"

#include "../../shared-daf/dsp/DuskSeqLock.hpp"

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <mutex>
#include <thread>
#include <vector>

namespace duskaudio::spectrum
{
class SpectrumAnalyzerRuntime
{
public:
    // prepare() accepts finite rates in this range.
    static constexpr double kMinSampleRate = 8000.0;
    static constexpr double kMaxSampleRate = 768000.0;
    static constexpr std::chrono::milliseconds kWorkerPeriod { 10 };
    static constexpr std::size_t kRecordsPerPass = 256;   // a pass publishes at least this often while draining a backlog

    struct Options
    {
        bool startWorker = true;    // false: nothing is analysed until flush() (deterministic tests)
        int captureFrames = SpectrumCapture::kDefaultFrames;
        int captureRecords = SpectrumCapture::kDefaultRecords;
    };

    SpectrumAnalyzerRuntime();
    explicit SpectrumAnalyzerRuntime(const Options& options);
    ~SpectrumAnalyzerRuntime();

    SpectrumAnalyzerRuntime(const SpectrumAnalyzerRuntime&) = delete;
    SpectrumAnalyzerRuntime& operator=(const SpectrumAnalyzerRuntime&) = delete;

    //==========================================================================
    // Host lifecycle (never the audio thread). prepare() returns false for a
    // non-finite or out-of-range rate and then behaves as release(): a rate the
    // analysers cannot run at must not keep feeding the previous one's state.
    // maxBlockSize sizes the routing buffers; longer blocks are still captured
    // whole (up to SpectrumCapture::kMaxRecordFrames per record).
    bool prepare(double sampleRate, int maxBlockSize);
    void release();

    //==========================================================================
    // Controls, by ParameterId. Any thread, wait-free. Non-finite values and
    // unknown ids are refused (false); values are clamped to the control's
    // range and discrete controls snapped to the nearest index.
    bool setControl(unsigned id, float value) noexcept;
    float control(unsigned id) const noexcept;

    // The adapter's two reset calls, as requests the worker carries out. Any
    // thread, wait-free.
    void resetIntegratedLoudness() noexcept;
    void resetTruePeakHold() noexcept;

    //==========================================================================
    // Audio thread only. Returns the frames queued (see SpectrumCapture).
    int capture(const float* left, const float* right, int numFrames) noexcept
    {
        return capture_.capture(left, right, numFrames);
    }

    //==========================================================================
    // Any thread, never blocks: copies the latest publication into `out`. False
    // only when a reader overlapped the worker's write for the whole retry
    // budget; `out` is then left as it was.
    bool snapshot(AnalyzerSnapshot& out) const noexcept { return published_.load(out); }

    // Changes with every publication; lets a polling reader skip the copy.
    unsigned snapshotSequence() const noexcept { return published_.sequence(); }

    // Not the audio thread: analyse everything captured so far and publish,
    // in the caller's thread. Blocks while a worker pass runs.
    void flush();

    // Frames the capture dropped since construction, all generations (any thread).
    std::int64_t droppedFrames() const noexcept { return capture_.droppedFrames(); }

private:
    friend struct SpectrumRuntimeTestAccess;

    struct Lifecycle
    {
        std::uint64_t generation;
        double sampleRate;
        int maxBlockSize;
        bool prepared;
    };

    void publishLifecycleLocked(bool prepared);
    void workerLoop();
    bool serviceLocked(std::size_t recordLimit);   // true when it stopped at the limit with records left
    void adoptLocked(const Lifecycle& lifecycle);
    bool applyControlsLocked();
    bool applyResetsLocked();
    void analyseLocked(const CaptureRecord& record);
    void publishLocked();
    ControlValues loadControls(std::uint64_t& serial) const noexcept;

    //==========================================================================
    // Control values and requests (any thread).
    std::array<std::atomic<float>, PARAM_COUNT> controls_;
    std::atomic<std::uint64_t> controlSerial_ { 0 };
    std::atomic<std::uint64_t> integratedResetRequests_ { 0 };
    std::atomic<std::uint64_t> truePeakResetRequests_ { 0 };
    static_assert(std::atomic<float>::is_always_lock_free && std::atomic<std::uint64_t>::is_always_lock_free,
                  "controls and requests may be set from the audio thread");

    // Lifecycle publication; writers serialized by lifecycleMutex_.
    std::mutex lifecycleMutex_;
    std::uint64_t generation_ = 0;
    double lastSampleRate_ = 0.0;      // a released generation keeps the last valid rate
    int lastMaxBlockSize_ = 1;
    duskaudio::SeqLock<Lifecycle> lifecycle_;

    SpectrumCapture capture_;

    // Worker state, guarded by workerMutex_ (the worker thread or flush()).
    std::mutex workerMutex_;
    SpectrumAnalysis analysis_;
    std::vector<float> scratchL_;
    std::vector<float> scratchR_;
    Lifecycle adopted_ {};
    ControlValues applied_ {};
    std::uint64_t appliedControlSerial_ = 0;
    std::uint64_t integratedResetsApplied_ = 0;
    std::uint64_t truePeakResetsApplied_ = 0;
    std::int64_t expectedStart_ = 0;           // clock position the next record should start at
    std::uint64_t gapCount_ = 0;
    std::int64_t gapFrames_ = 0;
    std::int64_t lastGapPosition_ = -1;
    bool integratedSpansGap_ = false;
    bool truePeakSpansGap_ = false;
    std::uint64_t serial_ = 0;
    AnalyzerSnapshot staging_ {};

    duskaudio::SeqLock<AnalyzerSnapshot> published_;

    std::atomic<bool> stopping_ { false };
    // Last: every member the thread touches is constructed before it starts.
    std::thread worker_;
};
} // namespace duskaudio::spectrum
