#pragma once

#include "TapeMachineDSP.hpp"

#include <atomic>
#include <cmath>
#include <cstdint>
#include <vector>

namespace duskaudio
{
//==============================================================================
// TapeMachineSwitcher — the tape machine as the plugin runs it: two paths, and a morph from
// one to the other when the deck is switched.
//
// The reference decks do not cut when a setting is switched: for a few tens of milliseconds
// the old setting and the new one are both there. A single path cannot do that. Its filters
// keep their state while their coefficients jump (the output bursts), or the state is cleared
// (the output has a gap). So there are two paths here. One runs. At a SWITCH the other one is
// restarted on the new settings, from an empty state, and the output goes from the first to
// the second over kFadeSec. The first keeps running on its OLD settings until the fade is
// over, so neither path is handed a change it would have to survive.
//
// A switch is:
//   - a change of machine, speed or calibration;
//   - with Gain Link on, Input dropping by more than kInputDropDb in one block.
// Everything else a host or a preset sets (tape type, EQ standard, a signal path other than
// Thru, head width, other moves of Input, Output, bias, the filters, the reproduce EQ, ...)
// goes to the running path as it always did and is smoothed there.
//
// Gain Link off is the exception that shapes the rest. Unlinked, Input and Output are a
// pair, and a preset sets them one after the other, possibly blocks apart: a path that is
// kept on the Input of one preset and the Output of another is tens of dB off for as long as
// it is kept there. So Input, Output and the link itself are never held back from a path
// that is unlinked: it takes all three in the block they arrive in, also while it waits to
// be faded out, fades out, or comes in while a second switch is asked for, as a single path
// would. (A drop of Input is then the path's own business, as it was before there were
// two.) Once the link is on in such a path it is linked, and a path that is linked needs
// none of this and is kept as it is: its output follows its own Input.
// One consequence: for a preset loaded from an unlinked setting that turns the link on and
// lowers Input by more than kInputDropDb, the morph does not avoid the cut. The kept path
// takes that Input with the link, the drop is its clean start, and the fade to the new path
// follows. Avoiding the cut there would take a kept path that makes no clean start of its
// own, which is a change to the path, not to this class.
// In short: every running path is either linked, or has the levels that are asked for now.
//
// A preset reaches a plugin as a run of single values, and a host may deliver them over more
// than one block. So a switch is not acted on in the block it arrives in: from then on
// nothing reaches the running path (the levels and the link of an unlinked one excepted, see
// above), and the fade starts at the first block that finds the settings as the block before
// left them, which is the next block if nothing else arrives, and kMaxWaits blocks after
// that at the latest. The new path then starts on everything set by then.
// During a fade the incoming path takes what is set, except while a second switch is asked
// for: then it keeps what it has, and the second switch is the next fade.
//
// Each block takes ONE reading of the settings (`now`) and decides and acts on that alone.
//
// Bypass and the Thru path are a morph as well, as on the reference decks, where power and
// bypass are a fade of about 45 ms either way, and like them the tape machine keeps its
// latency while the input is passed through: what goes out then is the input DELAYED by the
// latency the paths report. A path's output is late and the input is not, and a fade between
// two copies of a programme that far apart is a comb for its length (a 1 kHz tone goes down
// by 10 to 20 dB); so would be a second fade from the delayed input to the input itself,
// however short. With the input delayed there is one fade, between signals that are in step
// as far as one delay can put them (see below), and a host has no latency to take back when
// bypass is switched.
//   - on:  the paths' output to the delayed input over kThroughFadeSec;
//   - off: the reverse. The idle path is restarted on what is asked for, from an empty
//          state, when the way back begins.
// Switched the other way before a fade is through, the fade turns round where it stands.
// The path's delay is not quite the latency it reports: that covers the oversampling filters,
// and the rest of the path puts the programme a little later still, and not every frequency
// by the same amount. A fade between the path and the delayed input takes a tone down, at
// its middle, to the cosine of half the phase between the two (90 degrees is 3 dB, 120 are
// 6 dB, 180 a null), so the delay is the one for which the largest phase error from 100 Hz
// to 16 kHz is least. Measured tone by tone (tools repository,
// tools/tapemachine/switch/tm2_path_phase.cpp), with the lowpass filter open, that is the
// reported latency plus 0.104 ms on both decks (5 samples at 48 kHz; 5, 9, 10 and 20 at
// 44.1, 88.2, 96 and 192 kHz), and one sample more at 48 kHz on the American deck at
// 3.75 IPS. The delay used is the least or one sample from it in every case, with a largest
// error of 69 to 117 degrees from 44.1 to 96 kHz and up to 123 at 192 kHz. Two samples to
// either side are a null somewhere in the treble. (The delay with the largest correlation
// on pink noise, 8 samples on the American deck, is right for the bass and the middle and
// 156 degrees out at 9.5 kHz.)
// The lowpass filter, engaged (under 19 kHz), puts the programme later by its own delay,
// 1 / (Q x 2 pi x its frequency) at the frequencies well under it, 1.35 samples for 8 kHz at
// 48 kHz, and that is added: with it the largest error over the tones the path lets through
// (within 6 dB of the input) is 62 to 125 degrees for every lowpass from 19 down to 3 kHz at
// 44.1, 48 and 96 kHz and the filter's usual Q, where the delay of the open filter is up to
// 175 degrees out. (Above the filter's frequency the error is larger, on tones the filter
// has taken down by 15 dB and more. With the Q far above the 0.707 to 0.89 the presets use,
// tones above the filter's frequency stay loud where its phase has already turned, and the
// fade takes them down by 11 to 19 dB.)
// The Input path leaves the tape out, and its programme is earlier: the latency plus
// 0.080 ms on both decks and at every speed, with a largest error of 81 to 123 degrees from
// 44.1 to 96 kHz and up to 127 at 192 kHz. No one delay does better on the American deck at
// both 48 and 96 kHz, where the path is in step with 0.104 ms and 0.083 ms. (The delay of
// the other paths would put it 160 degrees out at 44.1 kHz.) With the lowpass engaged, the
// American deck's Input path is up to 146 degrees out at 3 to 5 kHz at 44.1 and 48 kHz.
// What a path's other settings do to its phase is not followed: the reproduce EQ, the tape
// type and the bias move it too. Of the 20 factory presets, 19 are within 70 to 123 degrees
// at 48 kHz; the one that has them all far from flat at 3.75 IPS is 153 degrees out near
// 3.6 kHz, and the fade takes that band down by about 12 dB (166 degrees and 16 dB at
// 44.1 kHz, where its delay rounds a sample shorter).
// The measurement stops at 16 kHz; at 88.2 kHz and above, 18 to 20 kHz are within 35 degrees
// of a null on the Swiss deck at 15 and 30 IPS.
// But passed through, the input has to be late by the latency exactly, or it would not
// cancel against a copy of itself on another track. So the delay is the path's for as long
// as the paths have a say in the output, and moves to the latency only while their gain is
// under kSlideBelow: those few samples over the last 13 ms of the fade (the reading between
// two samples is linear). Moved with the paths' gain over the whole fade instead, the two
// were out of step for most of it, and treble dipped by 4.6 dB where the reference decks dip
// by 1.4 and 2.9. The path's delay is taken from the settings of the newest path when a
// fade through the passthrough begins, and kept until that fade has settled.
// A path never sees bypass or Thru while it is heard: until the fade on is over the paths go
// on as they were, a fade between two of them included, on the settings asked for with the
// passthrough taken out (for Thru: on the signal path last asked for that is not Thru). No
// new fade between paths is started for a switch of the deck that arrives on the way to the
// passthrough: the path is kept as it is for what is left of its fade out. Then the running
// path is given what is asked for; it passes the input on and keeps the meters, as a single
// path does, while the delayed input goes out. Settings made meanwhile reach it there, and
// the path restarted on the way back starts on all of them.
// The first block after prepare() or reset() is not a transition: it starts on what is asked.
//
// The latency reported is the paths', in every state.
//
// Which of a path's own clean starts (TapeMachineDSP::processBlock) can still happen here:
//   - None for bypass and Thru: a path that passed the input through is not heard again
//     before it is restarted, or reset.
//   - A path never sees a change of the deck in running programme, nor, with Gain Link on, a
//     drop of Input beyond kInputDropDb: those are switches, and its clean start for them
//     cannot fire. With Gain Link off a drop of Input reaches the paths and can.
//
// A block larger than the one prepared for is worked through in pieces of the prepared size,
// and the wait above counts those pieces.
//
// Threads: the setters are TapeMachineSettings' and may be called from any thread; they
// write the settings that are asked for. prepare() and reset() are called while no block is
// being processed. The meter getters and latencySamples() may be called from any thread.
// processBlock() is the audio thread's.
//==============================================================================
class TapeMachineSwitcher : public TapeMachineSettings
{
public:
    static constexpr float kFadeSec     = 0.06f;    // the reference decks: 30 to 50 ms, up to 95
    static constexpr float kInputDropDb = 6.0f;     // linked, a drop of Input beyond this is a switch
    static constexpr int   kMaxWaits    = 2;        // further blocks to wait for the rest of a preset
    static constexpr float kThroughFadeSec = 0.045f;    // the paths' output <-> the delayed input
    static constexpr float kSlideBelow     = 0.2f;      // the delay moves while the paths' gain is under this
    // The path's delay beyond its reported latency, in seconds (see above): on both decks,
    // on the American deck at 3.75 IPS, and on the Input path; the lowpass filter adds its own
    // under kLowpassOpenHz. kPathDelayMostSec is more than any of them can come to (the
    // lowpass at its lowest frequency and Q), for the size of the delay line.
    static constexpr double kPathDelaySec = 0.000104, kPathDelaySlowSec = 0.000125, kPathDelayInputSec = 0.00008;
    static constexpr double kPathDelayMostSec = 0.00035;
    static constexpr float  kLowpassOpenHz = 19000.0f;
    // By how much a path on these settings is later than the latency it reports, in seconds,
    // and for tests the delay of the input that is in step with it, in samples.
    static double pathDelaySec (const TapeMachineSettings& of) noexcept;
    int pathDelaySamples (const TapeMachineSettings& of) const noexcept
    {
        return latency + static_cast<int> (std::lround (pathDelaySec (of) * rate));
    }

