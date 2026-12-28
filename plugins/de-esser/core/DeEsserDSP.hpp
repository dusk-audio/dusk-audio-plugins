// Copyright (C) 2026 Dusk Audio - GNU GPL v3.0 or later (see repository LICENSE).
// Third-party components in the built plugins (DAF - ISC; Dear ImGui - MIT; and
// others) are attributed in plugins/shared-daf/THIRD_PARTY_LICENSES.md.
//
// DeEsserDSP.hpp - framework-free de-esser engine.
//
// Signal flow, per channel, at the processing rate (2x the host rate below
// 80 kHz, so no filter here cramps toward Nyquist):
//
//   input --+--> main path: 12 shelf sections ------------------+--> listen mix --> output
//           |      6 x high-shelf cut   at ESS FREQ (ESS DEPTH)   |
//           |      6 x high-shelf boost at HI FREQ  (restores the |
//           |        top, less HI DEPTH when HI is in)            |
//           |      each section blended in by the gate g          |
//           |                                                     |
//           +--> detector: BODY = 4th-order low-pass at 1.2 kHz   |
//                          ESS  = 4th-order high-pass at ESS FREQ, |
//                                 then 4th-order low-pass at HI FREQ
//                          HI   = 4th-order high-pass at HI FREQ (listen only)
//
// The two shelves together cut the band from ESS FREQ to HI FREQ by ESS DEPTH
// and the band above HI FREQ by HI DEPTH (none when HI is out). Each shelf is a
// 12th-order Butterworth shelf split into six sections; every section's output
// is x + g * (H(x) - x), so the gate g moves the whole shape from transparent
// (g = 0) to the full cut (g = 1).
//
// Detector: a peak follower on each band (release 10 ms on the body, 2 ms on
// the sibilance band), linked across channels (the louder channel decides).
// The gate's target switches on when the sibilance band is louder than the body
// band AND above THRESHOLD, and off when it falls more than 3 dB below the body
// band or both bands fall below THRESHOLD; in between it holds. g follows its
// target with a one-pole of time constant ATTACK, which also sets how fast it
// lets go.
//
// Threading: setters are atomic stores (any thread); processBlock() runs on the
// audio thread and never allocates, locks or does I/O; meters and the input
// sample tap are relaxed atomics the editor reads.

#pragma once

#include "DuskFilters.hpp"
#include "DuskOversampler.hpp"
#include "DuskSmoothed.hpp"
#include "DuskSpectrumRing.hpp"

#include <atomic>

namespace duskaudio
{
namespace deesser
{
    // Host ranges, in the units the host sees.
    constexpr float kThresholdMinDb     = -60.0f;
    constexpr float kThresholdMaxDb     = 0.0f;
    constexpr float kThresholdDefaultDb = -30.0f;
    constexpr float kDepthMinDb         = 0.0f;
    constexpr float kDepthMaxDb         = 12.0f;
    constexpr float kEssDepthDefaultDb  = 10.0f;
    constexpr float kHiDepthDefaultDb   = 3.0f;
    constexpr float kEssFreqMinHz       = 400.0f;
    constexpr float kEssFreqMaxHz       = 20000.0f;
    constexpr float kEssFreqDefaultHz   = 4000.0f;
    constexpr float kHiFreqMinHz        = 2000.0f;
    constexpr float kHiFreqMaxHz        = 20000.0f;
    constexpr float kHiFreqDefaultHz    = 9000.0f;
    constexpr float kAttackMinMs        = 0.2f;
    constexpr float kAttackMaxMs        = 20.0f;
    constexpr float kAttackDefaultMs    = 1.0f;

    constexpr int   kShelfSections   = 6;                    // per shelf
    constexpr int   kMainSections    = 2 * kShelfSections;   // ESS shelf, then HI shelf
    constexpr float kBodyCrossoverHz = 1200.0f;
    // The body follower has to carry the level of a low voice from one cycle to
    // the next: at 2 ms it fell between the cycles, and the gate opened and shut
    // at the pitch under a body that was louder all along. Much longer than this
    // and the body of a vowel hides the start of the S behind it.
    constexpr float kBodyReleaseMs = 10.0f;
    constexpr float kEssReleaseMs  = 2.0f;
    // The sibilance band must stay within 3 dB of the body band to hold the gate.
    constexpr float kHoldRatio = 0.70710678f;

