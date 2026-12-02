// Copyright (C) 2026 Dusk Audio — GNU GPL v3.0 or later (see repository LICENSE).
// Third-party components in the built plugins (DAF — ISC; Dear ImGui — MIT; and
// others) are attributed in plugins/shared-daf/THIRD_PARTY_LICENSES.md.
//
// MultiQMatch.cpp — implementation of the framework-free spectrum-match EQ core.
// See MultiQMatch.hpp for the thread model. The learning + correction math is a
// faithful port of EQMatchProcessor.h; juce::dsp::FFT is replaced by FFTr2 and
// juce::dsp::Convolution by the uniformly-partitioned overlap-save convolver.

#include "MultiQMatch.hpp"

#include <algorithm>
#include <cstring>
#include <mutex>

namespace duskaudio
{

// ---- small helpers ---------------------------------------------------------
static inline float clampf(float v, float lo, float hi) { return v < lo ? lo : (v > hi ? hi : v); }

static double besselI0(double x)
{
    double sum = 1.0, term = 1.0, xx = x * x * 0.25;
    for (int k = 1; k < 60; ++k)
    {
        term *= xx / ((double)k * (double)k);
        sum += term;
        if (term < 1e-13 * sum) break;
    }
    return sum;
}

// FFTr2's implementation moved with its declaration to
// plugins/shared-daf/dsp/DuskFft.hpp (header-only). See the note in the header.

//==============================================================================
// MultiQMatch — lifecycle
//==============================================================================
// Both channels' convolvers from silence, with CONV_HOP samples of latency seeded into
// each output FIFO (the hop the convolution needs before its first output).
void MultiQMatch::restartConvolution() noexcept
{
    convL.reset(); convR.reset(); hopFill = 0;
    convL.outWrite = convR.outWrite = CONV_HOP;
    convL.outCount = convR.outCount = CONV_HOP;
}

void MultiQMatch::silenceInFlight() noexcept
{
    // Inactive, the convolver is not in the path (and is restarted when a correction
    // arrives); otherwise it restarts from silence at the latency it renders.
    if (convState.load(std::memory_order_relaxed) != ConvState::Inactive)
        restartConvolution();
}

void MultiQMatch::ChannelConv::reset()
{
    window.fill(0.f);
    for (auto& p : fdlRe) p.fill(0.f);
    for (auto& p : fdlIm) p.fill(0.f);
    outRing.fill(0.f);
    dryDelay.fill(0.f);
    fdlHead = 0;
    outRead = outWrite = outCount = 0;
    dryPos = 0;
}

void MultiQMatch::prepare(double sr, int /*maxBlockSize*/)
{
    sampleRate = sr > 0 ? sr : 48000.0;

    fftAnalysis.prepare(FFT_SIZE);
    fftGenMin.prepare(1 << 13);   // 8192
    fftConv.prepare(CONV_FFT);

    // Hann window over the analysis frame (matches juce hann).
    for (int i = 0; i < FFT_SIZE; ++i)
        hannWindow[(size_t)i] = 0.5f - 0.5f * (float)std::cos(2.0 * kMultiQPi * (double)i / (double)(FFT_SIZE - 1));

    learningInput.assign((size_t)FFT_SIZE, 0.0f);
    learningInputPos = 0;
    samplesSinceLastFrame = 0;

    genRe.assign((size_t)(1 << 13), 0.0f);
    genIm.assign((size_t)(1 << 13), 0.0f);

    wetGain.reset(sampleRate, 0.01);   // 10 ms crossfade
    wetGain.setCurrentAndTargetValue(0.0f);

    reset();
}

void MultiQMatch::reset()
{
    learningTarget.store(Target::None, std::memory_order_release);
    currentSpectrum.reset();
    referenceSpectrum.reset();
    currentSpectrumBuf.clear();
    referenceSpectrumBuf.clear();
    restoredCurrent.reset(); restoredReference.reset();
    restoreRevision = 0;
    audioRestoreRevision = restoreAckPending = 0;
    publishedRestoreRevision.store(0, std::memory_order_relaxed);
    learningInputPos = 0;
    samplesSinceLastFrame = 0;

    {
        correctionLock.lock();
        correctionCurveDB.fill(0.0f);
        correctionFIR.fill(0.0f);
        correctionLock.unlock();
    }
    correctionValid.store(false, std::memory_order_release);
    lastMinimumPhase = true;

    irUpdates.reset();
    activeIR = IRSpectra{};
    activeLatency.store(0, std::memory_order_release);
    committedLatency.store(0, std::memory_order_release); // the correction is gone too
    convL.reset(); convR.reset();
    hopFill = 0;
    convState.store(ConvState::Inactive, std::memory_order_release);
    wetGain.setCurrentAndTargetValue(0.0f);

    pendingStartCurrent.store(kNoRequest, std::memory_order_relaxed);
    pendingStartReference.store(kNoRequest, std::memory_order_relaxed);
    pendingStop.store(kNoRequest, std::memory_order_relaxed);
    pendingClear.store(kNoRequest, std::memory_order_relaxed);
}

//==============================================================================
// Learning (audio thread)
//==============================================================================
void MultiQMatch::requestStartLearnCurrent()
{
    const std::lock_guard<MatchSpinLock> guard(updateLock);
    // Preserve the latest command when publication of a restore is delayed by
    // pinned UI readers. Audio will apply the same reset at its next boundary.
    restoredCurrent.reset();
    pendingStartCurrent.store(restoreRevision, std::memory_order_release);
}

void MultiQMatch::requestStartLearnReference()
{
    const std::lock_guard<MatchSpinLock> guard(updateLock);
    restoredReference.reset();
    pendingStartReference.store(restoreRevision, std::memory_order_release);
}

void MultiQMatch::requestStopLearning()
{
    const std::lock_guard<MatchSpinLock> guard(updateLock);
    pendingStop.store(restoreRevision, std::memory_order_release);
}

void MultiQMatch::requestClear()
{
    const std::lock_guard<MatchSpinLock> guard(updateLock);
    restoredCurrent.reset(); restoredReference.reset();
    pendingClear.store(restoreRevision, std::memory_order_release);
    // Retire any update published after the audio thread took this block's
    // mailbox slot but before it observed Clear. It must not revive next block.
    irUpdates.writeBuffer().active = false;
    committedLatency.store(0, std::memory_order_release);
    publishUpdate();
}

bool MultiQMatch::takeRequest(std::atomic<uint64_t>& request) noexcept
{
    uint64_t revision = request.load(std::memory_order_acquire);
    if (revision == kNoRequest || revision > audioRestoreRevision) return false;
    return request.compare_exchange_strong(revision, kNoRequest,
                                          std::memory_order_acq_rel, std::memory_order_relaxed);
}

void MultiQMatch::audioThreadSync()
{
    syncUpdate(irUpdates.consume());
}

void MultiQMatch::syncUpdate(const IRUpdate* update)
{
    if (update != nullptr && update->restoreRevision != audioRestoreRevision)
    {
        learningTarget.store(Target::None, std::memory_order_release);
        currentSpectrum = update->current; referenceSpectrum = update->reference;
        learningInputPos = samplesSinceLastFrame = 0;
        audioRestoreRevision = update->restoreRevision;
        restoreAckPending = audioRestoreRevision;
    }
    // Order matches MultiQ.cpp:511-535 — clear, then stop before start so a
    // simultaneous start always wins.
    const bool clearRequested = takeRequest(pendingClear);
    if (clearRequested)
    {
        doClearNow();
        takeRequest(pendingStartCurrent);
        takeRequest(pendingStartReference);
        takeRequest(pendingStop);
    }
    if (takeRequest(pendingStop))
        learningTarget.store(Target::None, std::memory_order_release);
    if (takeRequest(pendingStartCurrent))
    {
        currentSpectrum.reset();
        currentSpectrumBuf.clear();
        learningInputPos = 0;
        samplesSinceLastFrame = -(FFT_SIZE - HOP_SIZE);
        learningTarget.store(Target::Current, std::memory_order_release);
    }
    if (takeRequest(pendingStartReference))
    {
        referenceSpectrum.reset();
        referenceSpectrumBuf.clear();
        learningInputPos = 0;
        samplesSinceLastFrame = -(FFT_SIZE - HOP_SIZE);
        learningTarget.store(Target::Reference, std::memory_order_release);
    }

    // Consume even on clear, so an older queued activation cannot revive it.
    // The mailbox slot is immutable while consumed; copy to audio-owned storage
    // so a later inactive update cannot recycle the IR still needed to fade out.
    if (update != nullptr && !clearRequested && update->active)
    {
        activeIR = update->spectra;
        activeLatency.store(latencyFor(update->minimumPhase), std::memory_order_release);
        if (convState.load(std::memory_order_relaxed) == ConvState::Inactive)
        {
            restartConvolution();
            wetGain.setCurrentAndTargetValue(0.0f);
        }
        convState.store(ConvState::Active, std::memory_order_release);
        wetGain.setTargetValue(1.0f);
    }
    else if (update != nullptr && !clearRequested)
    {
        if (convState.load(std::memory_order_relaxed) != ConvState::Inactive)
            convState.store(ConvState::Clearing, std::memory_order_release);
    }

    if (restoreAckPending != 0)
    {
        currentSpectrumBuf.writeBuffer() = currentSpectrum;
        referenceSpectrumBuf.writeBuffer() = referenceSpectrum;
        const bool currentPublished = currentSpectrumBuf.publish();
        const bool referencePublished = referenceSpectrumBuf.publish();
        if (currentPublished && referencePublished)
        {
            publishedRestoreRevision.store(restoreAckPending, std::memory_order_release);
            restoreAckPending = 0;
        }
        // A parked display reader cannot block this callback. Retry at the next
        // boundary; non-RT readers retain the validated restore in the meantime.
    }
}

void MultiQMatch::feedLearningBlock(const float* monoSamples, int numSamples)
{
    if (learningTarget.load(std::memory_order_acquire) == Target::None) return;
    for (int i = 0; i < numSamples; ++i) feedSample(monoSamples[i]);
}

void MultiQMatch::feedLearningStereo(const float* L, const float* R, int numSamples)
{
    if (learningTarget.load(std::memory_order_acquire) == Target::None) return;
    if (R != nullptr)
        for (int i = 0; i < numSamples; ++i) feedSample(0.5f * (L[i] + R[i]));
    else
        for (int i = 0; i < numSamples; ++i) feedSample(L[i]);
}

void MultiQMatch::feedSample(float s)
{
    const Target target = learningTarget.load(std::memory_order_acquire);
    if (target == Target::None) return;
    learningInput[(size_t)learningInputPos] = s;
    if (++learningInputPos >= FFT_SIZE) learningInputPos = 0;
    if (++samplesSinceLastFrame >= HOP_SIZE)
    {
        samplesSinceLastFrame = 0;
        processLearningFrame(target);
    }
}

void MultiQMatch::processLearningFrame(Target target)
{
    // Gather FFT_SIZE samples from the circular buffer (oldest at learningInputPos).
    const int readPos = learningInputPos;
    for (int i = 0; i < FFT_SIZE; ++i)
    {
        const int src = (readPos + i) % FFT_SIZE;
        learnRe[(size_t)i] = learningInput[(size_t)src] * hannWindow[(size_t)i];
        learnIm[(size_t)i] = 0.0f;
    }
    fftAnalysis.forward(learnRe.data(), learnIm.data());

    LearnedSpectrum& spectrum = (target == Target::Current) ? currentSpectrum : referenceSpectrum;
    spectrum.addFrame(learnRe.data(), learnIm.data());

    // Publish a full snapshot for lock-free UI/message-thread reads.
    if (target == Target::Current) { currentSpectrumBuf.writeBuffer() = currentSpectrum; currentSpectrumBuf.publish(); }
    else                           { referenceSpectrumBuf.writeBuffer() = referenceSpectrum; referenceSpectrumBuf.publish(); }
}

int MultiQMatch::getLearningFrameCount() const
{
    const std::lock_guard<MatchSpinLock> guard(updateLock);
    const Target t = learningTarget.load(std::memory_order_acquire);
    if (t == Target::Current)   return currentForReaders().frameCount;
    if (t == Target::Reference) return referenceForReaders().frameCount;
    return std::max(currentForReaders().frameCount, referenceForReaders().frameCount);
}

MultiQMatch::LearnedSpectrum MultiQMatch::currentForReaders() const
{
    if (restoreRevision != publishedRestoreRevision.load(std::memory_order_acquire)) return restoredCurrent;
    return currentSpectrumBuf.readBuffer();
}
MultiQMatch::LearnedSpectrum MultiQMatch::referenceForReaders() const
{
    if (restoreRevision != publishedRestoreRevision.load(std::memory_order_acquire)) return restoredReference;
    return referenceSpectrumBuf.readBuffer();
}
bool MultiQMatch::hasCurrentSpectrum() const
{
    const std::lock_guard<MatchSpinLock> guard(updateLock);
    return currentForReaders().valid;
}
bool MultiQMatch::hasReferenceSpectrum() const
{
    const std::lock_guard<MatchSpinLock> guard(updateLock);
    return referenceForReaders().valid;
}

void MultiQMatch::getCurrentSpectrumDB(float* out, int n) const
{
    const std::lock_guard<MatchSpinLock> guard(updateLock);
    std::array<float, NUM_BINS> tmp{};
    currentForReaders().getAverageMagnitudeDB(tmp.data());
    for (int k = 0; k < n && k < NUM_BINS; ++k) out[k] = tmp[(size_t)k];
}
void MultiQMatch::getReferenceSpectrumDB(float* out, int n) const
{
    const std::lock_guard<MatchSpinLock> guard(updateLock);
    std::array<float, NUM_BINS> tmp{};
    referenceForReaders().getAverageMagnitudeDB(tmp.data());
    for (int k = 0; k < n && k < NUM_BINS; ++k) out[k] = tmp[(size_t)k];
}
void MultiQMatch::getCorrectionCurveDB(float* out, int n) const
{
    const std::lock_guard<MatchSpinLock> guard(updateLock);
    if (!correctionValid.load(std::memory_order_acquire))
    {
        for (int k = 0; k < n && k < NUM_BINS; ++k) out[k] = 0.0f;
        return;
    }
    correctionLock.lock();
    for (int k = 0; k < n && k < NUM_BINS; ++k) out[k] = correctionCurveDB[(size_t)k];
    correctionLock.unlock();
}

//==============================================================================
// Correction computation (message thread) — port of EQMatchProcessor::computeCorrection
//==============================================================================
bool MultiQMatch::computeCorrection(float smoothingSemitones, float applyAmount,
                                    float limitBoostDB, float limitCutDB, bool minimumPhase)
{
    const std::lock_guard<MatchSpinLock> guard(updateLock);
    if (pendingClear.load(std::memory_order_acquire) != kNoRequest) return false;
    const LearnedSpectrum cur = currentForReaders();
    const LearnedSpectrum ref = referenceForReaders();
    if (!cur.valid || !ref.valid) return false;

    std::array<float, NUM_BINS> currentDB{}, referenceDB{};
    cur.getAverageMagnitudeDB(currentDB.data());
    ref.getAverageMagnitudeDB(referenceDB.data());

    // Difference curve: reference - current.
    std::array<float, NUM_BINS> diff{};
    double diffSum = 0.0;
    for (int k = 0; k < NUM_BINS; ++k) { diff[(size_t)k] = referenceDB[(size_t)k] - currentDB[(size_t)k]; diffSum += diff[(size_t)k]; }

    // Remove overall level difference (zero-mean).
    float dc = (float)(diffSum / NUM_BINS);
    for (int k = 0; k < NUM_BINS; ++k) diff[(size_t)k] -= dc;

    // Clamp outliers before smoothing, then re-center.
    for (int k = 0; k < NUM_BINS; ++k) diff[(size_t)k] = clampf(diff[(size_t)k], -30.0f, 30.0f);
    { double s = 0.0; for (int k = 0; k < NUM_BINS; ++k) s += diff[(size_t)k]; float o = (float)(s / NUM_BINS);
      for (int k = 0; k < NUM_BINS; ++k) diff[(size_t)k] -= o; }

    if (smoothingSemitones > 0.0f) applyFractionalOctaveSmoothing(diff, smoothingSemitones);

    // Apply amount (-1..+1).
    for (int k = 0; k < NUM_BINS; ++k) diff[(size_t)k] *= applyAmount;

    // User boost / cut limits.
    if (limitBoostDB > 0.0f) for (int k = 0; k < NUM_BINS; ++k) diff[(size_t)k] = std::min(diff[(size_t)k], limitBoostDB);
    if (limitCutDB   < 0.0f) for (int k = 0; k < NUM_BINS; ++k) diff[(size_t)k] = std::max(diff[(size_t)k], limitCutDB);

    // Hard safety limit ±15 dB, then re-center and re-clamp.
    constexpr float HARD = 15.0f;
    for (int k = 0; k < NUM_BINS; ++k) diff[(size_t)k] = clampf(diff[(size_t)k], -HARD, HARD);
    { double s = 0.0; for (int k = 0; k < NUM_BINS; ++k) s += diff[(size_t)k]; float o = (float)(s / NUM_BINS);
      for (int k = 0; k < NUM_BINS; ++k) { diff[(size_t)k] -= o; diff[(size_t)k] = clampf(diff[(size_t)k], -HARD, HARD); } }

    // Store curve for display.
    correctionLock.lock();
    correctionCurveDB = diff;
    correctionLock.unlock();

    lastMinimumPhase = minimumPhase;
    if (minimumPhase) generateMinimumPhaseFIR(diff);
    else              generateLinearPhaseFIR(diff);

    // Sanitise the FIR.
    for (int i = 0; i < FIR_LENGTH; ++i)
        if (!safeIsFinite(correctionFIR[(size_t)i])) correctionFIR[(size_t)i] = 0.0f;

    correctionValid.store(true, std::memory_order_release);
    installFIR();
    return true;
}

void MultiQMatch::applyFractionalOctaveSmoothing(std::array<float, NUM_BINS>& curve, float semitones) const
{
    const float halfOct = (semitones / 12.0f) / 2.0f;
    const float nyquist = (float)(sampleRate * 0.5);
    const float binWidth = nyquist / (float)(NUM_BINS - 1);
    std::array<float, NUM_BINS> sm{};
    const float loMul = std::pow(2.0f, -halfOct), hiMul = std::pow(2.0f, halfOct);
    for (int k = 1; k < NUM_BINS; ++k)
    {
        const float cf = (float)k * binWidth;
        const int lo = std::max(0, (int)(cf * loMul / binWidth));
        const int hi = std::min(NUM_BINS - 1, (int)(cf * hiMul / binWidth));
        float sum = 0.f; int cnt = 0;
        for (int j = lo; j <= hi; ++j) { sum += curve[(size_t)j]; ++cnt; }
        sm[(size_t)k] = cnt > 0 ? sum / (float)cnt : curve[(size_t)k];
    }
    sm[0] = sm[1];
    curve = sm;
}

void MultiQMatch::generateLinearPhaseFIR(const std::array<float, NUM_BINS>& curveDB)
{
    const int N = FFT_SIZE;                 // 4096, genBins == NUM_BINS
    float* re = genRe.data(); float* im = genIm.data();
    for (int i = 0; i < N; ++i) { re[i] = 0.f; im[i] = 0.f; }
    for (int k = 0; k < NUM_BINS; ++k)
        re[k] = std::pow(10.0f, curveDB[(size_t)k] / 20.0f);   // zero-phase magnitude
    // Hermitian upper half (real, even) so the inverse yields a real sequence.
    for (int k = 1; k < NUM_BINS - 1; ++k) { re[N - k] = re[k]; im[N - k] = 0.f; }

    fftAnalysis.inverse(re, im);            // zero-phase impulse (real in re[])

    // Circular shift by N/2 to center + make causal.
    std::array<float, FFT_SIZE> shifted{};
    const int halfLen = N / 2;
    for (int i = 0; i < N; ++i) shifted[(size_t)i] = re[(i + halfLen) % N];

    // Kaiser window (beta 8) over FIR_LENGTH (== N here → startOffset 0).
    const double beta = 8.0, i0b = besselI0(beta);
    const int startOffset = (N - FIR_LENGTH) / 2;
    correctionLock.lock();
    for (int i = 0; i < FIR_LENGTH; ++i)
    {
        const int src = startOffset + i;
        float v = (src >= 0 && src < N) ? shifted[(size_t)src] : 0.f;
        const double t = (2.0 * i / (double)(FIR_LENGTH - 1)) - 1.0;
        const double w = besselI0(beta * std::sqrt(std::max(0.0, 1.0 - t * t))) / i0b;
        correctionFIR[(size_t)i] = v * (float)w;
    }
    correctionLock.unlock();
}

void MultiQMatch::generateMinimumPhaseFIR(const std::array<float, NUM_BINS>& curveDB)
{
    const int N = 1 << 13;                  // 8192
    const int GEN_BINS = N / 2 + 1;         // 4097
    float* re = genRe.data(); float* im = genIm.data();

    // Step 1: log-magnitude spectrum (real), mapped from NUM_BINS to GEN_BINS.
    for (int i = 0; i < N; ++i) { re[i] = 0.f; im[i] = 0.f; }
    for (int k = 0; k < GEN_BINS; ++k)
    {
        const float frac = (float)k / (float)(GEN_BINS - 1);
        int src = (int)(frac * (float)(NUM_BINS - 1));
        if (src > NUM_BINS - 1) src = NUM_BINS - 1;
        float lin = std::pow(10.0f, curveDB[(size_t)src] / 20.0f);
        lin = std::max(lin, 1e-10f);
        re[k] = std::log(lin);
    }
    for (int k = 1; k < GEN_BINS - 1; ++k) { re[N - k] = re[k]; im[N - k] = 0.f; } // hermitian (real,even)

    // Step 2: inverse → real cepstrum in re[].
    fftGenMin.inverse(re, im);

    // Step 3: causal window of the cepstrum.
    for (int nq = 1; nq < N / 2; ++nq) re[nq] *= 2.0f;
    for (int nq = N / 2 + 1; nq < N; ++nq) re[nq] = 0.0f;

    // Step 4: forward FFT of the (real) cepstrum → complex log spectrum.
    for (int i = 0; i < N; ++i) im[i] = 0.0f;
    fftGenMin.forward(re, im);

    // Step 5: exponentiate → complex minimum-phase H(f); fill hermitian upper half.
    for (int k = 0; k < GEN_BINS; ++k)
    {
        const float r = clampf(re[k], -20.0f, 20.0f);
        const float ci = im[k];
        const float er = std::exp(r);
        re[k] = er * std::cos(ci);
        im[k] = er * std::sin(ci);
    }
    for (int k = 1; k < GEN_BINS - 1; ++k) { re[N - k] = re[k]; im[N - k] = -im[k]; } // conj symmetry

    // Step 6: inverse → minimum-phase impulse (real in re[]).
    fftGenMin.inverse(re, im);

    // Step 7: truncate to FIR_LENGTH, fade out the tail (energy is at the start).
    correctionLock.lock();
    for (int i = 0; i < FIR_LENGTH; ++i) correctionFIR[(size_t)i] = (i < N) ? re[i] : 0.f;
    const int fadeLen = FIR_LENGTH / 4;
    const int fadeStart = FIR_LENGTH - fadeLen;
    for (int i = 0; i < fadeLen; ++i)
    {
        const float t = (float)i / (float)fadeLen;
        const float w = 0.5f * (1.0f + (float)std::cos(kMultiQPi * t));
        correctionFIR[(size_t)(fadeStart + i)] *= w;
    }
    correctionLock.unlock();
}

//==============================================================================
// Convolver: build partition spectra + publish (message thread)
//==============================================================================
void MultiQMatch::installFIR()
{
    IRUpdate& update = irUpdates.writeBuffer();
    IRSpectra& dst = update.spectra;

    std::array<float, CONV_FFT> re{}, im{};
    correctionLock.lock();
    for (int k = 0; k < NUM_PART; ++k)
    {
        for (int j = 0; j < CONV_FFT; ++j) { re[(size_t)j] = 0.f; im[(size_t)j] = 0.f; }
        for (int j = 0; j < CONV_HOP; ++j) re[(size_t)j] = correctionFIR[(size_t)(k * CONV_HOP + j)];
        fftConv.forward(re.data(), im.data());
        dst.re[(size_t)k] = re;
        dst.im[(size_t)k] = im;
    }
    correctionLock.unlock();

    update.active = true;
    update.minimumPhase = lastMinimumPhase;
    committedLatency.store(latencyFor(lastMinimumPhase), std::memory_order_release);
    publishUpdate();
}

void MultiQMatch::publishUpdate()
{
    IRUpdate& update = irUpdates.writeBuffer();
    update.current = restoredCurrent;
    update.reference = restoredReference;
    update.restoreRevision = restoreRevision;
    irUpdates.publish();
}

//==============================================================================
// Convolver: process (audio thread)
//==============================================================================
void MultiQMatch::processHop(ChannelConv& c, const IRSpectra* H)
{
    // FFT the sliding window (256 real samples).
    for (int j = 0; j < CONV_FFT; ++j) { convScratchRe[(size_t)j] = c.window[(size_t)j]; convScratchIm[(size_t)j] = 0.f; }
    fftConv.forward(convScratchRe.data(), convScratchIm.data());

    // Store into the frequency-domain delay line.
    for (int j = 0; j < CONV_FFT; ++j) { c.fdlRe[(size_t)c.fdlHead][(size_t)j] = convScratchRe[(size_t)j];
                                          c.fdlIm[(size_t)c.fdlHead][(size_t)j] = convScratchIm[(size_t)j]; }

    if (H != nullptr)
    {
        for (int j = 0; j < CONV_FFT; ++j) { convYRe[(size_t)j] = 0.f; convYIm[(size_t)j] = 0.f; }
        for (int k = 0; k < NUM_PART; ++k)
        {
            const int idx = (c.fdlHead - k + NUM_PART) % NUM_PART;
            const auto& fr = c.fdlRe[(size_t)idx]; const auto& fi = c.fdlIm[(size_t)idx];
            const auto& hr = H->re[(size_t)k];     const auto& hi = H->im[(size_t)k];
            for (int j = 0; j < CONV_FFT; ++j)
            {
                const float ar = fr[(size_t)j], ai = fi[(size_t)j];
                const float br = hr[(size_t)j], bi = hi[(size_t)j];
                convYRe[(size_t)j] += ar * br - ai * bi;
                convYIm[(size_t)j] += ar * bi + ai * br;
            }
        }
        fftConv.inverse(convYRe.data(), convYIm.data());
        // Valid linear-convolution output = last CONV_HOP samples.
        for (int j = 0; j < CONV_HOP; ++j)
        {
            c.outRing[(size_t)c.outWrite] = convYRe[(size_t)(CONV_HOP + j)];
            c.outWrite = (c.outWrite + 1) & (OUT_RING - 1);
            ++c.outCount;
        }
    }
    else
    {
        for (int j = 0; j < CONV_HOP; ++j)
        {
            c.outRing[(size_t)c.outWrite] = 0.f;
            c.outWrite = (c.outWrite + 1) & (OUT_RING - 1);
            ++c.outCount;
        }
    }

    c.fdlHead = (c.fdlHead + 1) % NUM_PART;
    for (int j = 0; j < CONV_HOP; ++j) c.window[(size_t)j] = c.window[(size_t)(CONV_HOP + j)];
}

void MultiQMatch::process(float* left, float* right, bool isStereo, int numSamples)
{
    if (convState.load(std::memory_order_acquire) == ConvState::Inactive) return; // passthrough
    if (numSamples <= 0) return;

    const IRSpectra* H = &activeIR;
    const ConvState state = convState.load(std::memory_order_relaxed);
    wetGain.setTargetValue(state == ConvState::Clearing ? 0.0f : 1.0f);

    for (int i = 0; i < numSamples; ++i)
    {
        const float inL = left[i];
        const float inR = isStereo ? right[i] : inL;

        // Aligned (128-sample) dry delay.
        const float dryL = convL.dryDelay[(size_t)convL.dryPos]; convL.dryDelay[(size_t)convL.dryPos] = inL;
        convL.dryPos = (convL.dryPos + 1) % CONV_HOP;
        float dryR = dryL;
        if (isStereo) { dryR = convR.dryDelay[(size_t)convR.dryPos]; convR.dryDelay[(size_t)convR.dryPos] = inR;
                        convR.dryPos = (convR.dryPos + 1) % CONV_HOP; }

        // Stage the input into the sliding window's second half.
        convL.window[(size_t)(CONV_HOP + hopFill)] = inL;
        if (isStereo) convR.window[(size_t)(CONV_HOP + hopFill)] = inR;
        ++hopFill;
        if (hopFill >= CONV_HOP)
        {
            processHop(convL, H);
            if (isStereo) processHop(convR, H);
            hopFill = 0;
        }

        // Pull one convolved output sample (FIFO seeded with CONV_HOP zeros).
        float wetL = 0.f, wetR = 0.f;
        if (convL.outCount > 0) { wetL = convL.outRing[(size_t)convL.outRead]; convL.outRead = (convL.outRead + 1) & (OUT_RING - 1); --convL.outCount; }
        if (isStereo) { if (convR.outCount > 0) { wetR = convR.outRing[(size_t)convR.outRead]; convR.outRead = (convR.outRead + 1) & (OUT_RING - 1); --convR.outCount; } }
        else wetR = wetL;

        const float w = wetGain.getNextValue();
        const float dw = 1.0f - w;
        left[i] = dryL * dw + wetL * w;
        if (isStereo) right[i] = dryR * dw + wetR * w;
    }

    // Finalise a clear once the wet path has faded out.
    if (state == ConvState::Clearing && !wetGain.isSmoothing() && wetGain.getCurrentValue() < 1e-6f)
    {
        activeLatency.store(0, std::memory_order_release);
        convState.store(ConvState::Inactive, std::memory_order_release);
        convL.reset(); convR.reset(); hopFill = 0;
    }
}

void MultiQMatch::doClearNow()
{
    learningTarget.store(Target::None, std::memory_order_release);
    currentSpectrum.reset();
    referenceSpectrum.reset();
    currentSpectrumBuf.clear();
    referenceSpectrumBuf.clear();

    // correctionValid gates every reader of correctionCurveDB/correctionFIR (UI +
    // serialize), so clearing the flag is enough — leave the arrays untouched so
    // the audio thread stays lock-free (no correctionLock here).
    correctionValid.store(false, std::memory_order_release);

    // Fade the convolver out (or drop immediately if inactive).
    if (convState.load(std::memory_order_relaxed) != ConvState::Inactive)
        convState.store(ConvState::Clearing, std::memory_order_release);
}

int MultiQMatch::getLatencySamples() const noexcept
{
    return activeLatency.load(std::memory_order_acquire);
}

int MultiQMatch::getReportedLatencySamples() const noexcept
{
    return std::max(committedLatency.load(std::memory_order_acquire),
                    activeLatency.load(std::memory_order_acquire));
}

//==============================================================================
// State persistence (message thread)
//==============================================================================
namespace
{
    const char* kB64 = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

