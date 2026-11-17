// Copyright (C) 2026 Dusk Audio - GNU GPL v3.0 or later (see repository LICENSE).
//
// Runtime stress test (GH #184, migration plan step 2). Everything at once, on
// real threads; also built under ThreadSanitizer and AddressSanitizer (see
// core/CMakeLists.txt).
//
// Phase 1, the capture queue alone: an audio thread pushes blocks of 1..3000
// frames whose samples encode their stream position, a consumer that stalls
// now and then pops them. Every sample must arrive intact and in place, and
// the gaps the consumer sees must add up to the frames the producer was told
// were dropped.
//
// Phase 2, the whole runtime with its worker, twice: with the default queue
// (audio paced at 4x real time) and with a tiny one (audio flat out, so the
// queue overflows constantly). Concurrently:
//   audio    blocks of random size (empty, tiny, normal, longer than the
//            declared maximum), passthrough checked on every block, no
//            allocation allowed; now and then a control change from here too
//   host     sessions of 20..120 ms: stops the audio, then prepare() at a random
//            rate and block size, release(), or an invalid prepare(); one session
//            in ten also calls prepare() while audio runs
//   params   setControl() with valid, out-of-range and non-finite values
//   resets   both reset requests
//   editors  readers that open, read snapshots (flat out or at 30 Hz) for
//            5..200 ms and close, up to three at a time
// Every snapshot read is checked: intact (digest), serial and generation never
// go back, position, frames and gap counts never go back within a generation,
// an unprepared state is empty, the gap fields agree, the controls are valid
// and match the FFT size, and no reset is acknowledged before it was
// requested. Most sessions end with an exact account: the host stops the
// audio, which waits for the queue to drain and stores a one-frame sentinel
// (so every drop is followed by stored audio), then flushes; the snapshot must
// then show the session's generation, every frame the audio offered as its
// position, and exactly the frames the capture refused as its gaps.
// Finally a runtime with a full queue is destroyed while its worker drains it.
//
// Usage: SpectrumCoreRuntimeStressTest [seconds per phase-2 run, default 4]

#include "AllocationProbe.hpp"
#include "RuntimeTestSupport.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <limits>
#include <list>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

using namespace runtime_test;
using Access = duskaudio::spectrum::SpectrumRuntimeTestAccess;
using Clock = std::chrono::steady_clock;

namespace
{
struct Lcg
{
    std::uint32_t state;
    std::uint32_t next() { return state = state * 1664525u + 1013904223u; }
    std::uint32_t below(std::uint32_t n) { return (next() >> 8) % n; }
    bool chance(std::uint32_t percent) { return below(100) < percent; }
};

// First problem seen by any thread, plus a count.
struct Problems
{
    std::mutex lock;
    std::string first;
    std::atomic<long> count { 0 };

    void report(const std::string& what)
    {
        if (count.fetch_add(1) == 0)
        {
            const std::lock_guard<std::mutex> guard(lock);
            first = what;
        }
    }

