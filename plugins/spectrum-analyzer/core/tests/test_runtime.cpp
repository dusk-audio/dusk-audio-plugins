// Copyright (C) 2026 Dusk Audio - GNU GPL v3.0 or later (see repository LICENSE).
//
// Runtime test (GH #184, migration plan step 2): the capture -> worker ->
// snapshot contract, deterministically. Every runtime here is built without its
// worker thread and analyses only when the test calls flush(), so each check
// knows exactly which audio the analysis has seen.
//
// Groups (run all, or one with --only <group>):
//   passthrough  capture() leaves the caller's buffers bit-identical
//   allocation   the audio-side API allocates nothing, on every path
//   no-lock      capture(), controls, resets and snapshot() complete while the
//                worker's and the lifecycle's locks are held elsewhere
//   no-analysis  capture() queues; only the worker analyses
//   lifecycle    generations: floors, stale audio discarded, clock restarted,
//                release, refused rates
//   overflow     bounded capture: whole blocks stored or dropped and counted;
//                the analysis equals the core fed the stored blocks only
//   gaps         every gap surfaced: count, frames, position and which
//                readings span it, cleared only by the matching reset
//   controls     entry validation and snapping; applied by the worker
//   resets       the adapter's reset calls, carried out by the worker
//   snapshot     a reader gets the latest publication, never the live state
// Each group has a failure control in core/CMakeLists.txt: a copy of the
// runtime with one deliberate defect, which this group must reject.
//
// Usage: SpectrumCoreRuntimeTest [--only <group>]

#include "AllocationProbe.hpp"
#include "CaptureStimulus.hpp"
#include "RuntimeTestSupport.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <limits>
#include <thread>
#include <vector>

using namespace runtime_test;
using Access = duskaudio::spectrum::SpectrumRuntimeTestAccess;
using spectrum_capture::StereoProgramme;

namespace
{
constexpr int kRate = 48000;
constexpr int kBlock = 480;   // 10 ms

const StereoProgramme& programme()
{
    static const StereoProgramme p = spectrum_capture::makeProgramme(kRate);
    return p;
}

// A reference core: SpectrumAnalysis driven synchronously, the way the
// equivalence test proves the adapter drives it.
std::unique_ptr<SpectrumAnalysis> referenceAnalysis(double rate, int maxBlock, const ControlValues& controls)
{
    auto analysis = std::make_unique<SpectrumAnalysis>();
    analysis->prepare(rate, maxBlock, controls);
    return analysis;
}

AnalyzerSnapshot readingsOf(const SpectrumAnalysis& analysis)
{
    AnalyzerSnapshot s = blankSnapshot();
    analysis.read(s);
    return s;
}

// Feeds consecutive programme frames to a runtime (and optionally a reference).
struct Feeder
{
    std::size_t at;

    int capture(SpectrumAnalyzerRuntime& r, int frames)
    {
        const auto& p = programme();
        const int stored = r.capture(p.left.data() + at, p.right.data() + at, frames);
        at += static_cast<std::size_t>(frames);
        return stored;
    }

