// Copyright (C) 2026 Dusk Audio - GNU GPL v3.0 or later (see repository LICENSE).
//
// Capture -> worker -> snapshot; see SpectrumAnalyzerRuntime.hpp.

#include "SpectrumAnalyzerRuntime.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>

namespace duskaudio::spectrum
{
SpectrumAnalyzerRuntime::SpectrumAnalyzerRuntime() : SpectrumAnalyzerRuntime(Options {}) {}

SpectrumAnalyzerRuntime::SpectrumAnalyzerRuntime(const Options& options)
    : capture_(options.captureFrames, options.captureRecords),
      scratchL_(static_cast<std::size_t>(capture_.maxRecordFrames())),
      scratchR_(static_cast<std::size_t>(capture_.maxRecordFrames()))
{
    const ControlValues defaults = defaultControlValues();
    for (unsigned id = 0; id < PARAM_COUNT; ++id)
        controls_[id].store(defaults[id], std::memory_order_relaxed);
    applied_ = defaults;   // SpectrumAnalysis's constructor applied the same defaults

    adopted_ = { 0, 0.0, 0, false };
    lifecycle_.store(adopted_);
    capture_.beginGeneration(0, false);
    {
        const std::lock_guard<std::mutex> lock(workerMutex_);
        publishLocked();
    }
    if (options.startWorker)
        worker_ = std::thread([this] { workerLoop(); });
}

SpectrumAnalyzerRuntime::~SpectrumAnalyzerRuntime()
{
    stopping_.store(true, std::memory_order_release);
    if (worker_.joinable())
        worker_.join();
}

//==============================================================================
bool SpectrumAnalyzerRuntime::prepare(double sampleRate, int maxBlockSize)
{
    const bool valid = std::isfinite(sampleRate) && sampleRate >= kMinSampleRate && sampleRate <= kMaxSampleRate;
    const std::lock_guard<std::mutex> lock(lifecycleMutex_);
    if (valid)
    {
        lastSampleRate_ = sampleRate;
        lastMaxBlockSize_ = std::max(maxBlockSize, 1);
    }
    publishLifecycleLocked(valid);
    return valid;
}

void SpectrumAnalyzerRuntime::release()
{
    const std::lock_guard<std::mutex> lock(lifecycleMutex_);
    publishLifecycleLocked(false);
}

void SpectrumAnalyzerRuntime::publishLifecycleLocked(bool prepared)
{
    const Lifecycle next { ++generation_, lastSampleRate_, lastMaxBlockSize_, prepared };
    lifecycle_.store(next);
    capture_.beginGeneration(next.generation, next.prepared);
}

//==============================================================================
bool SpectrumAnalyzerRuntime::setControl(unsigned id, float value) noexcept
{
    if (id >= PARAM_COUNT || !std::isfinite(value))
        return false;
    const ParameterSpec& spec = parameterSpecs[id];
    float v = std::clamp(value, spec.minimum, spec.maximum);
    if (spec.kind != ParameterKind::Continuous)
        v = std::round(v);   // snap discrete values at entry
    if (v == 0.0f)
        v = 0.0f;            // one zero: -0 and +0 must not read as a change
    controls_[id].store(v, std::memory_order_relaxed);
    controlSerial_.fetch_add(1, std::memory_order_release);
    return true;
}

float SpectrumAnalyzerRuntime::control(unsigned id) const noexcept
{
    return id < PARAM_COUNT ? controls_[id].load(std::memory_order_relaxed) : 0.0f;
}

void SpectrumAnalyzerRuntime::resetIntegratedLoudness() noexcept
{
    integratedResetRequests_.fetch_add(1, std::memory_order_release);
}

void SpectrumAnalyzerRuntime::resetTruePeakHold() noexcept
{
    truePeakResetRequests_.fetch_add(1, std::memory_order_release);
}

void SpectrumAnalyzerRuntime::flush()
{
    const std::lock_guard<std::mutex> lock(workerMutex_);
    serviceLocked(std::numeric_limits<std::size_t>::max());
}

//==============================================================================
void SpectrumAnalyzerRuntime::workerLoop()
{
    while (!stopping_.load(std::memory_order_acquire))
    {
        bool more = false;
        {
            const std::lock_guard<std::mutex> lock(workerMutex_);
            more = serviceLocked(kRecordsPerPass);
        }
        if (!more)
            std::this_thread::sleep_for(kWorkerPeriod);
    }
}

bool SpectrumAnalyzerRuntime::serviceLocked(std::size_t recordLimit)
{
    bool changed = false;
    Lifecycle lifecycle {};
    if (lifecycle_.load(lifecycle) && lifecycle.generation != adopted_.generation)
    {
        adoptLocked(lifecycle);
        changed = true;
    }
    changed = applyControlsLocked() || changed;
    changed = applyResetsLocked() || changed;

    // Drain what was queued when the pass began; a busy producer cannot keep
    // one pass (or a flush) going forever.
    const std::uint64_t stop = capture_.publishedRecords();
    bool more = false;
    std::size_t taken = 0;
    CaptureRecord record {};
    while (capture_.consumedRecords() != stop && !stopping_.load(std::memory_order_relaxed))
    {
        if (taken == recordLimit)
        {
            more = true;
            break;
        }
        if (!capture_.next(record, scratchL_.data(), scratchR_.data()))
            break;
        ++taken;
        if (record.generation != adopted_.generation)
        {
            // The audio thread may already be in a generation published after
            // this pass read the lifecycle. Anything else is stale.
            if (!lifecycle_.load(lifecycle) || lifecycle.generation != record.generation)
                continue;
            adoptLocked(lifecycle);
        }
        analyseLocked(record);
        changed = true;
    }
    if (changed)
        publishLocked();
    return more;
}

void SpectrumAnalyzerRuntime::adoptLocked(const Lifecycle& lifecycle)
{
    adopted_ = lifecycle;
    if (lifecycle.prepared)
    {
        std::uint64_t serial = 0;
        const ControlValues values = loadControls(serial);
        analysis_.prepare(lifecycle.sampleRate, lifecycle.maxBlockSize, values);
        applied_ = values;
        appliedControlSerial_ = serial;
    }
    else
    {
        analysis_.release();
    }

    // A generation is a new measurement: no gap yet, and every reset request
    // made so far is subsumed by the reset that prepare/release performs.
    expectedStart_ = 0;
    gapCount_ = 0;
    gapFrames_ = 0;
    lastGapPosition_ = -1;
    integratedSpansGap_ = false;
    truePeakSpansGap_ = false;
    integratedResetsApplied_ = integratedResetRequests_.load(std::memory_order_acquire);
    truePeakResetsApplied_ = truePeakResetRequests_.load(std::memory_order_acquire);
}

ControlValues SpectrumAnalyzerRuntime::loadControls(std::uint64_t& serial) const noexcept
{
    serial = controlSerial_.load(std::memory_order_acquire);
    ControlValues values {};
    for (unsigned id = 0; id < PARAM_COUNT; ++id)
        values[id] = controls_[id].load(std::memory_order_relaxed);
    return values;
}

bool SpectrumAnalyzerRuntime::applyControlsLocked()
{
    if (controlSerial_.load(std::memory_order_acquire) == appliedControlSerial_)
        return false;
    std::uint64_t serial = 0;
    const ControlValues values = loadControls(serial);
    bool changed = false;
    // ParameterId order is the order the adapter's listeners fire in at
    // prepare time; like those listeners, only changed values are applied.
    for (unsigned id = 0; id < PARAM_COUNT; ++id)
    {
        if (values[id] == applied_[id])
            continue;
        analysis_.applyControl(id, values[id]);
        changed = true;
    }
    applied_ = values;
    appliedControlSerial_ = serial;
    return changed;
}

bool SpectrumAnalyzerRuntime::applyResetsLocked()
{
    bool changed = false;
    const std::uint64_t integrated = integratedResetRequests_.load(std::memory_order_acquire);
    if (integrated != integratedResetsApplied_)
    {
        analysis_.resetIntegratedLoudness();
        integratedResetsApplied_ = integrated;
        integratedSpansGap_ = false;
        changed = true;
    }
    const std::uint64_t truePeak = truePeakResetRequests_.load(std::memory_order_acquire);
    if (truePeak != truePeakResetsApplied_)
    {
        analysis_.resetTruePeakHold();
        truePeakResetsApplied_ = truePeak;
        truePeakSpansGap_ = false;
        changed = true;
    }
    return changed;
}

void SpectrumAnalyzerRuntime::analyseLocked(const CaptureRecord& record)
{
    // The capture clock runs over dropped blocks, so a record that does not
    // start where the previous one ended follows a gap.
    const std::int64_t gap = record.start - expectedStart_;
    if (gap > 0)
    {
        ++gapCount_;
        gapFrames_ += gap;
        lastGapPosition_ = record.start;
        integratedSpansGap_ = true;
        truePeakSpansGap_ = true;
        analysis_.skip(gap);
    }
    analysis_.processBlock(scratchL_.data(), scratchR_.data(), record.frames);
    expectedStart_ = record.start + record.frames;
}

void SpectrumAnalyzerRuntime::publishLocked()
{
    AnalyzerSnapshot& s = staging_;
    std::memset(static_cast<void*>(&s), 0, sizeof s);
    s.serial = ++serial_;
    s.generation = adopted_.generation;
    s.sampleRate = adopted_.sampleRate;
    s.prepared = adopted_.prepared;
    s.position = expectedStart_;

    s.gapCount = gapCount_;
    s.droppedFrames = gapFrames_;
    s.lastGapPosition = lastGapPosition_;
    s.integratedSpansGap = integratedSpansGap_;
    s.truePeakSpansGap = truePeakSpansGap_;
    if (lastGapPosition_ >= 0)
    {
        // LUFSMeter's window lengths, as LUFSMeter::prepare computes them.
        const std::int64_t sinceGap = expectedStart_ - lastGapPosition_;
        s.momentarySpansGap = sinceGap < static_cast<int>(adopted_.sampleRate * 0.4);
        s.shortTermSpansGap = sinceGap < static_cast<int>(adopted_.sampleRate * 3.0);
    }

    s.integratedResets = integratedResetsApplied_;
    s.truePeakResets = truePeakResetsApplied_;
    s.controls = applied_;
    analysis_.read(s);

    s.digest = snapshotDigest(s);
    published_.store(s);
}
} // namespace duskaudio::spectrum