    std::string firstProblem()
    {
        const std::lock_guard<std::mutex> guard(lock);
        return first;
    }
};

//==============================================================================
// Phase 1: SpectrumCapture alone.
void captureQueueStress(double seconds)
{
    constexpr std::int64_t kWrap = 1 << 24;   // floats hold every integer below this exactly
    SpectrumCapture capture(16384, 64);
    capture.beginGeneration(1, true);

    std::atomic<bool> producing { true };
    std::atomic<std::int64_t> producedFrames { 0 }, refusedFrames { 0 }, producedRecords { 0 };
    std::thread producer([&] {
        Lcg rng { 0xC0FFEEu };
        std::vector<float> left(3000), right(3000);
        std::int64_t position = 0, refused = 0, records = 0;
        const auto end = Clock::now() + std::chrono::duration<double>(seconds);
        while (Clock::now() < end)
        {
            const int n = 1 + static_cast<int>(rng.below(3000));
            for (int i = 0; i < n; ++i)
            {
                left[static_cast<std::size_t>(i)] = static_cast<float>((position + i) % kWrap);
                right[static_cast<std::size_t>(i)] = -left[static_cast<std::size_t>(i)];
            }
            const int stored = capture.capture(left.data(), right.data(), n);
            refused += n - stored;
            records += stored > 0 ? 1 : 0;
            position += n;
        }
        producedFrames.store(position);
        refusedFrames.store(refused);
        producedRecords.store(records);
        producing.store(false, std::memory_order_release);
    });

    Lcg rng { 0xBEEFu };
    std::vector<float> left(static_cast<std::size_t>(capture.maxRecordFrames()));
    std::vector<float> right(left.size());
    std::int64_t expected = 0, gapFrames = 0, gaps = 0, records = 0, corrupt = 0, misplaced = 0;
    CaptureRecord record {};
    for (bool last = false;;)
    {
        const bool done = !producing.load(std::memory_order_acquire);
        while (capture.next(record, left.data(), right.data()))
        {
            ++records;
            if (record.generation != 1 || record.start < expected || record.frames < 1 || record.frames > 3000)
                ++misplaced;
            if (record.start > expected)
            {
                ++gaps;
                gapFrames += record.start - expected;
            }
            for (int i = 0; i < record.frames; ++i)
            {
                const float want = static_cast<float>((record.start + i) % kWrap);
                if (left[static_cast<std::size_t>(i)] != want || right[static_cast<std::size_t>(i)] != -want)
                {
                    ++corrupt;
                    break;
                }
            }
            expected = record.start + record.frames;
            if (rng.chance(2))
                std::this_thread::sleep_for(std::chrono::microseconds(500));   // the worker falls behind
        }
        if (last)
            break;
        last = done;   // one more drain after the producer has finished
    }
    producer.join();

    const std::int64_t trailing = producedFrames.load() - expected;
    check(corrupt == 0 && misplaced == 0,
          "[queue] " + std::to_string(records) + " records popped while the producer ran: every sample intact and "
              "in place (" + std::to_string(corrupt) + " corrupt, " + std::to_string(misplaced) + " misplaced)");
    check(records == producedRecords.load() && gapFrames + trailing == refusedFrames.load()
              && capture.droppedFrames() == refusedFrames.load(),
          "[queue] " + std::to_string(gaps) + " gaps (" + std::to_string(gapFrames) + " frames) + "
              + std::to_string(trailing) + " trailing = the " + std::to_string(refusedFrames.load())
              + " frames the producer was refused; records popped = stored");
    check(gaps > 0, "[queue] the queue actually overflowed during the run");
}

//==============================================================================
// Phase 2: the runtime.
struct Session
{
    double rate = 48000.0;
    int maxBlock = 512;
    bool capturing = false;
    bool verify = false;
};

enum class Command { Stop, Run, Quit };

class RuntimeStress
{
public:
    RuntimeStress(const char* name, int captureFrames, int captureRecords, bool pacedAudio, double seconds)
        : name_(name), paced_(pacedAudio), seconds_(seconds)
    {
        SpectrumAnalyzerRuntime::Options options;
        options.captureFrames = captureFrames;
        options.captureRecords = captureRecords;
        runtime_ = std::make_unique<SpectrumAnalyzerRuntime>(options);
    }