    // The same frames into the reference, as one block.
    void feed(SpectrumAnalysis& reference, int frames)
    {
        const auto& p = programme();
        reference.processBlock(p.left.data() + at, p.right.data() + at, frames);
    }
};

// A deterministic stereo signal with no zero sample, so any write shows.
struct NonZeroSignal
{
    std::vector<float> left, right;
    explicit NonZeroSignal(int frames) : left(static_cast<std::size_t>(frames)), right(static_cast<std::size_t>(frames))
    {
        for (int i = 0; i < frames; ++i)
        {
            left[static_cast<std::size_t>(i)] = 0.25f + 0.5f * static_cast<float>(i % 97) / 97.0f;
            right[static_cast<std::size_t>(i)] = -0.2f - 0.6f * static_cast<float>(i % 89) / 89.0f;
        }
    }
};

bool atFloor(const AnalyzerSnapshot& s, float kFloor)
{
    const bool traces = std::all_of(s.display.begin(), s.display.end(), [](float v) { return sameBits(v, -100.0f); })
                     && std::all_of(s.peakHold.begin(), s.peakHold.end(), [](float v) { return sameBits(v, -100.0f); });
    return traces && s.fftFrames == 0 && sameBits(s.momentary, -100.0f) && sameBits(s.shortTerm, -100.0f)
        && sameBits(s.integrated, -100.0f) && sameBits(s.loudnessRange, 0.0f)
        && sameBits(s.kLevelL, kFloor) && sameBits(s.kLevelR, kFloor) && sameBits(s.kLevelMono, kFloor)
        && sameBits(s.kPeakHoldL, kFloor) && sameBits(s.kPeakHoldR, kFloor)
        && sameBits(s.truePeakL, -100.0f) && sameBits(s.truePeakR, -100.0f) && !s.clipped
        && sameBits(s.correlation, 0.0f) && sameBits(s.correlationRaw, 0.0f);
}

bool noGap(const AnalyzerSnapshot& s)
{
    return s.gapCount == 0 && s.droppedFrames == 0 && s.lastGapPosition == -1 && !s.integratedSpansGap
        && !s.truePeakSpansGap && !s.momentarySpansGap && !s.shortTermSpansGap;
}

std::string positionText(const AnalyzerSnapshot& s)
{
    return "generation " + std::to_string(s.generation) + ", position " + std::to_string(s.position) + ", gaps "
         + std::to_string(s.gapCount) + " (" + std::to_string(s.droppedFrames) + " frames, last at "
         + std::to_string(s.lastGapPosition) + ")";
}

//==============================================================================
void testPassthrough()
{
    const NonZeroSignal signal(70000);
    // Copies a slice, captures it, and compares against the untouched copy.
    const auto untouched = [&](SpectrumAnalyzerRuntime& r, int frames, bool mono) {
        std::vector<float> left(signal.left.begin(), signal.left.begin() + frames);
        std::vector<float> right(signal.right.begin(), signal.right.begin() + frames);
        const std::vector<float> leftBefore = left, rightBefore = right;
        r.capture(left.data(), mono ? left.data() : right.data(), frames);
        return std::memcmp(left.data(), leftBefore.data(), left.size() * sizeof(float)) == 0
            && std::memcmp(right.data(), rightBefore.data(), right.size() * sizeof(float)) == 0;
    };

    auto r = manualRuntime();
    check(untouched(*r, 512, false), "[passthrough] unprepared: capture() leaves both buffers bit-identical");
    r->prepare(kRate, 512);
    bool stored = true;
    for (const int frames : { 512, 1, 7, 4096 })
        stored = stored && untouched(*r, frames, false);
    check(stored, "[passthrough] stored blocks of 512, 1, 7 and 4096 frames: both buffers bit-identical");
    check(untouched(*r, 512, true), "[passthrough] mono (one buffer as both channels): bit-identical");
    check(untouched(*r, 70000, false), "[passthrough] a 70000-frame block (split into records): bit-identical");

    auto full = manualRuntime(1024, 4);
    full->prepare(kRate, 1024);
    full->capture(signal.left.data(), signal.right.data(), 1024);
    check(untouched(*full, 512, false), "[passthrough] a block dropped by a full queue: bit-identical");
}

//==============================================================================
void testAllocation()
{
    check(allocation_probe::positiveControl(), "[allocation] the probe counts a scalar and an array allocation");

    const NonZeroSignal signal(70000);
    auto unprepared = manualRuntime();
    auto r = manualRuntime();
    auto small = manualRuntime(2048, 4);
    r->prepare(kRate, 512);
    small->prepare(kRate, 512);
    AnalyzerSnapshot out = blankSnapshot();

    std::size_t allocations = 0;
    {
        allocation_probe::Watch watch;
        unprepared->capture(signal.left.data(), signal.right.data(), 512);
        r->capture(signal.left.data(), signal.right.data(), 512);              // adopts the generation
        for (int b = 0; b < 100; ++b)
            r->capture(signal.left.data() + b, signal.right.data() + b, 512);
        for (int b = 0; b < 8; ++b)
            small->capture(signal.left.data(), signal.right.data(), 1000);    // fills, then drops
        r->capture(signal.left.data(), signal.right.data(), 70000);            // split into records
        r->capture(signal.left.data(), signal.right.data(), 0);
        r->capture(nullptr, signal.right.data(), 512);
        r->setControl(PARAM_SLOPE, 1.5f);
        r->setControl(PARAM_CHANNEL_MODE, std::numeric_limits<float>::quiet_NaN());
        r->resetIntegratedLoudness();
        r->resetTruePeakHold();
        r->snapshot(out);
        (void)r->snapshotSequence();
        (void)r->droppedFrames();
        allocations = watch.count();
    }
    check(allocations == 0,
          "[allocation] capture() (unprepared, adopting, stored, dropped, split, empty, null), setControl, "
          "the reset requests and snapshot(): " + std::to_string(allocations) + " allocations");
}

//==============================================================================
void testNoLock()
{
    const NonZeroSignal signal(4096);
    auto r = manualRuntime();
    r->prepare(kRate, 256);

    std::lock_guard<std::mutex> worker(Access::workerMutex(*r));
    std::lock_guard<std::mutex> lifecycle(Access::lifecycleMutex(*r));
    std::atomic<bool> audioDone { false }, readerDone { false };
    std::thread audio([&] {
        for (int b = 0; b < 1000; ++b)
        {
            r->capture(signal.left.data() + (b % 16), signal.right.data() + (b % 16), 256);
            r->setControl(PARAM_SMOOTHING, static_cast<float>(b % 100) / 100.0f);
            r->resetIntegratedLoudness();
            r->resetTruePeakHold();
        }
        audioDone.store(true, std::memory_order_release);
    });
    std::thread reader([&] {
        AnalyzerSnapshot s = blankSnapshot();
        for (int i = 0; i < 1000; ++i)
            r->snapshot(s);
        readerDone.store(true, std::memory_order_release);
    });

    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while ((!audioDone.load(std::memory_order_acquire) || !readerDone.load(std::memory_order_acquire))
           && std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    const bool audioFinished = audioDone.load(std::memory_order_acquire);
    const bool readerFinished = readerDone.load(std::memory_order_acquire);
    check(audioFinished, "[no-lock] audio thread: 1000 x (capture, setControl, two reset requests) finished "
                         "within 2 s while the worker and lifecycle locks were held");
    check(readerFinished, "[no-lock] reader: 1000 x snapshot() finished within 2 s while the locks were held");
    if (!audioFinished || !readerFinished)
    {
        // A blocked thread cannot be joined; end the process instead of hanging.
        std::printf("\nRUNTIME BROKEN (a thread is blocked on a lock)\n");
        std::fflush(stdout);
        std::_Exit(1);
    }
    audio.join();
    reader.join();
}

//==============================================================================
void testNoAnalysis()
{
    auto r = manualRuntime();
    r->prepare(kRate, kBlock);
    r->flush();
    const AnalyzerSnapshot before = latest(*r);
    const unsigned sequence = r->snapshotSequence();

    Feeder feed { 0 };
    for (int b = 0; b < 250; ++b)
        feed.capture(*r, kBlock);
    const std::int64_t clock = Access::analysedClock(*r);
    const std::uint64_t queued = Access::queuedRecords(*r);
    const AnalyzerSnapshot after = latest(*r);
    check(clock == 0 && queued == 250,
          "[no-analysis] 250 captured blocks wait in the queue (" + std::to_string(queued)
              + " queued); the analysis has seen " + std::to_string(clock) + " frames");
    check(r->snapshotSequence() == sequence && std::memcmp(&before, &after, sizeof before) == 0,
          "[no-analysis] capture() publishes nothing: the snapshot is unchanged");

    r->flush();
    check(Access::analysedClock(*r) == 250 * kBlock && Access::queuedRecords(*r) == 0
              && latest(*r).position == 250 * kBlock,
          "[no-analysis] flush() analyses all 250 blocks (120000 frames) and publishes them");
}

//==============================================================================
void testLifecycle()
{
    const auto r = manualRuntime();
    const AnalyzerSnapshot initial = latest(*r);
    check(initial.serial == 1 && initial.generation == 0 && !initial.prepared && initial.sampleRate == 0.0
              && initial.position == 0 && noGap(initial) && atFloor(initial, -86.0f) && snapshotIntact(initial)
              && initial.controls == defaultControlValues() && initial.fftSize == 4096,
          "[lifecycle] a new runtime publishes generation 0: unprepared, every reading at its floor, "
          "the descriptor's default controls (peak hold Off), FFT 4096");

    check(r->prepare(kRate, kBlock), "[lifecycle] prepare(48000) is accepted");
    r->flush();
    AnalyzerSnapshot s = latest(*r);
    check(s.generation == 1 && s.prepared && s.sampleRate == kRate && s.position == 0 && atFloor(s, -86.0f),
          "[lifecycle] the worker adopts generation 1 at 48 kHz with every reading at its floor");

    // The reference core lives through the same history (the output RMS
    // accumulators carry across prepare, as the adapter's do).
    auto reference = referenceAnalysis(kRate, kBlock, defaultControlValues());
    Feeder feed { 0 };
    for (int b = 0; b < 100; ++b)
    {
        feed.feed(*reference, kBlock);
        feed.capture(*r, kBlock);
    }
    r->flush();
    s = latest(*r);
    check(s.position == 100 * kBlock && noGap(s),
          "[lifecycle] 100 blocks later: " + positionText(s) + " (want position 48000, no gap)");

    // Audio queued under a generation that is then replaced is discarded.
    const StereoProgramme p441 = spectrum_capture::makeProgramme(44100);
    const StereoProgramme p96 = spectrum_capture::makeProgramme(96000);
    r->prepare(44100, 441);
    for (int b = 0; b < 100; ++b)
        r->capture(p441.left.data() + b * 441, p441.right.data() + b * 441, 441);
    r->prepare(96000, 960);
    reference->prepare(96000, 960, defaultControlValues());
    for (int b = 0; b < 80; ++b)
    {
        r->capture(p96.left.data() + b * 960, p96.right.data() + b * 960, 960);
        reference->processBlock(p96.left.data() + b * 960, p96.right.data() + b * 960, 960);
    }
    r->flush();
    s = latest(*r);
    check(s.generation == 3 && s.sampleRate == 96000.0 && s.position == 80 * 960 && noGap(s)
              && sameReadings(s, readingsOf(*reference)),
          "[lifecycle] 100 blocks of a replaced 44.1 kHz generation are discarded: generation 3 at 96 kHz "
          "reads exactly the core fed its own 80 blocks (" + positionText(s) + ")");

    // Each generation restarts the clock.
    r->prepare(kRate, kBlock);
    feed.at = 0;
    for (int b = 0; b < 10; ++b)
        feed.capture(*r, kBlock);
    r->flush();
    r->prepare(kRate, kBlock);
    for (int b = 0; b < 3; ++b)
        feed.capture(*r, kBlock);
    r->flush();
    s = latest(*r);
    check(s.generation == 5 && s.position == 3 * kBlock && noGap(s),
          "[lifecycle] prepared again after 10 blocks, 3 blocks in: " + positionText(s)
              + " (want generation 5, position 1440, no gap: the clock restarts)");

    // release(): floors, nothing captured, the output meter keeps its last readings (as the adapter's does).
    const AnalyzerSnapshot beforeRelease = s;
    r->release();
    check(r->capture(programme().left.data(), programme().right.data(), kBlock) == 0
              && Access::queuedRecords(*r) == 0,
          "[lifecycle] after release() capture() stores nothing");
    r->flush();
    s = latest(*r);
    check(s.generation == 6 && !s.prepared && s.position == 0 && s.sampleRate == kRate && atFloor(s, -86.0f)
              && sameBits(s.outputLevelL, beforeRelease.outputLevelL)
              && sameBits(s.outputLevelR, beforeRelease.outputLevelR) && sameBits(s.rmsLevel, beforeRelease.rmsLevel),
          "[lifecycle] release(): generation 6 unprepared, every analyser at its floor; output peak and RMS "
          "keep their last readings (the adapter never resets them)");

    // Rates the analysers cannot run at are refused and stop the capture.
    bool refused = true;
    const double bad[] = { std::numeric_limits<double>::quiet_NaN(), std::numeric_limits<double>::infinity(),
                           -std::numeric_limits<double>::infinity(), 0.0, -48000.0, 7999.0, 768001.0, 1e12 };
    for (const double rate : bad)
    {
        r->prepare(kRate, kBlock);
        const bool accepted = r->prepare(rate, kBlock);
        const int stored = r->capture(programme().left.data(), programme().right.data(), kBlock);
        r->flush();
        refused = refused && !accepted && stored == 0 && !latest(*r).prepared;
    }
    check(refused, "[lifecycle] prepare() refuses NaN, +-inf, 0, -48000, 7999, 768001 and 1e12 Hz and stops "
                   "capturing (as release())");
    check(r->prepare(8000.0, 64) && r->prepare(768000.0, 64) && r->prepare(44100.0, 64),
          "[lifecycle] prepare() accepts 8000 and 768000 Hz, the ends of its range");
}

//==============================================================================
void testOverflow()
{
    // 4096 frames, 64 records: four 1000-frame blocks leave 96 frames free.
    auto r = manualRuntime(4096, 64);
    r->prepare(kRate, 1000);
    r->flush();
    auto reference = referenceAnalysis(kRate, 1000, defaultControlValues());
    Feeder feed { 2 * kRate };   // the -18 dBFS tone: readings well above their floors

    int stored = 0;
    for (int b = 0; b < 4; ++b)
    {
        feed.feed(*reference, 1000);
        stored += feed.capture(*r, 1000);
    }
    const int over = feed.capture(*r, 97);       // one more than fits: dropped whole
    reference->skip(97);
    feed.feed(*reference, 96);
    const int exact = feed.capture(*r, 96);      // exactly what fits: stored whole
    const int full = feed.capture(*r, 1000);     // queue full: dropped whole
    reference->skip(1000);
    check(stored == 4000 && over == 0 && exact == 96 && full == 0 && r->droppedFrames() == 1097,
          "[overflow] a 4096-frame queue stores 4 x 1000 frames, drops a 97-frame block whole, stores a 96-frame "
          "block whole, drops 1000 more: " + std::to_string(r->droppedFrames()) + " frames dropped (want 1097)");

    r->flush();
    AnalyzerSnapshot s = latest(*r);
    check(s.position == 4193 && s.gapCount == 1 && s.droppedFrames == 97 && s.lastGapPosition == 4097,
          "[overflow] drained: " + positionText(s)
              + " (want position 4193, one gap of 97 frames at 4097; the trailing 1000 are not yet followed by audio)");

    feed.feed(*reference, 1000);
    feed.capture(*r, 1000);
    r->flush();
    s = latest(*r);
    check(s.position == 6193 && s.gapCount == 2 && s.droppedFrames == 1097 && s.lastGapPosition == 5193
              && s.droppedFrames == r->droppedFrames(),
          "[overflow] after the next block: " + positionText(s)
              + " (want position 6193, 2 gaps, 1097 frames, as many as the capture dropped)");
    check(sameReadings(s, readingsOf(*reference)),
          "[overflow] the analysis equals the core fed only the stored blocks, its clock moved over the gaps");

    // The record ring is bounded too.
    auto records = manualRuntime(4096, 8);
    records->prepare(kRate, 1);
    int ones = 0;
    for (int b = 0; b < 9; ++b)
        ones += records->capture(programme().left.data() + b, programme().right.data() + b, 1);
    check(ones == 8 && records->droppedFrames() == 1,
          "[overflow] an 8-record queue stores 8 one-frame blocks and drops the 9th");

    // A block longer than a record is stored as consecutive records, each analysed as a block.
    auto big = manualRuntime(262144, 64);
    big->prepare(kRate, 4096);
    auto bigReference = referenceAnalysis(kRate, 4096, defaultControlValues());
    const int pieces[] = { 65536, 65536, 18928 };
    Feeder bigFeed { 0 };
    const int bigStored = bigFeed.capture(*big, 150000);
    bigFeed.at = 0;
    for (const int piece : pieces)
    {
        bigFeed.feed(*bigReference, piece);
        bigFeed.at += static_cast<std::size_t>(piece);
    }
    const std::uint64_t bigRecords = Access::queuedRecords(*big);
    big->flush();
    s = latest(*big);
    check(bigStored == 150000 && bigRecords == 3 && s.position == 150000 && noGap(s)
              && sameReadings(s, readingsOf(*bigReference)),
          "[overflow] a 150000-frame block is stored as 3 records (65536, 65536, 18928) and reads exactly the "
          "core fed those 3 blocks");

    auto tight = manualRuntime();
    tight->prepare(kRate, 4096);
    Feeder tightFeed { 0 };
    const int tightStored = tightFeed.capture(*tight, 200000);
    check(tightStored == 131072 && tight->droppedFrames() == 68928 && Access::queuedRecords(*tight) == 2,
          "[overflow] a 200000-frame block into the default 131072-frame queue: 2 records stored, "
          "68928 frames dropped");
}

//==============================================================================
void testGaps()
{
    auto r = manualRuntime(kRate, 1024);   // one second of 48 kHz audio
    r->prepare(kRate, kBlock);
    r->flush();
    Feeder feed { 2 * kRate };
    const auto blocks = [&](int count) {
        int stored = 0;
        for (int b = 0; b < count; ++b)
            stored += feed.capture(*r, kBlock);
        return stored;
    };

    const int filled = blocks(100);
    const int dropped = blocks(2);
    r->flush();
    AnalyzerSnapshot s = latest(*r);
    check(filled == 48000 && dropped == 0 && s.position == 48000 && noGap(s),
          "[gaps] 100 blocks fill the queue, 2 are dropped; drained, the analysis has seen no gap yet ("
              + positionText(s) + ")");

    blocks(1);
    r->flush();
    s = latest(*r);
    check(s.gapCount == 1 && s.droppedFrames == 960 && s.lastGapPosition == 48960 && s.position == 49440,
          "[gaps] the next stored block reveals the gap: " + positionText(s)
              + " (want 1 gap of 960 frames, resumed at 48960)");
    check(s.integratedSpansGap && s.truePeakSpansGap && s.momentarySpansGap && s.shortTermSpansGap,
          "[gaps] integrated/LRA, true peak, momentary and short-term are all flagged as spanning it");

    // The windows stop spanning the gap once they hold only post-gap audio:
    // 19200 frames (400 ms) and 144000 frames (3 s) at 48 kHz.
    blocks(38);   // 18720 frames since the gap
    r->flush();
    const AnalyzerSnapshot almostMomentary = latest(*r);
    blocks(1);    // 19200
    r->flush();
    const AnalyzerSnapshot momentaryClear = latest(*r);
    check(almostMomentary.momentarySpansGap && !momentaryClear.momentarySpansGap && momentaryClear.shortTermSpansGap,
          "[gaps] momentary spans the gap at 18720 frames after it and not at 19200 (its 400 ms window)");
    for (int chunk = 0; chunk < 7; ++chunk)
    {
        blocks(37);
        r->flush();
    }
    const AnalyzerSnapshot almostShortTerm = latest(*r);   // 19200 + 259 x 480 = 144000 - 480
    blocks(1);
    r->flush();
    const AnalyzerSnapshot shortTermClear = latest(*r);
    check(almostShortTerm.shortTermSpansGap && almostShortTerm.position - almostShortTerm.lastGapPosition == 143520
              && !shortTermClear.shortTermSpansGap,
          "[gaps] short-term spans the gap at 143520 frames after it and not at 144000 (its 3 s window)");
    check(shortTermClear.integratedSpansGap && shortTermClear.truePeakSpansGap && shortTermClear.gapCount == 1,
          "[gaps] integrated loudness and true peak still span it: only their resets end that");

    r->resetIntegratedLoudness();
    r->flush();
    s = latest(*r);
    check(!s.integratedSpansGap && s.truePeakSpansGap && s.gapCount == 1 && s.integratedResets == 1,
          "[gaps] resetIntegratedLoudness(): integrated no longer spans the gap; true peak still does; "
          "the gap stays counted");
    r->resetTruePeakHold();
    r->flush();
    s = latest(*r);
    check(!s.truePeakSpansGap && s.gapCount == 1, "[gaps] resetTruePeakHold(): true peak no longer spans it");

    blocks(101);   // the 101st is dropped
    r->flush();
    blocks(1);
    r->flush();
    s = latest(*r);
    check(s.gapCount == 2 && s.droppedFrames == 960 + 480 && s.integratedSpansGap && s.truePeakSpansGap
              && s.lastGapPosition == s.position - kBlock,
          "[gaps] a second gap: " + positionText(s) + "; integrated and true peak span a gap again");

    // A generation whose first block is dropped starts with a gap.
    blocks(100);
    r->prepare(kRate, kBlock);
    const int first = blocks(1);   // the queue still holds the old generation's 100 blocks
    r->flush();
    blocks(1);
    r->flush();
    s = latest(*r);
    check(first == 0 && s.gapCount == 1 && s.droppedFrames == kBlock && s.lastGapPosition == kBlock
              && s.position == 2 * kBlock,
          "[gaps] a new generation whose first block was dropped: " + positionText(s)
              + " (want 1 gap of 480 frames, resumed at 480)");

    r->prepare(kRate, kBlock);
    r->flush();
    check(noGap(latest(*r)), "[gaps] the next generation starts with no gap");
}

//==============================================================================
void testControls()
{
    auto r = manualRuntime();
    const float nan = std::numeric_limits<float>::quiet_NaN(), inf = std::numeric_limits<float>::infinity();
    check(!r->setControl(PARAM_COUNT, 1.0f) && !r->setControl(1000, 1.0f), "[controls] unknown ids are refused");
    check(!r->setControl(PARAM_SLOPE, nan) && !r->setControl(PARAM_SLOPE, inf) && !r->setControl(PARAM_SLOPE, -inf)
              && sameBits(r->control(PARAM_SLOPE), 0.0f),
          "[controls] NaN and +-inf are refused and leave the value as it was");

    struct Case { unsigned id; float in, want; const char* what; };
    const Case cases[] = {
        { PARAM_SMOOTHING, 2.0f, 1.0f, "smoothing 2 -> 1 (clamped)" },
        { PARAM_SMOOTHING, -1.0f, 0.0f, "smoothing -1 -> 0" },
        { PARAM_SMOOTHING, 0.537f, 0.537f, "smoothing 0.537 -> 0.537 (continuous: not snapped)" },
        { PARAM_SLOPE, -10.0f, -4.5f, "slope -10 -> -4.5" },
        { PARAM_DECAY_RATE, 1000.0f, 60.0f, "decay rate 1000 -> 60" },
        { PARAM_DISPLAY_MIN, -500.0f, -100.0f, "display min -500 -> -100" },
        { PARAM_CHANNEL_MODE, 1.6f, 2.0f, "channel mode 1.6 -> 2 (Mid)" },
        { PARAM_CHANNEL_MODE, 1.4f, 1.0f, "channel mode 1.4 -> 1 (Mono)" },
        { PARAM_CHANNEL_MODE, 2.5f, 3.0f, "channel mode 2.5 -> 3 (Side)" },
        { PARAM_CHANNEL_MODE, -0.4f, 0.0f, "channel mode -0.4 -> 0 (Stereo)" },
        { PARAM_FFT_RESOLUTION, 7.0f, 2.0f, "FFT resolution 7 -> 2 (8192)" },
        { PARAM_PEAK_HOLD, 0.7f, 1.0f, "peak hold 0.7 -> On" },
        { PARAM_PEAK_HOLD, 0.2f, 0.0f, "peak hold 0.2 -> Off" },
        { PARAM_K_SYSTEM_TYPE, 1.5f, 2.0f, "K-System 1.5 -> K-20" },
    };
    for (const Case& c : cases)
        check(r->setControl(c.id, c.in) && sameBits(r->control(c.id), c.want), "[controls] " + std::string(c.what));
    check(r->setControl(PARAM_SLOPE, -0.0f) && !std::signbit(r->control(PARAM_SLOPE)),
          "[controls] -0 is stored as +0 (the worker compares values to find changes)");

    // Changes reach the analysis through the worker, at its next pass.
    auto applied = manualRuntime();
    applied->prepare(kRate, kBlock);
    applied->flush();
    Feeder feed { 2 * kRate };
    auto reference = referenceAnalysis(kRate, kBlock, defaultControlValues());
    for (int b = 0; b < 50; ++b)
    {
        feed.feed(*reference, kBlock);
        feed.capture(*applied, kBlock);
    }
    applied->flush();
    applied->setControl(PARAM_FFT_RESOLUTION, 2.0f);
    applied->setControl(PARAM_K_SYSTEM_TYPE, 2.0f);
    const AnalyzerSnapshot pending = latest(*applied);
    // The audio captured after the change, before any pass.
    reference->applyControl(PARAM_FFT_RESOLUTION, 2.0f);
    reference->applyControl(PARAM_K_SYSTEM_TYPE, 2.0f);
    for (int b = 0; b < 100; ++b)
    {
        feed.feed(*reference, kBlock);
        feed.capture(*applied, kBlock);
    }
    applied->flush();
    const AnalyzerSnapshot done = latest(*applied);
    check(pending.fftSize == 4096 && sameBits(pending.controls[PARAM_FFT_RESOLUTION], 1.0f) && done.fftSize == 8192
              && sameBits(done.controls[PARAM_FFT_RESOLUTION], 2.0f) && sameBits(done.controls[PARAM_K_SYSTEM_TYPE], 2.0f),
          "[controls] FFT 8192 and K-20 take effect at the worker's next pass, not before");
    check(sameReadings(done, readingsOf(*reference)),
          "[controls] the 100 blocks captured after the change are analysed with it: equal to the core changed "
          "before them");

    // The descriptor's Off peak-hold default reaches the FFT.
    const AnalyzerSnapshot held = latest(*applied);
    const bool flat = std::all_of(held.peakHold.begin(), held.peakHold.end(), [](float v) { return sameBits(v, -100.0f); });
    const bool drawn = std::any_of(held.display.begin(), held.display.end(), [](float v) { return v > -100.0f; });
    check(flat && drawn, "[controls] default peak hold Off: the spectrum is drawn, the peak-hold trace stays at -100");
    applied->setControl(PARAM_PEAK_HOLD, 1.0f);
    for (int b = 0; b < 50; ++b)
        feed.capture(*applied, kBlock);
    applied->flush();
    const AnalyzerSnapshot on = latest(*applied);
    check(std::any_of(on.peakHold.begin(), on.peakHold.end(), [](float v) { return v > -100.0f; }),
          "[controls] peak hold On: the peak-hold trace rises");
}

//==============================================================================
void testResets()
{
    auto r = manualRuntime();
    r->prepare(kRate, kBlock);
    auto reference = referenceAnalysis(kRate, kBlock, defaultControlValues());
    Feeder feed { 0 };
    // Through the intersample over at 10-12 s: clip latched, integrated set.
    for (int b = 0; b < 1150; ++b)
    {
        feed.feed(*reference, kBlock);
        feed.capture(*r, kBlock);
        if (b % 100 == 99)
            r->flush();
    }
    r->flush();
    const AnalyzerSnapshot before = latest(*r);
    check(before.clipped && before.integrated > -100.0f && before.truePeakL > -100.0f,
          "[resets] before: clip latched, integrated loudness and true peak above their floors");

    r->resetIntegratedLoudness();
    r->resetTruePeakHold();
    const AnalyzerSnapshot requested = latest(*r);
    check(std::memcmp(&requested, &before, sizeof before) == 0,
          "[resets] a request alone changes nothing: the worker carries it out");
    r->flush();
    reference->resetIntegratedLoudness();
    reference->resetTruePeakHold();
    const AnalyzerSnapshot after = latest(*r);
    check(sameBits(after.integrated, -100.0f) && sameBits(after.loudnessRange, 0.0f)
              && sameBits(after.truePeakL, -100.0f) && sameBits(after.truePeakR, -100.0f) && !after.clipped
              && after.integratedResets == 1 && after.truePeakResets == 1,
          "[resets] after the pass: integrated -100, LRA 0, true peaks -100, clip latch cleared, both acknowledged");
    check(sameBits(after.momentary, before.momentary) && sameBits(after.shortTerm, before.shortTerm)
              && sameBits(after.kLevelMono, before.kLevelMono) && sameBits(after.correlation, before.correlation)
              && std::memcmp(after.display.data(), before.display.data(), sizeof after.display) == 0,
          "[resets] momentary, short-term, K-System, correlation and the spectrum are untouched");
    check(sameReadings(after, readingsOf(*reference)), "[resets] equal to the core given the same reset calls");

    for (int i = 0; i < 3; ++i)
        r->resetIntegratedLoudness();
    r->flush();
    const AnalyzerSnapshot coalesced = latest(*r);
    check(coalesced.integratedResets == 4 && sameReadings(coalesced, readingsOf(*reference)),
          "[resets] three pending requests are carried out as one reset and all acknowledged");

    // A request reaches every block captured after it.
    r->resetIntegratedLoudness();
    r->resetTruePeakHold();
    reference->resetIntegratedLoudness();
    reference->resetTruePeakHold();
    for (int b = 0; b < 100; ++b)
    {
        feed.feed(*reference, kBlock);
        feed.capture(*r, kBlock);
    }
    r->flush();
    check(sameReadings(latest(*r), readingsOf(*reference)),
          "[resets] the 100 blocks captured after a request are measured after the reset: equal to the core reset "
          "before them");

    r->resetIntegratedLoudness();
    r->prepare(kRate, kBlock);
    r->flush();
    check(latest(*r).integratedResets == 6,
          "[resets] a request pending at prepare() is acknowledged: the new generation is already reset");
}

//==============================================================================
void testSnapshot()
{
    auto r = manualRuntime();
    r->prepare(kRate, kBlock);
    Feeder feed { 2 * kRate };
    for (int b = 0; b < 200; ++b)
        feed.capture(*r, kBlock);
    r->flush();
    const AnalyzerSnapshot published = latest(*r);
    const unsigned sequence = r->snapshotSequence();
    check(snapshotIntact(published), "[snapshot] a publication carries a digest that verifies");

    // The worker analyses on; until it publishes, readers keep the old state.
    for (int b = 0; b < 100; ++b)
        feed.capture(*r, kBlock);
    const int analysed = Access::analyseWithoutPublishing(*r);
    const AnalyzerSnapshot live = Access::liveReadings(*r);
    const AnalyzerSnapshot stillPublished = latest(*r);
    check(analysed == 100 && !sameReadings(live, published),
          "[snapshot] the live analysers moved on by 100 blocks");
    check(std::memcmp(&stillPublished, &published, sizeof published) == 0 && r->snapshotSequence() == sequence,
          "[snapshot] snapshot() still returns the last publication, byte for byte: never the live analysers");

    AnalyzerSnapshot corrupt = published;
    corrupt.display[1000] += 1.0f;
    check(!snapshotIntact(corrupt), "[snapshot] the digest rejects a changed reading");
}

//==============================================================================
struct Group
{
    const char* name;
    void (*run)();
};

constexpr Group kGroups[] = {
    { "passthrough", testPassthrough }, { "allocation", testAllocation }, { "no-lock", testNoLock },
    { "no-analysis", testNoAnalysis },  { "lifecycle", testLifecycle },   { "overflow", testOverflow },
    { "gaps", testGaps },               { "controls", testControls },     { "resets", testResets },
    { "snapshot", testSnapshot },
};
} // namespace

int main(int argc, char** argv)
{
    const char* only = nullptr;
    if (argc == 3 && std::string(argv[1]) == "--only")
        only = argv[2];
    else if (argc != 1)
    {
        std::printf("usage: %s [--only <group>]\n", argv[0]);
        return 2;
    }
    bool ran = false;
    for (const Group& group : kGroups)
        if (only == nullptr || std::string(only) == group.name)
        {
            group.run();
            ran = true;
        }
    if (!ran)
    {
        std::printf("unknown group: %s\n", only);
        return 2;
    }
    return finish("RUNTIME HOLDS", "RUNTIME BROKEN");
}