    void prepare (double sampleRate, int maxBlockSize);   // may allocate; setup thread only
    void reset();
    void processBlock (const float* const* inputs, float* const* outputs, int nCh, int nSamples) noexcept;
    int  latencySamples() const noexcept;

    float getVuL() const noexcept      { return metered().getVuL(); }
    float getVuR() const noexcept      { return metered().getVuR(); }
    float getInVuL() const noexcept    { return metered().getInVuL(); }
    float getInVuR() const noexcept    { return metered().getInVuR(); }
    float getInPeakL() const noexcept  { return metered().getInPeakL(); }
    float getInPeakR() const noexcept  { return metered().getInPeakR(); }
    float getOutPeakL() const noexcept { return metered().getOutPeakL(); }
    float getOutPeakR() const noexcept { return metered().getOutPeakR(); }

    // For tests, on the audio thread: fades between paths started since prepare(), whether
    // one is running, and whether the output is on its way to or from the passed-through input.
    int  fadesStarted() const noexcept { return fades; }
    bool isFading() const noexcept     { return fading; }
    bool isFadingThrough() const noexcept { return ! throughSettled(); }

private:
    const TapeMachineDSP& metered() const noexcept { return path[running.load (std::memory_order_relaxed)]; }
    bool isInputDrop() const noexcept;
    bool isSwitch() const noexcept;
    void follow() noexcept;
    bool giveLevels (TapeMachineDSP& kept) const noexcept;
    void keep (TapeMachineDSP& newest) noexcept;
    void decide() noexcept;
    void startFade() noexcept;
    void startWet() noexcept;
    void readSettings() noexcept;
    void settleThrough (bool through) noexcept;
    bool throughSettled() const noexcept;
    void feedDelay (const float* const* inputs, int nCh, int nSamples) noexcept;
    void stepThrough (int nCh, int nSamples) noexcept;
    void processChunk (const float* const* inputs, float* const* outputs, int nCh, int nSamples) noexcept;
    void processPaths (const float* const* inputs, float* const* outputs, int nCh, int nSamples) noexcept;