    void run()
    {
        std::thread audio([this] { audioThread(); });
        std::thread params([this] { paramThread(); });
        std::thread resets([this] { resetThread(); });
        std::thread editors([this] { editorManager(); });
        hostThread();   // runs the sessions, then stops everything
        audio.join();
        params.join();
        resets.join();
        editors.join();
        report();
    }

private:
    //--------------------------------------------------------------------------
    void hostThread()
    {
        Lcg rng { 0x5E55u };
        const double rates[] = { 44100.0, 48000.0, 88200.0, 96000.0, 192000.0 };
        const int blocks[] = { 32, 64, 256, 512, 1024, 4096 };
        const auto end = Clock::now() + std::chrono::duration<double>(seconds_);
        while (Clock::now() < end)
        {
            Session next;
            next.rate = rates[rng.below(5)];
            next.maxBlock = blocks[rng.below(6)];
            const std::uint32_t action = rng.below(100);
            if (action < 85)
                next.capturing = runtime_->prepare(next.rate, next.maxBlock);
            else if (action < 92)
                runtime_->release();
            else
                runtime_->prepare(rng.chance(50) ? std::numeric_limits<double>::quiet_NaN() : 1e12, next.maxBlock);
            ++generation_;
            const bool racy = rng.chance(10);
            next.verify = next.capturing && !racy && rng.chance(80);

            session_ = next;
            command_.store(Command::Run, std::memory_order_release);
            while (!audioRunning_.load(std::memory_order_acquire))
                std::this_thread::yield();

            const auto length = std::chrono::milliseconds(20 + rng.below(100));
            if (racy)
            {
                // A host breaking the contract: lifecycle calls while audio runs.
                std::this_thread::sleep_for(length / 2);
                runtime_->prepare(next.rate, next.maxBlock);
                ++generation_;
                std::this_thread::sleep_for(length / 2);
            }
            else
            {
                std::this_thread::sleep_for(length);
            }

            command_.store(Command::Stop, std::memory_order_release);
            while (audioRunning_.load(std::memory_order_acquire))
                std::this_thread::yield();
            ++sessions_;
            if (next.verify)
                verifySession();
        }
        command_.store(Command::Quit, std::memory_order_release);
        done_.store(true, std::memory_order_release);
    }

    // The audio thread has stopped after storing a sentinel; everything it
    // offered this generation is either analysed or a counted gap.
    void verifySession()
    {
        runtime_->flush();
        const AnalyzerSnapshot s = latest(*runtime_);
        const std::int64_t offered = offered_.load(std::memory_order_acquire);
        const std::int64_t refused = refused_.load(std::memory_order_acquire);
        if (!sentinelStored_.load(std::memory_order_acquire))
            problems_.report("session " + std::to_string(sessions_) + ": the queue never drained for the sentinel");
        else if (s.generation != generation_ || !s.prepared || s.position != offered || s.droppedFrames != refused
                 || (refused == 0) != (s.gapCount == 0))
            problems_.report("session " + std::to_string(sessions_) + ": generation " + std::to_string(s.generation)
                             + " (want " + std::to_string(generation_) + "), position " + std::to_string(s.position)
                             + " (offered " + std::to_string(offered) + "), dropped " + std::to_string(s.droppedFrames)
                             + " (refused " + std::to_string(refused) + ")");
        ++verified_;
        refusedTotal_ += refused;
        gapsTotal_ += static_cast<std::int64_t>(s.gapCount);
    }

