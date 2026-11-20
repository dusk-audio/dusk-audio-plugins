#include "TapeMachineSwitcher.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace duskaudio
{
void TapeMachineSwitcher::prepare (double sampleRate, int maxBlockSize)
{
    if (! std::isfinite (sampleRate) || sampleRate <= 0.0) sampleRate = 44100.0;
    if (maxBlockSize <= 0) maxBlockSize = 512;
    maxBlock = maxBlockSize;
    incomingL.assign (static_cast<size_t> (maxBlock), 0.0f);
    incomingR.assign (static_cast<size_t> (maxBlock), 0.0f);
    fadeLen = std::max (1, static_cast<int> (kFadeSec * static_cast<float> (sampleRate)));

    // Both paths are sized here; the idle one is restarted on its settings when its turn comes.
    now.copySettingsFrom (*this);
    for (TapeMachineDSP& p : path)
    {
        p.copySettingsFrom (now);
        p.prepare (sampleRate, maxBlock);
    }
    running.store (0, std::memory_order_release);
    pathLatency.store (path[0].processingLatencySamples(), std::memory_order_relaxed);
    const int delay = pathLatency.load (std::memory_order_relaxed);
    for (auto& channel : dry)
        channel.assign (static_cast<size_t> (delay) + static_cast<size_t> (maxBlock), 0.0f);
    wetDryLen = std::max (1, static_cast<int> (0.035 * sampleRate));
    dryBridgeLen = std::max (1, static_cast<int> (0.005 * sampleRate));
    dryPos = -1;
    splitLevelAt = -1;
    levelHold = 0;
    blockGainStep = recentGainMove = 0.0f;
    keptPassthrough.store (kFollows, std::memory_order_release);
    fades = 0;
    fading = false;
    fadePos = 0;
    pending = false;
    waits = 0;
    follow();
}

// The running path, given the settings that are asked for and reset; a fade is over.
void TapeMachineSwitcher::reset()
{
    TapeMachineDSP& runs = path[running.load (std::memory_order_acquire)];
    now.copySettingsFrom (*this);
    runs.copySettingsFrom (now);
    runs.reset();
    for (auto& channel : dry) std::fill (channel.begin(), channel.end(), 0.0f);
    dryPos = -1;
    splitLevelAt = -1;
    levelHold = 0;
    blockGainStep = recentGainMove = 0.0f;
    keptPassthrough.store (kFollows, std::memory_order_release);
    fading = false;
    fadePos = 0;
    pending = false;
    waits = 0;
    follow();
}

int TapeMachineSwitcher::latencySamples() const noexcept
{
    // A wait or fade publishes the timing that was rendered. A steady path also
    // responds to a passthrough setter before the next process call.
    const int kept = keptPassthrough.load (std::memory_order_acquire);
    const bool through = kept == kFollows ? isPassthrough() : kept == kKeptThrough;
    return through ? 0 : pathLatency.load (std::memory_order_relaxed);
}

// With Gain Link on, Input below what the newest path is on by more than kInputDropDb.
bool TapeMachineSwitcher::isInputDrop() const noexcept
{
    return now.isGainLinked() && runningInputDb - now.inputGainDb() > kInputDropDb;
}

// `now` against what the newest path is on.
bool TapeMachineSwitcher::isSwitch() const noexcept
{
    return now.topologyKey() != runningKey || isInputDrop();
}

// The newest path has been given `now`: that is what later readings are compared with.
void TapeMachineSwitcher::follow() noexcept
{
    runningKey = now.topologyKey();
    runningInputDb = now.inputGainDb();
}

// Remember only changes actually delivered to a wet path. A queued edit to a
// held linked path can disappear without ever affecting its audible gain.
void TapeMachineSwitcher::rememberLevelStep (const TapeMachineDSP& previous) noexcept
{
    const auto unlinkedGain = [] (const TapeMachineSettings& settings) noexcept {
        return settings.isGainLinked() ? 0.0f : settings.inputGainDb() + settings.outputGainDb();
    };
    const float gainStep = unlinkedGain (now) - unlinkedGain (previous);
    if (std::abs (gainStep) > std::abs (blockGainStep)) blockGainStep = gainStep;
}

// Both paths can receive the same part of a preset in a chunk. Count the
// largest actual step once. Small steps in one direction add up, while
// reversals cancel. The accumulated move relaxes by 6 dB per deck-morph
// interval, so widely separated knob moves do not become one preset step.
void TapeMachineSwitcher::updateWetTail (int nSamples) noexcept
{
    if (blockGainStep != 0.0f)
    {
        const float excursion = recentGainMove + blockGainStep;
        if (std::abs (blockGainStep) > kInputDropDb || std::abs (excursion) > kInputDropDb)
            levelHold = fadeLen;
        recentGainMove = std::clamp (excursion, -kInputDropDb, kInputDropDb);
    }
    if (recentGainMove != 0.0f)
    {
        const float decay = kInputDropDb * static_cast<float> (nSamples) / static_cast<float> (fadeLen);
        recentGainMove -= std::clamp (recentGainMove, -decay, decay);
    }
    if (dryPos >= 0 && dryPos < wetDryLen && levelHold > 0 && splitLevelAt < 0 && now.isPassthrough())
        splitLevelAt = dryPos;
    levelHold = std::max (0, levelHold - nSamples);
}

// For a path that is kept on its settings (waiting to be faded out, fading out, or coming in
// while a second switch is asked for): if it is unlinked it takes Input, Output and the link
// all the same, whatever is asked for. With the link it becomes a linked path, and is kept
// from then on. Returns whether the path took them.
bool TapeMachineSwitcher::giveLevels (TapeMachineDSP& kept) noexcept
{
    if (kept.isGainLinked()) return false;
    rememberLevelStep (kept);
    kept.setInputGainDb (now.inputGainDb());
    kept.setOutputGainDb (now.outputGainDb());
    kept.setAutoComp (now.isGainLinked());
    return true;
}

// The newest path is kept on its settings for this block, the levels of an unlinked one
// excepted. An Input it takes is the Input it is on, and later drops are counted from there:
// otherwise a level it has already been given could pass for a drop, and a switch that was
// taken back for a switch still. Not so when the drop is the switch that is being waited
// for: counted from the new Input there would be no switch left to wait for.
void TapeMachineSwitcher::keep (TapeMachineDSP& newest) noexcept
{
    const bool dropIsTheSwitch = isInputDrop();
    if (giveLevels (newest) && ! dropIsTheSwitch) runningInputDb = now.inputGainDb();
}

// Starts the idle path on `now`.
void TapeMachineSwitcher::startFade() noexcept
{
    const int from = running.load (std::memory_order_acquire);
    TapeMachineDSP& next = path[1 - from];
    rememberLevelStep (path[from]);
    next.copySettingsFrom (now);
    next.restart();
    next.copyMeterStateFrom (path[from]);
    follow();
    if (path[from].isPassthrough())
    {
        // Leaving passthrough with a deck change. The old signal is the raw
        // input in our history. Only the freshly started wet path needs to run.
        dryPos = wetDryLen + dryBridgeLen;
        running.store (1 - from, std::memory_order_release);
    }
    else
        fading = true;
    fadePos = 0;
    pending = false;
    waits = 0;
    ++fades;
}

// What this block does with the settings that are asked for.
void TapeMachineSwitcher::decide() noexcept
{
    now.copySettingsFrom (*this);       // the one reading
    const int runs = running.load (std::memory_order_acquire);

    const bool through = now.isPassthrough();
    if (through && dryPos == wetDryLen + dryBridgeLen)
    {
        // First entirely dry chunk. A reversal before here would have used
        // the existing wet path and the same envelope in the other direction.
        const int newest = fading ? 1 - runs : runs;
        path[newest].copySettingsFrom (now);
        running.store (newest, std::memory_order_release);
        fading = false;
        dryPos = -1;
        splitLevelAt = -1;
        follow();
        return;
    }

    // Entering passthrough during the preset wait cancels the unstarted
    // switch. The old path must not hold half an unlinked preset audible.
    if (through && dryPos < 0 && (fading || (! pending && ! path[runs].isPassthrough() && isSwitch())))
    {
        dryPos = 0;
        pending = false;
        ++fades;
    }
    if (fading || dryPos >= 0)
    {
        // The wet mix continues underneath a reversible passthrough transition.
        // Keep its deck settings while dry or a second switch is requested.
        if (fading) giveLevels (path[runs]);
        TapeMachineDSP& newest = path[fading ? 1 - runs : runs];
        if (! through && ! isSwitch())
        {
            rememberLevelStep (newest);
            newest.copySettingsFrom (now);
            follow();
        }
        else
            keep (newest);
        return;
    }

    // While the input is passed through there is nothing to morph: the path takes the
    // settings and starts clean on its way back, as it always did.
    if (! isSwitch() || now.isPassthrough())
    {
        pending = false;
        if (through)
        {
            levelHold = 0;
            recentGainMove = 0.0f;
        }
        else
            rememberLevelStep (path[runs]);
        path[runs].copySettingsFrom (now);
        follow();
        return;
    }

    // A switch. The running path is left on its old settings from here on (unlinked levels
    // excepted). Wait for the block that finds the settings as the block before left them:
    // the rest of a preset may still be on its way.
    keep (path[runs]);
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

// Keep the input history before either path can overwrite an in-place buffer.
// A steady block at least as long as the delay only copies its last few samples.
void TapeMachineSwitcher::rememberDry (const float* const* inputs, int nCh, int nSamples, bool mixDry) noexcept
{
    const int delay = pathLatency.load (std::memory_order_relaxed);
    for (int ch = 0; ch < 2; ++ch)
    {
        float* history = dry[ch].data();
        const float* in = inputs[ch < nCh ? ch : 0];
        if (mixDry)
            std::copy_n (in, nSamples, history + delay);
        else
        {
            const int count = std::min (nSamples, delay);
            if (count < delay)
                std::memmove (history, history + count, static_cast<size_t> (delay - count) * sizeof (float));
            std::copy_n (in + (nSamples - count), count, history + delay - count);
        }
    }
}

// A split level step accelerates the remainder of the 35 ms wet stage by 14
// (at most 2.5 ms). Hold aligned dry until the original five-ms bridge starts.
int TapeMachineSwitcher::passthroughPosition (int elapsed) const noexcept
{
    if (splitLevelAt < 0 || elapsed >= wetDryLen) return elapsed;
    const int64_t advanced = splitLevelAt + 14LL * (elapsed - splitLevelAt);
    return static_cast<int> (std::min<int64_t> (wetDryLen, advanced));
}

// Only fades that cross between a processing path and passthrough use this mix.
// The wet signal meets delayed dry. The separate five-ms fade changes dry timing.
void TapeMachineSwitcher::mixPassthrough (float* const* outputs, int nCh, int nSamples) noexcept
{
    const int delay = pathLatency.load (std::memory_order_relaxed);
    const int total = wetDryLen + dryBridgeLen;
    const int direction = now.isPassthrough() ? 1 : -1;
    if (direction < 0 && splitLevelAt >= 0)
    {
        dryPos = passthroughPosition (dryPos);
        splitLevelAt = -1;
    }
    for (int ch = 0; ch < nCh; ++ch)
    {
        float* out = outputs[ch];
        const float* aligned = dry[ch].data();
        const float* raw = aligned + delay;
        for (int i = 0; i < nSamples; ++i)
        {
            const int pos = passthroughPosition (dryPos + direction * i);
            if (pos <= 0) continue;
            if (pos >= total) { out[i] = raw[i]; continue; }
            const bool bridge = pos >= wetDryLen;
            const float t = bridge ? static_cast<float> (pos - wetDryLen) / dryBridgeLen
                                   : static_cast<float> (pos) / wetDryLen;
            const float g = 0.5f - 0.5f * std::cos (3.14159265358979f * t);
            const float from = bridge ? aligned[i] : out[i];
            const float to = bridge ? raw[i] : aligned[i];
            out[i] = from + g * (to - from);
        }
    }
    dryPos = std::clamp (dryPos + direction * nSamples, 0, total);
    if (dryPos == 0) dryPos = -1;
    for (auto& channel : dry)
        std::memmove (channel.data(), channel.data() + nSamples, static_cast<size_t> (delay) * sizeof (float));
}

TapeMachineSwitcher::RenderState TapeMachineSwitcher::processChunk (const float* const* inputs, float* const* outputs, int nCh, int nSamples) noexcept
{
    blockGainStep = 0.0f;
    decide();
    updateWetTail (nSamples);
    const int runs = running.load (std::memory_order_acquire);
    const bool alignDry = dryPos >= 0;
    const bool deckMix = fading;
    const bool rawEndpointOnly = nSamples == 1 && dryPos == wetDryLen + dryBridgeLen;
    rememberDry (inputs, nCh, nSamples, alignDry);
    if (! fading)
    {
        path[runs].processPath (inputs, outputs, nCh, nSamples, ! alignDry);
        if (! alignDry) return { ! path[runs].isPassthrough(), pending };
    }
    else
    {
        // The incoming path first: the host can share its input and output buffers.
        float* incoming[2] = { incomingL.data(), incomingR.data() };
        path[1 - runs].processPath (inputs, incoming, nCh, nSamples, false);
        path[runs].processPath (inputs, outputs, nCh, nSamples, false);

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
        if (fadePos >= fadeLen) fading = false;
    }
    if (alignDry) mixPassthrough (outputs, nCh, nSamples);
    path[runs].meterOutputBlock (outputs, nCh, nSamples);
    if (deckMix)
    {
        path[1 - runs].copyOutputMeterStateFrom (path[runs]);
        if (! fading) running.store (1 - runs, std::memory_order_release);
    }
    return { ! rawEndpointOnly, true };
}

int TapeMachineSwitcher::processBlock (const float* const* inputs, float* const* outputs, int nCh, int nSamples) noexcept
{
    if (nSamples <= 0) return latencySamples();
    nCh = clampI (nCh, 1, 2);
    RenderState state {};
    if (nSamples <= maxBlock)
        state = processChunk (inputs, outputs, nCh, nSamples);
    else
    {
        // A block larger than the one prepared for: in pieces of the prepared size.
        for (int done = 0; done < nSamples; )
        {
            const int n = std::min (nSamples - done, maxBlock);
            const float* in[2] = { inputs[0] + done, nCh > 1 ? inputs[1] + done : inputs[0] + done };
            float* out[2] = { outputs[0] + done, nCh > 1 ? outputs[1] + done : outputs[0] + done };
            const RenderState chunk = processChunk (in, out, nCh, n);
            state.held = state.held || chunk.held || (done != 0 && state.delayed != chunk.delayed);
            state.delayed = state.delayed || chunk.delayed;
            done += n;
        }
    }
    const int report = state.held ? (state.delayed ? kKeptProcessing : kKeptThrough) : kFollows;
    keptPassthrough.store (report, std::memory_order_release);
    return state.delayed ? pathLatency.load (std::memory_order_relaxed) : 0;
}
} // namespace duskaudio