    TapeMachineDSP path[2];
    std::atomic<int> running { 0 };     // the path that runs, and during a fade the one going out
    TapeMachineSettings asked;          // this block's one reading of the settings that are asked for
    TapeMachineSettings now;            // that reading with bypass and Thru taken out: what a path that is heard runs on
    int lastPath = 0;                   // the signal path last asked for that is not Thru
    std::vector<float> incomingL, incomingR;    // the incoming path's block during a fade [maxBlock]
    int maxBlock = 512;

    bool fading = false;
    int  fadePos = 0, fadeLen = 1;
    int  fades = 0;

    // What the newest path (the running one; during a fade the incoming one) is on: the deck
    // it was started on, and the Input it was last given.
    uint32_t runningKey = 0;
    float    runningInputDb = 0.0f;
    double   runningDelaySec = 0.0;     // its delay beyond the latency (pathDelaySec)

    // The passthrough. `wet`: the paths are on `now` and are, or are part of, the output
    // (otherwise the running path is on `asked` and the output is the delayed input).
    // wetPos is the fade: from 0 (none of the paths' output) to wetLen (all of it); each
    // sample moves it one step towards what is asked for.
    bool wet = true, wetAsked = true;
    int  wetPos = 1, wetLen = 1;
    bool firstBlock = true;             // no block since prepare() or reset()
    // The input of the last samples, as far back as the longer of the two decks' delays, and
    // room for a block. `excess` is what the path's delay has over the latency for the deck
    // of the newest path when the fade began.
    std::vector<float> delayL, delayR;
    double rate = 44100.0;
    int latency = 0, excess = 0, delayAt = 0;
    bool wasMixing = false;     // a fade through the passthrough was running when the last block ended
    // One block of the passed-through side of the mix (the delayed input) and the paths'
    // gain for each of its samples. [maxBlock] each.
    std::vector<float> throughL, throughR, wetGain;

    // For latencySamples(), which another thread may call: a path's latency.
    std::atomic<int>  pathLatency { 0 };

    // A switch that is waiting for the rest of its preset, and the settings its last block found.
    bool pending = false;
    int  waits = 0;
    TapeMachineSettings seen;
};
} // namespace duskaudio