    //--------------------------------------------------------------------------
    void audioThread()
    {
        Lcg rng { 0xA0D10u };
        std::vector<float> left(2 * 4096 + 1), right(left.size()), leftCopy(left.size()), rightCopy(left.size());
        for (;;)
        {
            Command c;
            while ((c = command_.load(std::memory_order_acquire)) == Command::Stop)
                std::this_thread::sleep_for(std::chrono::microseconds(100));
            if (c == Command::Quit)
                return;

            const Session session = session_;
            std::int64_t offered = 0, refused = 0;
            sentinelStored_.store(false, std::memory_order_relaxed);
            audioRunning_.store(true, std::memory_order_release);
            while (command_.load(std::memory_order_acquire) == Command::Run)
            {
                const std::uint32_t kind = rng.below(100);
                int n = 1 + static_cast<int>(rng.below(static_cast<std::uint32_t>(session.maxBlock)));
                if (kind < 5)
                    n = 0;
                else if (kind < 10)
                    n = 1 + static_cast<int>(rng.below(16));
                else if (kind < 15)
                    n = session.maxBlock + 1 + static_cast<int>(rng.below(static_cast<std::uint32_t>(session.maxBlock)));
                for (int i = 0; i < n; ++i)
                {
                    left[static_cast<std::size_t>(i)] = static_cast<float>(static_cast<std::int32_t>(rng.next())) * 4.6e-10f;
                    right[static_cast<std::size_t>(i)] = 0.5f * left[static_cast<std::size_t>(i)] + 0.01f;
                }
                std::copy(left.begin(), left.begin() + n, leftCopy.begin());
                std::copy(right.begin(), right.begin() + n, rightCopy.begin());

                int stored = 0;
                std::size_t allocations = 0;
                {
                    allocation_probe::Watch watch;
                    stored = runtime_->capture(left.data(), right.data(), n);
                    if (rng.chance(3))
                        runtime_->setControl(rng.below(PARAM_COUNT), static_cast<float>(rng.below(1000)) / 100.0f);
                    allocations = watch.count();
                }
                if (allocations != 0)
                    problems_.report("audio thread allocated " + std::to_string(allocations) + " times");
                if (!std::equal(left.begin(), left.begin() + n, leftCopy.begin())
                    || !std::equal(right.begin(), right.begin() + n, rightCopy.begin()))
                    problems_.report("capture() changed the audio");
                ++blocks_;
                if (session.capturing)
                {
                    offered += n;
                    refused += n - stored;
                }
                if (paced_ && n > 0)
                    std::this_thread::sleep_for(std::chrono::duration<double>(n / session.rate / 4.0));
            }

            if (session.verify)
            {
                // Wait for the worker to drain, then store one frame so that a
                // trailing drop is followed by stored audio.
                const auto deadline = Clock::now() + std::chrono::seconds(10);
                while (Access::queuedRecords(*runtime_) != 0 && Clock::now() < deadline)
                    std::this_thread::sleep_for(std::chrono::microseconds(200));
                const float one[1] = { 0.25f };
                const int stored = runtime_->capture(one, one, 1);
                offered += 1;
                refused += 1 - stored;
                sentinelStored_.store(stored == 1, std::memory_order_relaxed);
            }
            offered_.store(offered, std::memory_order_relaxed);
            refused_.store(refused, std::memory_order_relaxed);
            audioRunning_.store(false, std::memory_order_release);
        }
    }

    void paramThread()
    {
        Lcg rng { 0x9A7A11u };
        const float odd[] = { std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity(),
                              -std::numeric_limits<float>::infinity(), -1000.0f, 1000.0f, -0.0f };
        while (!done_.load(std::memory_order_acquire))
        {
            const unsigned id = rng.below(PARAM_COUNT);
            const ParameterSpec& spec = parameterSpecs[id];
            const float value = rng.chance(15) ? odd[rng.below(6)]
                              : spec.minimum + (spec.maximum - spec.minimum) * static_cast<float>(rng.below(1001)) / 1000.0f;
            runtime_->setControl(id, value);
            std::this_thread::sleep_for(std::chrono::microseconds(rng.below(2000)));
        }
    }

    void resetThread()
    {
        Lcg rng { 0x7E5E7u };
        while (!done_.load(std::memory_order_acquire))
        {
            if (rng.chance(50))
            {
                integratedRequests_.fetch_add(1, std::memory_order_acq_rel);
                runtime_->resetIntegratedLoudness();
            }
            else
            {
                truePeakRequests_.fetch_add(1, std::memory_order_acq_rel);
                runtime_->resetTruePeakHold();
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1 + rng.below(20)));
        }
    }