    // Highest design frequency as a fraction of the processing rate.
    constexpr double kMaxDesignFraction = 0.45;

    // What shapes the main path. hiCutDb is HI DEPTH when HI is in, else 0.
    struct MainPathSettings
    {
        float essFreqHz  = kEssFreqDefaultHz;
        float hiFreqHz   = kHiFreqDefaultHz;
        float essDepthDb = kEssDepthDefaultDb;
        float hiCutDb    = kHiDepthDefaultDb;
    };
}

class DeEsserDSP
{
public:
    static constexpr int kMaxChannels = 2;

    //--- lifecycle --------------------------------------------------------------
    // prepare(): host thread, audio stopped. reset(): clears the signal state and
    // puts every control glide on its target, where prepare() leaves them, so the
    // next block runs as if just prepared. Realtime-safe: a host may call it on
    // the audio thread between two blocks (CLAP reset, AU reset).
    void prepare(double sampleRate) noexcept;
    void reset() noexcept;

    //--- processing (audio thread) ---------------------------------------------
    // numChannels 1 or 2. In-place (inputs == outputs) is allowed.
    void processBlock(const float* const* inputs, float* const* outputs,
                      int numChannels, int numSamples) noexcept;

    //--- parameters (atomic stores; any thread) --------------------------------
    void setThresholdDb(float v) noexcept { pThreshold.store(v, kRelaxed); }
    void setEssDepthDb(float v)  noexcept { pEssDepth.store(v, kRelaxed); }
    void setEssFreqHz(float v)   noexcept { pEssFreq.store(v, kRelaxed); }
    void setHiEnabled(bool on)   noexcept { pHiOn.store(on, kRelaxed); }
    void setHiDepthDb(float v)   noexcept { pHiDepth.store(v, kRelaxed); }
    void setHiFreqHz(float v)    noexcept { pHiFreq.store(v, kRelaxed); }
    void setAttackMs(float v)    noexcept { pAttack.store(v, kRelaxed); }
    void setListenEss(bool on)   noexcept { pListenEss.store(on, kRelaxed); }
    void setListenHi(bool on)    noexcept { pListenHi.store(on, kRelaxed); }
    void setBypass(bool on)      noexcept { pBypass.store(on, kRelaxed); }

    // Latency in host-rate samples: the oversampler's round trip, 23 below
    // 80 kHz and 0 above. It does not change with bypass: a bypassed engine
    // plays the input delayed by the same amount, so a host never has to read
    // it again (a CLAP host may only take a new latency by restarting the plugin).
    int getLatencySamples() const noexcept { return latencySamples.load(kRelaxed); }

    //--- meters (relaxed atomics; any thread) ----------------------------------
    // Peaks with a 300 ms release, in dBFS (floor kMeterFloorDb).
    static constexpr float kMeterFloorDb = -120.0f;
    float inputPeakDb(int ch) const noexcept  { return toDb(inPeak[ch & 1].load(kRelaxed)); }
    float outputPeakDb(int ch) const noexcept { return toDb(outPeak[ch & 1].load(kRelaxed)); }
    // Detector band levels (the followers, linked), dBFS.
    float essLevelDb() const noexcept  { return toDb(essLevel.load(kRelaxed)); }
    float bodyLevelDb() const noexcept { return toDb(bodyLevel.load(kRelaxed)); }
    // The gate g, 0..1, held with a 150 ms release.
    float gateAmount() const noexcept  { return gateMeter.load(kRelaxed); }
    // Whether the gate's target was on during the last 150 ms.
    bool  triggered() const noexcept   { return triggerMeter.load(kRelaxed) > 0.5f; }

    const SpectrumRing& inputTap() const noexcept { return tap; }

    //--- design helpers (pure; shared with the editor's drawing) ---------------
    // 2 below 80 kHz, else 1.
    static int processingFactorFor(double sampleRate) noexcept { return sampleRate < 80000.0 ? 2 : 1; }

    // The main path's twelve sections at processing rate fs.
    static void designMainPath(const deesser::MainPathSettings& s, double fs,
                               BiquadCoeffsDouble out[deesser::kMainSections]) noexcept;

