#include "TapeMachineSwitcher.hpp"

#include <algorithm>
#include <cmath>

namespace duskaudio
{
void TapeMachineSwitcher::prepare (double sampleRate, int maxBlockSize)
{
    if (! std::isfinite (sampleRate) || sampleRate <= 0.0) sampleRate = 44100.0;
    if (maxBlockSize <= 0) maxBlockSize = 512;
    maxBlock = maxBlockSize;
    incomingL.assign (static_cast<size_t> (maxBlock), 0.0f);
    incomingR.assign (static_cast<size_t> (maxBlock), 0.0f);
    throughL.assign (static_cast<size_t> (maxBlock), 0.0f);
    throughR.assign (static_cast<size_t> (maxBlock), 0.0f);
    wetGain.assign (static_cast<size_t> (maxBlock), 0.0f);
    fadeLen = std::max (1, static_cast<int> (kFadeSec * static_cast<float> (sampleRate)));
    standSamples = std::max (1, static_cast<int> (kStandSec * static_cast<float> (sampleRate)));
    wetLen  = std::max (1, static_cast<int> (kThroughFadeSec * static_cast<float> (sampleRate)));

    // Both paths are sized here; the idle one is restarted on its settings when its turn comes.
    // They are given the settings with the passthrough taken out: if the first block asks
    // for the passthrough the running one is handed it there, and if it asks for a path,
    // with a switch of the deck or without, none is heard on bypass or Thru.
    readSettings();
    for (TapeMachineDSP& p : path)
    {
        p.copySettingsFrom (now);
        p.prepare (sampleRate, maxBlock, TapeMachineDSP::Transitions::Switcher);
    }
    startLevels();
    running.store (0, std::memory_order_relaxed);
    // Stored here only: a path's processing latency changes in prepare() alone, since its
    // oversampling factor is pinned (TapeMachineDSP's factorFromChoice). Were the factor to
    // follow the parameter again, this would have to be published per block.
    latency = std::max (0, path[0].processingLatencySamples());
    pathLatency.store (latency, std::memory_order_relaxed);
    rate = sampleRate;
    excess = 0;
    mostBeyond = static_cast<int> (std::ceil (kPathDelayMostSec * sampleRate));
    // The longest delay read, one sample more for the reading between two of them, and a block.
    const size_t line = static_cast<size_t> (latency + mostBeyond + 1 + maxBlock);
    delayL.assign (line, 0.0f);
    delayR.assign (line, 0.0f);
    delayAt = 0;
    fades = 0;
    fading = false;
    fadePos = 0;
    pending = false;
    waits = 0;
    follow();
    settleThrough (asked.isPassthrough());
    firstBlock = true;
}

// The running path, given the settings that are asked for (the passthrough taken out, as in
// prepare()) and reset; a fade is over. (For how long the levels have stood is left to the
// next block's reading, which finds what was moved since the last one.)
void TapeMachineSwitcher::reset()
{
    const int runs = running.load (std::memory_order_relaxed);
    readSettings();
    takeAll (runs);
    path[runs].reset();
    std::fill (delayL.begin(), delayL.end(), 0.0f);
    std::fill (delayR.begin(), delayR.end(), 0.0f);
    delayAt = 0;
    fading = false;
    fadePos = 0;
    pending = false;
    waits = 0;
    follow();
    settleThrough (asked.isPassthrough());
    firstBlock = true;
}

// The one reading of the settings that are asked for, and the same with the passthrough
// taken out: bypass off and, for the Thru path, the signal path last asked for that is not Thru.
void TapeMachineSwitcher::readSettings() noexcept
{
    asked.copySettingsFrom (*this);
    now.copySettingsFrom (asked);
    now.setBypass (false);
    if (asked.signalPath() == TapeCore::Thru) now.setSignalPath (lastPath);
    else lastPath = asked.signalPath();
}

// Where the fade stands when nothing is on its way: all of the paths' output, or none of it.
void TapeMachineSwitcher::settleThrough (bool through) noexcept
{
    wet = wetAsked = ! through;
    wetPos = through ? 0 : wetLen;
}

bool TapeMachineSwitcher::throughSettled() const noexcept
{
    return wetPos == (wetAsked ? wetLen : 0);
}

int TapeMachineSwitcher::latencySamples() const noexcept
{
    // A path's (both have the same), whatever is asked for: the passed-through input is
    // delayed by as much. Nothing of a path is read here: a path may be restarted while this
    // is called.
    return pathLatency.load (std::memory_order_relaxed);
}

// By how much a path on these settings is later than the latency it reports, in seconds.
// The speed is the tape's: the Input path leaves the tape out, and is in step with the
// latency at every speed.
double TapeMachineSwitcher::pathDelaySec (const TapeMachineSettings& of) noexcept
{
    const bool onTape = of.signalPath() == TapeCore::Repro || of.signalPath() == TapeCore::Sync;
    const bool slowAmerican = onTape && of.tapeMachine() == TapeCore::American && of.tapeSpeed() == TapeCore::Speed_3_75_IPS;
    double sec = slowAmerican ? kSlowAmericanSec : 0.0;
    const float hz = of.lowpassHz(), q = of.lowpassQ();
    if (hz < kLowpassOpenHz && hz > 0.0f && q > 0.0f)
        sec += 1.0 / (static_cast<double> (q) * 6.283185307179586 * static_cast<double> (hz));
    return std::min (sec, kPathDelayMostSec);
}

// What a path `sec` later than the latency is later by, in whole samples. The latency counts
// the path's own TapeCore::kPathDelaySec rounded to whole samples (TapeMachineDSP::
// activeLatencySamples), and what lies beyond it is added to that before it is rounded: the
// delay of the input is the path's, rounded once, as it was before the latency counted the
// 0.104 ms. (Rounded apart, the two came to a sample more than their sum at 44.1 kHz, where
// 0.104 ms is 4.59 samples and counted as 5: with the lowpass at 16 kHz the Swiss deck read
// 128 degrees on the Repro path and 135 on the Input path, where one sample less reads 78
// and 83.) No more than the line is sized for.
int TapeMachineSwitcher::beyondLatency (double sec) const noexcept
{
    const double counted = static_cast<double> (TapeCore::kPathDelaySec) * rate;
    const long beyond = std::lround (counted + sec * rate) - std::lround (counted);
    return static_cast<int> (std::clamp (beyond, 0L, static_cast<long> (mostBeyond)));
}

// With Gain Link on, Input below what the newest path is on by more than kInputDropDb.
bool TapeMachineSwitcher::isInputDrop() const noexcept
{
    return now.isGainLinked() && runningInputDb - now.inputGainDb() > kInputDropDb;
}

// `now` against what the newest path is on.
bool TapeMachineSwitcher::isSwitch() const noexcept
{
    return now.topologyKey() != runningKey || now.tapeType() != runningTapeType || isInputDrop();
}

// The newest path has been given `now`: that is what later readings are compared with.
void TapeMachineSwitcher::follow() noexcept
{
    runningKey = now.topologyKey();
    runningTapeType = now.tapeType();
    runningInputDb = now.inputGainDb();
    runningDelaySec = pathDelaySec (now);
}

// For how long the levels have stood (see the header). After prepare() they have: the
// paths are on what is set, and that is taken for a setting.
void TapeMachineSwitcher::startLevels() noexcept
{
    askedInputDb = now.inputGainDb();
    askedOutputDb = now.outputGainDb();
    askedLinked = now.isGainLinked();
    stoodSamples = standSamples;
    stoodBlocks = kStandBlocks;
    levelsStood = true;
    kept[0] = kept[1] = oldSound[0] = oldSound[1] = false;
}

// Compare the level controls to the previous block. The block in which a level arrives
// counts toward how long it has stood, since the host sets it before that block renders.
void TapeMachineSwitcher::readLevels() noexcept
{
    const float input = now.inputGainDb(), output = now.outputGainDb();
    const bool linked = now.isGainLinked();
    const bool outputOrLinkChanged = output != askedOutputDb || linked != askedLinked;
    const bool levelsChanged = input != askedInputDb || outputOrLinkChanged;
    const bool largeUnlinkedDrop = ! fading && ! askedLinked && ! outputOrLinkChanged
                                && askedInputDb - input > TapeMachineDSP::kLargeInputDropDb;
    // If the deck is switched in this block, the old pair is still usable even
    // though a large Input-only drop just arrived (#396). This applies to the outgoing
    // path of a new fade; an already-incoming path can still take parts of a later change.
    levelsStood = stoodSamples >= standSamples && stoodBlocks >= kStandBlocks && (! levelsChanged || largeUnlinkedDrop);
    if (levelsChanged)
        stoodSamples = stoodBlocks = 0;
    askedInputDb = input;
    askedOutputDb = output;
    askedLinked = linked;
}

// A path takes everything that is set, and is not kept.
void TapeMachineSwitcher::takeAll (int which) noexcept
{
    path[which].copySettingsFrom (now);
    kept[which] = oldSound[which] = false;
}

// For a path that is kept on its settings (waiting to be faded out, fading out, or coming in
// while a second switch is asked for). In the first block it is kept in, it is the old sound
// if the levels have stood, and takes nothing from then on. Otherwise, and if it is unlinked,
// it takes Input, Output and the link all the same, whatever is asked for, and where Output
// or the link is among them, its Output lands; with the link it becomes a linked path, and
// is kept from then on. Returns whether the path took the levels.
bool TapeMachineSwitcher::giveLevels (int which) noexcept
{
    TapeMachineDSP& p = path[which];
    if (! kept[which])
    {
        kept[which] = true;
        oldSound[which] = levelsStood;
    }
    if (oldSound[which] || p.isGainLinked()) return false;
    const bool outputAsked = p.outputGainDb() != now.outputGainDb() || p.isGainLinked() != now.isGainLinked();
    p.setInputGainDb (now.inputGainDb());
    p.setOutputGainDb (now.outputGainDb());
    p.setAutoComp (now.isGainLinked());
    if (outputAsked) p.landOutput();
    return true;
}

// The newest path is kept on its settings for this block, the levels of one that is on its
// way excepted. An Input it takes is the Input it is on, and later drops are counted from there:
// otherwise a level it has already been given could pass for a drop, and a switch that was
// taken back for a switch still. Not so when the drop is the switch that is being waited
// for: counted from the new Input there would be no switch left to wait for.
void TapeMachineSwitcher::keep (int newest) noexcept
{
    const bool dropIsTheSwitch = isInputDrop();
    if (giveLevels (newest) && ! dropIsTheSwitch) runningInputDb = now.inputGainDb();
}

// Starts the idle path on `now`.
void TapeMachineSwitcher::startFade() noexcept
{
    const int from = running.load (std::memory_order_relaxed);
    TapeMachineDSP& next = path[1 - from];
    takeAll (1 - from);
    next.restart();
    next.copyMeterStateFrom (path[from]);
    follow();
    fading = true;
    fadePos = 0;
    pending = false;
    waits = 0;
    ++fades;
}

// The way back from the passthrough: the idle path starts on `now`, from an empty state, and
// is the running one from here on. The one that passed the input through is left as it is.
void TapeMachineSwitcher::startWet() noexcept
{
    const int from = running.load (std::memory_order_relaxed);
    TapeMachineDSP& next = path[1 - from];
    takeAll (1 - from);
    next.restart();
    next.copyMeterStateFrom (path[from]);
    running.store (1 - from, std::memory_order_relaxed);
    follow();
    wet = true;
}

// What this block does with the settings that are asked for.
void TapeMachineSwitcher::decide() noexcept
{
    readSettings();                     // the one reading
    readLevels();
    const bool through = asked.isPassthrough();

    wetAsked = ! through;
    const int runs = running.load (std::memory_order_relaxed);

    if (firstBlock)
    {
        // The first block starts on the requested monitor and passthrough state.
        settleThrough (through);
        firstBlock = false;
        if (! through && now.signalPath() != path[runs].signalPath() && isSwitch())
        {
            // Apply the deck and monitor together when both arrive before any audio.
            // A deck or level change alone still takes the usual preset-switch path.
            takeAll (runs);
            path[runs].restart();
            follow();
            return;
        }
    }

    if (! wet)
    {
        // The running path passes the input through and takes what is set. On the way back
        // the other one starts on all of it.
        if (through)
        {
            path[runs].copySettingsFrom (asked);
            kept[runs] = oldSound[runs] = false;
        }
        else startWet();
        return;
    }

    if (fading)
    {
        // The incoming path takes what is set, except while a second switch is asked for:
        // then it keeps what it has (half of the next preset would be worse than none of
        // it), and the second switch is the next fade. The outgoing path keeps its settings
        // throughout. The levels reach either one that is kept and on its way.
        giveLevels (runs);
        if (! isSwitch())
        {
            takeAll (1 - runs);
            follow();
        }
        else
            keep (1 - runs);
        return;
    }

    if (! isSwitch())
    {
        pending = false;
        takeAll (runs);
        follow();
        return;
    }

    // A switch. The running path is left on its old settings from here on (the levels of
    // one that is on its way excepted).
    keep (runs);
    if (through)
    {
        // On its way to the passthrough the path is kept for what is left of its fade out:
        // a new path would be started for something that is no longer heard.
        pending = false;
        return;
    }
    // Wait for the block that finds the settings as the block before left them: the rest of
    // a preset may still be on its way.
    if (! pending)
    {
        pending = true;
        waits = 0;
        seen.copySettingsFrom (now);
        return;
    }
    if (! now.sameSettingsAs (seen) && waits < kMaxWaits)
    {
        ++waits;
        seen.copySettingsFrom (now);
        return;
    }
    startFade();
}

// The input into the delay, block by block.
void TapeMachineSwitcher::feedDelay (const float* const* inputs, int nCh, int nSamples) noexcept
{
    const int size = static_cast<int> (delayL.size());
    const int first = std::min (nSamples, size - delayAt);
    float* const lines[2] = { delayL.data(), delayR.data() };
    for (int ch = 0; ch < nCh; ++ch)
    {
        std::copy (inputs[ch], inputs[ch] + first, lines[ch] + delayAt);
        std::copy (inputs[ch] + first, inputs[ch] + nSamples, lines[ch]);
    }
}

// One block of the passed-through side (the input, delayed) and of the paths' gain, each
// sample from where the fade stands, followed by one step towards what is asked for.
// The delay is the path's own while the paths' gain is kSlideBelow or more, the reported
// latency when it is none, and in between it moves with that gain, read between two
// samples. So the passed-through side is in step with the paths for as long as they have a
// say in the output, and exactly at the latency once they are gone.
// Called after feedDelay() and before the delay's position moves on.
void TapeMachineSwitcher::stepThrough (int nCh, int nSamples) noexcept
{
    const int size = static_cast<int> (delayL.size());
    const float* const lines[2] = { delayL.data(), delayR.data() };
    float* const through[2] = { throughL.data(), throughR.data() };
    for (int i = 0; i < nSamples; ++i)
    {
        float w = 0.0f;
        if (wetPos >= wetLen) w = 1.0f;
        else if (wetPos > 0) w = 0.5f - 0.5f * std::cos (3.14159265358979f * static_cast<float> (wetPos) / static_cast<float> (wetLen));
        wetGain[static_cast<size_t> (i)] = w;
        const float more = static_cast<float> (excess) * std::min (1.0f, w / kSlideBelow);   // beyond the latency, in samples
        const int whole = static_cast<int> (more);
        const float part = more - static_cast<float> (whole);
        const int at = (delayAt + i - latency - whole + 2 * size) % size, before = (at - 1 + size) % size;
        for (int ch = 0; ch < nCh; ++ch)
            through[ch][i] = part <= 0.0f ? lines[ch][at] : lines[ch][at] + part * (lines[ch][before] - lines[ch][at]);
        if (wetAsked) { if (wetPos < wetLen) ++wetPos; }
        else          { if (wetPos > 0) --wetPos; }
    }
}

void TapeMachineSwitcher::processChunk (const float* const* inputs, float* const* outputs, int nCh, int nSamples) noexcept
{
    decide();
    stoodSamples = std::min (stoodSamples + nSamples, standSamples);
    // Before a path writes anything: a host may hand over the same memory for input and
    // output. With all of the output the paths', it is theirs to the bit below.
    const bool mixThrough = ! throughSettled();
    if (mixThrough && ! wasMixing) excess = beyondLatency (runningDelaySec);    // a fade begins: the newest path's settings
    feedDelay (inputs, nCh, nSamples);
    if (mixThrough || ! wet) stepThrough (nCh, nSamples);
    wasMixing = ! throughSettled();     // as this block leaves it: a fade that ends in it is over
    delayAt = (delayAt + nSamples) % static_cast<int> (delayL.size());

    // While the input is passed through the running path still runs: it passes the input
    // on and keeps the meters, and what goes out is the delayed input.
    processPaths (inputs, outputs, nCh, nSamples);

    if (mixThrough || ! wet)
    {
        const float* const through[2] = { throughL.data(), throughR.data() };
        for (int ch = 0; ch < nCh; ++ch)
        {
            float* out = outputs[ch];
            for (int i = 0; i < nSamples; ++i)
            {
                const float w = wetGain[static_cast<size_t> (i)];
                if (w >= 1.0f) continue;                            // the paths alone, to the bit
                out[i] = w <= 0.0f ? through[ch][i] : through[ch][i] + w * (out[i] - through[ch][i]);
            }
        }
    }
    if (wet && ! wetAsked && wetPos == 0)
    {
        // The fade to the passthrough has reached its end in this block (and the paths
        // were heard to its end, a fade between two of them included): nothing of the
        // paths is heard any more. A fade between two of them is over with that, and the
        // running one is the one that passes the input through from the next block on,
        // whatever that block asks for: asked back then, the way back is onto the idle path
        // restarted on what is asked for, whatever the host's blocks are. (Left to the next
        // block to find, the way back in that block came onto the same path, with its
        // state, and the block size decided which: found in review.)
        fading = false;
        wet = false;
    }
}

// The running path, or during a fade between two paths both of them and their mix.
void TapeMachineSwitcher::processPaths (const float* const* inputs, float* const* outputs, int nCh, int nSamples) noexcept
{
    const int runs = running.load (std::memory_order_relaxed);
    if (! fading)
    {
        path[runs].processBlock (inputs, outputs, nCh, nSamples);
        return;
    }

    // The incoming path first, into its own buffers: a host may hand over the same memory
    // for input and output, and the outgoing path writes there.
    float* incoming[2] = { incomingL.data(), incomingR.data() };
    path[1 - runs].processBlock (inputs, incoming, nCh, nSamples);
    path[runs].processBlock (inputs, outputs, nCh, nSamples);

    // Equal gain, a raised cosine: the two paths carry the same programme and are in step
    // (same latency), so their sum at equal gains is the programme again.
    for (int ch = 0; ch < nCh; ++ch)
    {
        float* out = outputs[ch];
        const float* in = incoming[ch];
        for (int i = 0; i < nSamples; ++i)
        {
            const int pos = fadePos + i;
            if (pos >= fadeLen) { out[i] = in[i]; continue; }       // over: the incoming path alone, to the bit
            const float t = static_cast<float> (pos) / static_cast<float> (fadeLen);
            const float g = 0.5f - 0.5f * std::cos (3.14159265358979f * t);
            out[i] += g * (in[i] - out[i]);
        }
    }
    fadePos += nSamples;
    if (fadePos >= fadeLen)
    {
        fading = false;
        running.store (1 - runs, std::memory_order_relaxed);
    }
}

void TapeMachineSwitcher::processBlock (const float* const* inputs, float* const* outputs, int nCh, int nSamples) noexcept
{
    if (nSamples <= 0) return;
    nCh = clampI (nCh, 1, 2);
    // A block larger than the one prepared for: in pieces of the prepared size.
    for (int done = 0; done < nSamples; )
    {
        const int n = std::min (nSamples - done, maxBlock);
        const float* in[2] = { inputs[0] + done, nCh > 1 ? inputs[1] + done : inputs[0] + done };
        float* out[2] = { outputs[0] + done, nCh > 1 ? outputs[1] + done : outputs[0] + done };
        processChunk (in, out, nCh, n);
        done += n;
    }
    // For how long the levels have stood counts the host's blocks, not those pieces, and the
    // block a level arrived in among them: it was in effect for all of it (readLevels).
    stoodBlocks = std::min (stoodBlocks + 1, kStandBlocks);
}
} // namespace duskaudio