    //--------------------------------------------------------------------------
    void editorManager()
    {
        Lcg rng { 0xED170Bu };
        std::list<std::thread> open;
        std::list<std::atomic<bool>> finished;
        while (!done_.load(std::memory_order_acquire))
        {
            // Close the editors that are done.
            auto f = finished.begin();
            for (auto t = open.begin(); t != open.end();)
            {
                if (f->load(std::memory_order_acquire))
                {
                    t->join();
                    t = open.erase(t);
                    f = finished.erase(f);
                }
                else
                {
                    ++t;
                    ++f;
                }
            }
            if (open.size() < 3)
            {
                finished.emplace_back(false);
                std::atomic<bool>& flag = finished.back();
                const auto lifetime = std::chrono::milliseconds(5 + rng.below(195));
                const bool flatOut = rng.chance(50);
                open.emplace_back([this, &flag, lifetime, flatOut] {
                    editor(lifetime, flatOut);
                    flag.store(true, std::memory_order_release);
                });
                ++editorsOpened_;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1 + rng.below(10)));
        }
        for (auto& t : open)
            t.join();
    }

    void editor(std::chrono::milliseconds lifetime, bool flatOut)
    {
        const auto end = Clock::now() + lifetime;
        AnalyzerSnapshot previous = blankSnapshot(), s = blankSnapshot();
        bool havePrevious = false;
        unsigned lastSequence = 0;
        while (Clock::now() < end)
        {
            if (!flatOut)
            {
                if (runtime_->snapshotSequence() == lastSequence)
                {
                    std::this_thread::sleep_for(std::chrono::milliseconds(33));
                    continue;
                }
                lastSequence = runtime_->snapshotSequence();
            }
            std::size_t allocations = 0;
            bool loaded = false;
            {
                allocation_probe::Watch watch;
                loaded = runtime_->snapshot(s);
                allocations = watch.count();
            }
            if (allocations != 0)
                problems_.report("snapshot() allocated");
            if (!loaded)
            {
                ++readMisses_;
                continue;
            }
            validate(s, havePrevious ? &previous : nullptr);
            previous = s;
            havePrevious = true;
            ++snapshotsChecked_;
        }
    }

    void validate(const AnalyzerSnapshot& s, const AnalyzerSnapshot* previous)
    {
        // Read the request counters after the snapshot: it cannot acknowledge
        // more than had been requested by now.
        const std::uint64_t integratedAsked = integratedRequests_.load(std::memory_order_acquire);
        const std::uint64_t truePeakAsked = truePeakRequests_.load(std::memory_order_acquire);
        const std::string at = "serial " + std::to_string(s.serial) + ": ";
        if (!snapshotIntact(s))
            return problems_.report(at + "torn or corrupt (digest)");
        if (previous != nullptr)
        {
            if (s.serial < previous->serial || s.generation < previous->generation)
                return problems_.report(at + "serial or generation went back");
            if (s.serial == previous->serial && std::memcmp(&s, previous, sizeof s) != 0)
                return problems_.report(at + "one serial, two contents");
            if (s.generation == previous->generation
                && (s.position < previous->position || s.fftFrames < previous->fftFrames
                    || s.gapCount < previous->gapCount || s.droppedFrames < previous->droppedFrames))
                return problems_.report(at + "position, frames or gaps went back within a generation");
        }
        if (!s.prepared && (s.position != 0 || s.fftFrames != 0 || s.gapCount != 0))
            return problems_.report(at + "an unprepared state holds analysis");
        if ((s.gapCount == 0) != (s.droppedFrames == 0) || (s.gapCount == 0) != (s.lastGapPosition == -1)
            || s.lastGapPosition > s.position
            || ((s.integratedSpansGap || s.truePeakSpansGap || s.momentarySpansGap) && s.gapCount == 0))
            return problems_.report(at + "inconsistent gap fields");
        for (unsigned id = 0; id < PARAM_COUNT; ++id)
        {
            const ParameterSpec& spec = parameterSpecs[id];
            const float v = s.controls[id];
            if (!(v >= spec.minimum && v <= spec.maximum)
                || (spec.kind != ParameterKind::Continuous && v != std::round(v)))
                return problems_.report(at + "control " + spec.id + " = " + std::to_string(v));
        }
        if (s.fftSize != (2048 << static_cast<int>(s.controls[PARAM_FFT_RESOLUTION])))
            return problems_.report(at + "FFT size does not match its control");
        if (s.integratedResets > integratedAsked || s.truePeakResets > truePeakAsked)
            return problems_.report(at + "a reset acknowledged before it was requested");
    }

    //--------------------------------------------------------------------------
    void report()
    {
        const std::string tag = std::string("[stress ") + name_ + "] ";
        check(problems_.count.load() == 0,
              tag + std::to_string(sessions_) + " sessions, " + std::to_string(blocks_.load()) + " audio blocks, "
                  + std::to_string(editorsOpened_.load()) + " editors opened and closed, "
                  + std::to_string(snapshotsChecked_.load()) + " snapshots checked (" + std::to_string(readMisses_.load())
                  + " bounded read misses), " + std::to_string(integratedRequests_.load() + truePeakRequests_.load())
                  + " reset requests: " + (problems_.count.load() == 0 ? std::string("no violation")
                                                                       : std::to_string(problems_.count.load())
                                                                             + " violations, first: " + problems_.firstProblem()));
        check(verified_ > 0 && problems_.count.load() == 0,
              tag + std::to_string(verified_) + " sessions accounted exactly (position = frames offered, gaps = "
                  "frames refused): " + std::to_string(refusedTotal_) + " frames refused in " + std::to_string(gapsTotal_)
                  + " gaps");
        check(snapshotsChecked_.load() > 0 && editorsOpened_.load() > 1, tag + "editors actually opened and read");
    }

    const char* name_;
    const bool paced_;
    const double seconds_;
    std::unique_ptr<SpectrumAnalyzerRuntime> runtime_;

    // Host <-> audio handshake. session_ is written before Run is released and
    // read after it is acquired; the counters the other way round.
    std::atomic<Command> command_ { Command::Stop };
    std::atomic<bool> audioRunning_ { false };
    std::atomic<bool> done_ { false };
    Session session_;
    std::atomic<std::int64_t> offered_ { 0 }, refused_ { 0 };
    std::atomic<bool> sentinelStored_ { false };

    // Host thread only.
    std::uint64_t generation_ = 0;
    long sessions_ = 0, verified_ = 0;
    std::int64_t refusedTotal_ = 0, gapsTotal_ = 0;

    std::atomic<long> blocks_ { 0 }, editorsOpened_ { 0 }, snapshotsChecked_ { 0 }, readMisses_ { 0 };
    std::atomic<std::uint64_t> integratedRequests_ { 0 }, truePeakRequests_ { 0 };
    Problems problems_;
};