    std::string b64encode(const uint8_t* data, size_t len)
    {
        std::string out;
        out.reserve(((len + 2) / 3) * 4);
        size_t i = 0;
        for (; i + 3 <= len; i += 3)
        {
            const uint32_t n = (data[i] << 16) | (data[i + 1] << 8) | data[i + 2];
            out += kB64[(n >> 18) & 63]; out += kB64[(n >> 12) & 63];
            out += kB64[(n >> 6) & 63];  out += kB64[n & 63];
        }
        if (len - i == 1)
        {
            const uint32_t n = data[i] << 16;
            out += kB64[(n >> 18) & 63]; out += kB64[(n >> 12) & 63]; out += '='; out += '=';
        }
        else if (len - i == 2)
        {
            const uint32_t n = (data[i] << 16) | (data[i + 1] << 8);
            out += kB64[(n >> 18) & 63]; out += kB64[(n >> 12) & 63]; out += kB64[(n >> 6) & 63]; out += '=';
        }
        return out;
    }

    int b64val(char c)
    {
        if (c >= 'A' && c <= 'Z') return c - 'A';
        if (c >= 'a' && c <= 'z') return c - 'a' + 26;
        if (c >= '0' && c <= '9') return c - '0' + 52;
        if (c == '+') return 62;
        if (c == '/') return 63;
        return -1;
    }

