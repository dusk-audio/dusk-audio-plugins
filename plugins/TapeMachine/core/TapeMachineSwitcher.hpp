#pragma once

#include "TapeMachineDSP.hpp"

#include <atomic>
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
// Everything else a host or a preset sets (tape type, EQ standard, signal path, head width,
// other moves of Input, Output, bias, the filters, the reproduce EQ, ...) goes to the
// running path as it always did and is smoothed there.
//
// Gain Link off is the exception that shapes the rest. Unlinked, Input and Output are a
// pair, and a preset sets them one after the other, possibly blocks apart: a path on the
// Input of one preset and the Output of another is tens of dB off for as long as it is
// there. A path that takes what is set (the running one, and the incoming one of a fade
// while no second switch is asked for) takes each of the two as it arrives, as a single
// path does.
// A path that is KEPT on its settings (waiting to be faded out, fading out, or coming in
// while a second switch is asked for) is one of two things, and which is decided once,
// in the block it is first kept in:
//   - On its way. Input, Output or the link was moved in that block, or less than kStandSec
//     or kStandBlocks of the host's blocks before it: a preset may have reached the path in
//     part, and a path kept on half of it is the mismatch above. So it goes on taking
//     Input, Output and the link as they are set, as a single path would and as every kept
//     path did before there was this rule. And where Output or the link is among them its
//     Output lands (TapeMachineDSP::landOutput): what Input's ramp has put into the output
//     by the time Output follows is gone at 12 dB per millisecond and not over the output
//     gain's 20 ms. Once the link is on in such a path it is linked, and a path that is
//     linked needs none of this: its output follows its own Input.
//   - The old sound. The levels stand as they have stood for that long: the path is on a
//     setting, not on the way to one, and what is set from the next block on is the next
//     path's. It takes nothing more. (Given the levels as they came, it went up a lone
//     Output's ramp under the fade until Input followed.)
// Where this is worse than taking every level: a level moved alone, left for longer than
// that, then the deck switched in a block of its own, and the level's partner only after
// that. The kept path is the old sound and stays on that half for the rest of the wait
// and the fade, about 50 ms at 20 dB off for a pair of +20 / -20 dB where taking the levels
// reads about 13 ms and a single path 12; with a second switch of the deck in that fade
// the incoming path was started on the same half and stays on it too, about 110 ms in all.
// prepare() counts as standing (the paths are on what is set), so a level moved alone
// just before prepare() and the deck after it is the same case. The running path had been
// on that half for longer than 0.1 s already in each of them.
// In short: a kept path is the setting it stood on, or follows the levels like a single path.
//
// A preset reaches a plugin as a run of single values, and a host may deliver them over more
// than one block. So a switch is not acted on in the block it arrives in: from then on
// nothing reaches the running path (the levels of one that is on its way excepted, see
// above), and the fade starts at the first block that finds the settings as the block before
// left them, which is the next block if nothing else arrives, and kMaxWaits blocks after
// that at the latest. The new path then starts on everything set by then.
// During a fade the incoming path takes what is set, except while a second switch is asked
// for: then it keeps what it has, and the second switch is the next fade.
//
// Each block takes ONE reading of the settings (`now`) and decides and acts on that alone.
//
// What is left to the paths, and which of a path's own clean starts (TapeMachineDSP::
// processBlock) can still happen here:
//   - Bypass and the Thru path: the running path passes the input through and starts clean
//     on its way back, as before. Nothing is morphed while the input is passed through, nor
//     in the block it stops being passed through: a change of the deck made then goes to
//     the path, as it would to a single path, and is there when it comes back (a preset
//     loaded on the Thru path sets the path and the deck together).
//   - Bypass or Thru switched on DURING a fade reaches the incoming path only: the output is
//     the dry input once the fade is over, not at once. Switched off again in that fade
//     together with a switch of the deck, it goes to the incoming path the same way, which
//     takes the switch and starts clean on its way back.
//   - The latency reported is a single path's: none while the input is passed through. While
//     the newest path is kept on its settings (in the wait, and in a fade while a second
//     switch is asked for) that is what this path does, not what is asked for: a Thru path
//     asked for together with a second switch is not there until the fade is over, and until
//     then the output is the delayed one.
//   - A path never sees a change of the deck in running programme, nor, with Gain Link on, a
//     drop of Input beyond kInputDropDb: those are switches, and its clean start for them
//     cannot fire. With Gain Link off a drop of Input reaches a path that takes what is
//     set, and a kept one that is on its way, and can.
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
    static constexpr float kStandSec    = 0.1f;     // levels that stood this long, and this many
    static constexpr int   kStandBlocks = 8;        // blocks, are a setting and not the way to one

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

    // For tests, on the audio thread: fades started since prepare(), and whether one is running.
    int  fadesStarted() const noexcept { return fades; }
    bool isFading() const noexcept     { return fading; }

private:
    const TapeMachineDSP& metered() const noexcept { return path[running.load (std::memory_order_relaxed)]; }
    bool isInputDrop() const noexcept;
    bool isSwitch() const noexcept;
    void follow() noexcept;
    void startLevels() noexcept;
    void readLevels() noexcept;
    void takeAll (int which) noexcept;
    bool giveLevels (int which) noexcept;
    void keep (int newest) noexcept;
    void decide() noexcept;
    void startFade() noexcept;
    void processChunk (const float* const* inputs, float* const* outputs, int nCh, int nSamples) noexcept;

    TapeMachineDSP path[2];
    std::atomic<int> running { 0 };     // the path that runs, and during a fade the one going out
    TapeMachineSettings now;            // this block's one reading of the settings that are asked for
    std::vector<float> incomingL, incomingR;    // the incoming path's block during a fade [maxBlock]
    int maxBlock = 512;

    bool fading = false;
    int  fadePos = 0, fadeLen = 1;
    int  fades = 0;

    // What the newest path (the running one; during a fade the incoming one) is on: the deck
    // it was started on, and the Input it was last given.
    uint32_t runningKey = 0;
    float    runningInputDb = 0.0f;

    // For latencySamples(), which another thread may call: a path's latency, and whether the
    // newest path is kept on its settings (then it is processing: a path that passes the
    // input through is never kept) or takes what is asked for.
    std::atomic<int>  pathLatency { 0 };
    std::atomic<bool> newestKept { false };

    // The levels last read (Input, Output, the link), for how long they have stood as they
    // are, and whether they had stood for kStandSec and kStandBlocks before this block's
    // reading. Per path: whether it is kept, and whether it is kept as the old sound.
    float askedInputDb = 0.0f, askedOutputDb = 0.0f;
    bool  askedLinked = true, levelsStood = true;
    int   stoodSamples = 0, stoodBlocks = 0, standSamples = 1;
    bool  kept[2] = { false, false }, oldSound[2] = { false, false };

    // A switch that is waiting for the rest of its preset, and the settings its last block found.
    bool pending = false;
    int  waits = 0;
    TapeMachineSettings seen;
};
} // namespace duskaudio