//==============================================================================
// Destroying a runtime whose worker is busy with a full queue must not wait
// for the backlog.
void teardownUnderLoad()
{
    std::vector<float> block(32, 0.1f);
    double worst = 0.0;
    for (int round = 0; round < 5; ++round)
    {
        auto runtime = std::make_unique<SpectrumAnalyzerRuntime>();
        runtime->prepare(192000.0, 32);
        for (int b = 0; b < 4096; ++b)
            runtime->capture(block.data(), block.data(), 32);
        const auto start = Clock::now();
        runtime.reset();
        worst = std::max(worst, std::chrono::duration<double>(Clock::now() - start).count());
    }
    char buf[160];
    std::snprintf(buf, sizeof buf, "[teardown] a runtime with 4096 queued blocks is destroyed in at most %.1f ms (limit 1000 ms)",
                  worst * 1000.0);
    check(worst < 1.0, buf);
}
} // namespace

int main(int argc, char** argv)
{
    const double seconds = argc > 1 ? std::atof(argv[1]) : 4.0;
    if (!(seconds > 0.0))
    {
        std::printf("usage: %s [seconds per phase-2 run]\n", argv[0]);
        return 2;
    }
    captureQueueStress(std::min(seconds, 2.0));
    RuntimeStress("default queue, paced audio", SpectrumCapture::kDefaultFrames, SpectrumCapture::kDefaultRecords, true,
                  seconds).run();
    RuntimeStress("8192-frame queue, audio flat out", 8192, 32, false, seconds).run();
    teardownUnderLoad();
    return finish("RUNTIME STRESS HOLDS", "RUNTIME STRESS BROKEN");
}