    // Magnitude of the main path in dB at freqHz with every section blended
    // by gate (0 = transparent, 1 = full cut).
    static double mainPathResponseDb(const BiquadCoeffsDouble sections[deesser::kMainSections],
                                     double fs, double freqHz, double gate) noexcept;

    // Meter readings: the cut at a given gate, as a positive dB amount.
    // ESS: the response of designMainPath()'s sections for s in the middle of
    // the band (the geometric mean of its edges), so a band too narrow for the
    // shelves to reach ESS DEPTH reads the cut it gets, and a closed one (HI
    // FREQ at or below ESS FREQ) reads 0. HI: well above HI FREQ.
    static float essReductionDb(const BiquadCoeffsDouble sections[deesser::kMainSections],
                                const deesser::MainPathSettings& s, double fs, float gate) noexcept;
    static float hiReductionDb(const deesser::MainPathSettings& s, float gate) noexcept;

private:
    static constexpr std::memory_order kRelaxed = std::memory_order_relaxed;
    static constexpr int kControlInterval = 32;   // host-rate samples per coefficient update

    static float toDb(float lin) noexcept;
    void updateControl(bool snap) noexcept;
    void designFilters() noexcept;
    void snapControls() noexcept;
    void resetState() noexcept;

    // Parameters as last set.
    std::atomic<float> pThreshold { deesser::kThresholdDefaultDb };
    std::atomic<float> pEssDepth  { deesser::kEssDepthDefaultDb };
    std::atomic<float> pEssFreq   { deesser::kEssFreqDefaultHz };
    std::atomic<bool>  pHiOn      { true };
    std::atomic<float> pHiDepth   { deesser::kHiDepthDefaultDb };
    std::atomic<float> pHiFreq    { deesser::kHiFreqDefaultHz };
    std::atomic<float> pAttack    { deesser::kAttackDefaultMs };
    std::atomic<bool>  pListenEss { false };
    std::atomic<bool>  pListenHi  { false };
    std::atomic<bool>  pBypass    { false };

    // Rates.
    double sampleRate = 48000.0;
    double processRate = 96000.0;
    int factor = 2;

    // Control-rate smoothing of what the filter designs depend on. Frequencies
    // glide on a log scale so a sweep moves evenly through the octaves.
    SmoothedValue essFreqLog, hiFreqLog, essDepthDb, hiCutDb;
    deesser::MainPathSettings designed;
    int controlCountdown = 0;

    // Per-sample (processing rate) state.
    SmoothedValue listenMain, listenEss, listenHi;   // listen mix weights
    SmoothedValue bypassFade;                        // host rate, 1 = processing
    float bodyDecay = 0.0f, essDecay = 0.0f;   // follower release, per sample
    float gateCoeff = 0.0f;
    float attackForCoeff = -1.0f;
    float gate = 0.0f;
    float gateTarget = 0.0f;

    // The bypass path: the input, delayed by the oversampler's latency so it
    // lines up with the wet signal. A power of two above the largest latency.
    static constexpr int kDryLineSize = 32;
    static_assert(Oversampler::latencyFor(2) < (float)kDryLineSize,
                  "the dry line must hold the 2x round trip");

    struct Channel
    {
        Oversampler os;
        DoubleBiquad body[2], essHp[2], essLp[2], hiHp[2];
        DoubleBiquad main[deesser::kMainSections];
        float envBody = 0.0f, envEss = 0.0f;
        float dryLine[kDryLineSize] = {};
    };
    Channel chans[kMaxChannels];
    int dryWrite = 0;

    // Meters.
    float meterDecay = 0.0f;      // per host-rate sample, 300 ms
    float gateMeterDecay = 0.0f;  // per host-rate sample, 150 ms
    std::atomic<float> inPeak[kMaxChannels] {}, outPeak[kMaxChannels] {};
    std::atomic<float> essLevel { 0.0f }, bodyLevel { 0.0f };
    std::atomic<float> gateMeter { 0.0f }, triggerMeter { 0.0f };
    std::atomic<int>   latencySamples { 0 };

    SpectrumRing tap;
};

} // namespace duskaudio