    bool b64decode(const std::string& s, std::vector<uint8_t>& out)
    {
        // Preserve legacy wrapped base64, but never silently discard arbitrary
        // characters or bytes after padding from an untrusted host state.
        std::string compact;
        compact.reserve(s.size());
        for (char c : s)
        {
            if (c == ' ' || c == '\t' || c == '\r' || c == '\n') continue;
            if (c != '=' && b64val(c) < 0) return false;
            compact += c;
        }
        if (compact.size() % 4 != 0) return false;
        out.reserve(s.size() * 3 / 4);
        uint32_t buf = 0;
        int bits = 0;
        for (char c : compact)
        {
            if (c == '=' ) break;
            const int v = b64val(c);
            buf = (buf << 6) | static_cast<uint32_t>(v); bits += 6;
            if (bits >= 8) { bits -= 8; out.push_back((uint8_t)((buf >> bits) & 0xFF)); }
        }
        // Also validates exact padding and unused bits in the final quantum.
        return b64encode(out.data(), out.size()) == compact;
    }

    template<typename T> void put(std::vector<uint8_t>& v, const T& x)
    { const uint8_t* p = reinterpret_cast<const uint8_t*>(&x); v.insert(v.end(), p, p + sizeof(T)); }
}

std::string MultiQMatch::serialize() const
{
    const std::lock_guard<MatchSpinLock> guard(updateLock);
    const LearnedSpectrum cur = currentForReaders();
    const LearnedSpectrum ref = referenceForReaders();

    std::vector<uint8_t> blob;
    blob.reserve(60000);
    put(blob, (uint8_t)'M'); put(blob, (uint8_t)'Q'); put(blob, (uint8_t)'M'); put(blob, (uint8_t)'1');
    put(blob, (int32_t)(cur.valid ? 1 : 0)); put(blob, (int32_t)cur.frameCount);
    put(blob, (int32_t)(ref.valid ? 1 : 0)); put(blob, (int32_t)ref.frameCount);
    put(blob, (int32_t)(correctionValid.load(std::memory_order_acquire) ? 1 : 0));
    for (int k = 0; k < NUM_BINS; ++k) put(blob, cur.powerSum[(size_t)k]);
    for (int k = 0; k < NUM_BINS; ++k) put(blob, ref.powerSum[(size_t)k]);
    correctionLock.lock();
    for (int k = 0; k < NUM_BINS; ++k)  put(blob, correctionCurveDB[(size_t)k]);
    for (int i = 0; i < FIR_LENGTH; ++i) put(blob, correctionFIR[(size_t)i]);
    correctionLock.unlock();

    return b64encode(blob.data(), blob.size());
}

std::string MultiQMatch::emptyState()
{
    std::vector<uint8_t> blob(kStateBytes, 0);
    std::memcpy(blob.data(), "MQM1", 4);
    return b64encode(blob.data(), blob.size());
}

bool MultiQMatch::validateState(const std::string& base64)
{
    DecodedState state;
    return decodeState(base64, state);
}

bool MultiQMatch::decodeState(const std::string& base64, DecodedState& state)
{
    std::vector<uint8_t> blob;
    if (!b64decode(base64, blob) || blob.size() != kStateBytes) return false;
    if (!(blob[0] == 'M' && blob[1] == 'Q' && blob[2] == 'M' && blob[3] == '1')) return false;

    size_t off = 4;
    auto getI = [&](int32_t& x) { std::memcpy(&x, blob.data() + off, sizeof(int32_t)); off += sizeof(int32_t); };
    int32_t hasCur, curFrames, hasRef, refFrames, hasCorr;
    getI(hasCur); getI(curFrames); getI(hasRef); getI(refFrames); getI(hasCorr);

    if ((hasCur != 0 && hasCur != 1) || (hasRef != 0 && hasRef != 1)
        || (hasCorr != 0 && hasCorr != 1) || curFrames < 0 || refFrames < 0
        || (hasCur && curFrames < 3) || (hasRef && refFrames < 3)) return false;

    for (auto* spectrum : {&state.current, &state.reference})
        for (double& power : spectrum->powerSum)
        {
            std::memcpy(&power, blob.data() + off, sizeof(power)); off += sizeof(power);
            if (!std::isfinite(power) || power < 0.0) return false;
        }
    for (float& value : state.curve)
    {
        std::memcpy(&value, blob.data() + off, sizeof(value)); off += sizeof(value);
        if (!safeIsFinite(value)) return false;
    }
    for (float& value : state.fir)
    {
        std::memcpy(&value, blob.data() + off, sizeof(value)); off += sizeof(value);
        if (!safeIsFinite(value)) return false;
    }
    state.current.frameCount = curFrames; state.current.valid = hasCur != 0;
    state.reference.frameCount = refFrames; state.reference.valid = hasRef != 0;
    state.hasCorrection = hasCorr != 0;
    return true;
}

bool MultiQMatch::deserialize(const std::string& base64)
{
    const std::lock_guard<MatchSpinLock> guard(updateLock);
    DecodedState state;
    if (!decodeState(base64, state)) return false;

    // Commit only after the whole state has validated. Rejected state cannot
    // stop learning, replace a spectrum, or poison the active convolution.
    restoredCurrent = state.current; restoredReference = state.reference;
    ++restoreRevision;
    // This accepted restore supersedes older message-thread commands. Newer
    // starts/clear remain queued and run after its audio-thread adoption.
    pendingStartCurrent.store(kNoRequest, std::memory_order_relaxed);
    pendingStartReference.store(kNoRequest, std::memory_order_relaxed);
    pendingStop.store(kNoRequest, std::memory_order_relaxed);
    pendingClear.store(kNoRequest, std::memory_order_relaxed);

    correctionLock.lock();
    correctionCurveDB = state.curve;
    correctionFIR = state.fir;
    correctionLock.unlock();

    if (state.hasCorrection)
    {
        correctionValid.store(true, std::memory_order_release);
        installFIR();   // rebuild partition spectra + request activation
    }
    else
    {
        correctionValid.store(false, std::memory_order_release);
        irUpdates.writeBuffer().active = false;
        committedLatency.store(0, std::memory_order_release);
        publishUpdate();
    }
    return true;
}

} // namespace duskaudio
