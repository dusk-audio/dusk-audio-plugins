// What the JUCE Multi-Comp takes from the host's buffer (#426).
//
// 1. A bad input sample costs the processor that sample and nothing else. The subject
//    gets NaN, +-Inf and samples at or above the 1024 input ceiling; the control gets
//    silence in their place. Every output sample must match the control bit for bit
//    (so none may be non-finite), and the host's input-only sidechain channels must
//    come back untouched.
// 2. The key reaches the detectors. A mono track keyed in stereo filters both key channels
//    and follows the larger level, as the stereo link would (Multiband: the larger band);
//    its Listen plays (L + R) / 2. A stereo track keyed in mono keys both channels.
// 3. A legal sample, however loud, never makes the output non-finite.
#include <JuceHeader.h>
#include "../UniversalCompressor.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <limits>
#include <utility>
#include <vector>

namespace
{
enum class SignalPath { Wet, Minimal, Bypass, SidechainListen };
constexpr int blockSize = 128;
constexpr int numBlocks = 32;
constexpr int faultBlock = 12;

struct Case
{
    const char* name;
    CompressorMode mode;
    int mainChannels, sideChannels;   // a connected sidechain keys the compressor
    int oversampling;                 // parameter index: 0 = 1x, 1 = 2x, 2 = 4x
    SignalPath path;
    double keyLevel = 0.25;           // peak of the key's tone; 0.8 keys the FET 8 dB over its threshold
};

bool prepare(UniversalCompressor& plugin, int mainChannels, int sideChannels, CompressorMode mode,
             int oversampling, bool listen)
{
    auto layout = plugin.getBusesLayout();
    layout.inputBuses.set(0, juce::AudioChannelSet::canonicalChannelSet(mainChannels));
    layout.outputBuses.set(0, layout.inputBuses[0]);
    layout.inputBuses.set(1, juce::AudioChannelSet::canonicalChannelSet(sideChannels));
    if (!plugin.setBusesLayout(layout))
        return false;
    auto& params = plugin.getParameters();
    *params.getRawParameterValue("mode") = static_cast<float>(mode);
    *params.getRawParameterValue("oversampling") = static_cast<float>(oversampling);
    *params.getRawParameterValue("sidechain_enable") = sideChannels > 0 ? 1.0f : 0.0f;
    *params.getRawParameterValue("global_sidechain_listen") = listen ? 1.0f : 0.0f;
    *params.getRawParameterValue("noise_enable") = 0.0f;
    plugin.setRateAndBufferSizeDetails(48000.0, blockSize);
    plugin.prepareToPlay(48000.0, blockSize);
    return true;
}

template <typename Sample>
bool check(const Case& c)
{
    UniversalCompressor control, subject;
    for (auto* plugin : { &control, &subject })
    {
        plugin->setMinimalProcessing(c.path == SignalPath::Minimal);
        if (!prepare(*plugin, c.mainChannels, c.sideChannels, c.mode, c.oversampling,
                     c.path == SignalPath::SidechainListen))
        {
            std::printf("%s: layout refused\n", c.name);
            return false;
        }
    }

    const int channels = c.mainChannels + c.sideChannels;
    juce::AudioBuffer<Sample> expected(channels, blockSize), actual(channels, blockSize), original;
    juce::MidiBuffer midi;
    int mismatches = 0, nonFinite = 0, changedSidechainBlocks = 0;
    double tailPeak = 0.0;
    for (int block = 0; block < numBlocks; ++block)
    {
        for (int ch = 0; ch < channels; ++ch)
        {
            const double level = ch < c.mainChannels ? 0.25 : c.keyLevel;
            for (int i = 0; i < blockSize; ++i)
                expected.setSample(ch, i, static_cast<Sample>(level * std::sin(0.04 * (block * blockSize + i) + ch)));
        }
        actual.makeCopyOf(expected);
        if (c.path == SignalPath::Bypass)
        {
            for (auto* plugin : { &control, &subject })
                *plugin->getParameters().getRawParameterValue("bypass") = block < 16 ? 1.0f : 0.0f;
        }
        if (block == faultBlock)
        {
            // The last channel: the right main channel, or the key's last channel.
            const Sample inf = std::numeric_limits<Sample>::infinity();
            const Sample faults[] = { std::numeric_limits<Sample>::quiet_NaN(), inf, -inf,
                                      Sample(1e30), Sample(-1024), Sample(1024) };
            for (int i = 0; i < static_cast<int>(std::size(faults)); ++i)
            {
                expected.setSample(channels - 1, 27 + i, Sample(0));
                actual.setSample(channels - 1, 27 + i, faults[i]);
            }
        }
        // JUCE's input-only channels belong to the host, including their NaN payloads.
        original.makeCopyOf(actual);
        control.processBlock(expected, midi);
        subject.processBlock(actual, midi);
        for (int ch = c.mainChannels; ch < channels; ++ch)
            if (std::memcmp(original.getReadPointer(ch), actual.getReadPointer(ch), blockSize * sizeof(Sample)) != 0)
                ++changedSidechainBlocks;
        for (int ch = 0; ch < c.mainChannels; ++ch)
            for (int i = 0; i < blockSize; ++i)
            {
                // Both outputs must carry a mono key in listen mode.
                const int referenceChannel = c.path == SignalPath::SidechainListen && c.sideChannels == 1 ? 0 : ch;
                const auto ref = expected.getSample(referenceChannel, i);
                const auto out = actual.getSample(ch, i);
                if (!std::isfinite(out))
                    ++nonFinite;
                if (!std::isfinite(ref) || std::memcmp(&ref, &out, sizeof(ref)) != 0)
                    ++mismatches;
                if (block == numBlocks - 1)
                    tailPeak = std::max(tailPeak, std::abs(static_cast<double>(ref)));
            }
    }
    std::printf("%-34s %5d mismatches, %5d non-finite, %2d changed sidechain blocks, control tail peak %.6f\n",
                c.name, mismatches, nonFinite, changedSidechainBlocks, tailPeak);
    return mismatches == 0 && nonFinite == 0 && changedSidechainBlocks == 0 && tailPeak > 0.01;
}

bool checkHostBypass()
{
    UniversalCompressor plugin;
    plugin.setRateAndBufferSizeDetails(48000.0, blockSize);
    plugin.prepareToPlay(48000.0, blockSize);
    // Include headroom up to the last float below the ceiling on either side.
    const float edge = std::nextafter(1024.0f, 0.0f);
    const float inf = std::numeric_limits<float>::infinity();
    const float input[] = { -edge, -1024.0f, -4.0f, -inf, 0.25f, inf, 4.0f,
                            std::numeric_limits<float>::quiet_NaN(), edge, 1024.0f };
    const float expected[] = { -edge, 0.0f, -4.0f, 0.0f, 0.25f, 0.0f, 4.0f, 0.0f, edge, 0.0f };
    juce::AudioBuffer<float> buffer(1, static_cast<int>(std::size(input)));
    buffer.copyFrom(0, 0, input, buffer.getNumSamples());
    juce::MidiBuffer midi;
    plugin.processBlockBypassed(buffer, midi);
    const bool ok = std::memcmp(buffer.getReadPointer(0), expected, sizeof(expected)) == 0;
    std::printf("host bypass samples at the input ceiling: %s\n", ok ? "PASS" : "FAIL");
    return ok;
}

// One mode (FET unless set) keyed by an external key. The programme is the same on every
// main channel. The key is a 110 Hz, a 400 Hz (the programme's Multiband band) and a 3 kHz
// tone, over the threshold at its peaks. Its left channel is scaled by keyLeft, its right
// by keyRight and lagged by rightLag samples, and a mono key carries the left. With
// foldedKey a mono key carries max(|left|, |right|) of that stereo key instead. Returns
// each main channel's output.
struct KeyedRender
{
    CompressorMode mode = CompressorMode::FET;
    int oversampling = 0;              // parameter index: 0 = 1x, 1 = 2x, 2 = 4x
    bool internalOversampling = true;  // false: the native-rate detector loops
    int mainChannels = 1, sideChannels = 2;
    float keyLeft = 1.0f, keyRight = 0.0f;
    int rightLag = 0;
    bool foldedKey = false;
    int linkMode = 0;              // 0 Stereo (100 % by default), 1 Mid-Side, 2 Dual Mono
    float programmeRight = 1.0f;   // the right channel's programme: 1 mid only, -1 side only
    float sidechainHpHz = 0.0f;    // 0 = off
    bool listen = false;
};

std::vector<std::vector<float>> renderKeyed(const KeyedRender& r)
{
    UniversalCompressor plugin;
    if (!prepare(plugin, r.mainChannels, r.sideChannels, r.mode, r.oversampling, r.listen))
        return {};
    plugin.setInternalOversamplingEnabled(r.internalOversampling);
    auto& params = plugin.getParameters();
    *params.getRawParameterValue("stereo_link_mode") = static_cast<float>(r.linkMode);
    *params.getRawParameterValue("sidechain_hp") = r.sidechainHpHz;
    const auto key = [](double n)
    {
        const double w = 2.0 * juce::MathConstants<double>::pi / 48000.0;
        return 0.5 * std::sin(w * 110.0 * n) + 0.4 * std::sin(w * 400.0 * n) + 0.3 * std::sin(w * 3000.0 * n);
    };
    const int channels = r.mainChannels + r.sideChannels;
    juce::AudioBuffer<float> buffer(channels, blockSize);
    juce::MidiBuffer midi;
    std::vector<std::vector<float>> out(static_cast<size_t>(r.mainChannels));
    for (int block = 0; block < 64; ++block)
    {
        for (int i = 0; i < blockSize; ++i)
        {
            const double n = block * blockSize + i;
            for (int ch = 0; ch < r.mainChannels; ++ch)
                buffer.setSample(ch, i, static_cast<float>((ch == 0 ? 1.0 : r.programmeRight) * 0.25 * std::sin(0.04 * n)));
            const float left = static_cast<float>(r.keyLeft * key(n));
            const float right = static_cast<float>(r.keyRight * key(n - r.rightLag));
            if (r.foldedKey)
                buffer.setSample(r.mainChannels, i, std::max(std::abs(left), std::abs(right)));
            else
                for (int ch = 0; ch < r.sideChannels; ++ch)
                    buffer.setSample(r.mainChannels + ch, i, ch == 0 ? left : right);
        }
        plugin.processBlock(buffer, midi);
        for (int ch = 0; ch < r.mainChannels; ++ch)
        {
            auto& o = out[static_cast<size_t>(ch)];
            o.insert(o.end(), buffer.getReadPointer(ch), buffer.getReadPointer(ch) + blockSize);
        }
    }
    return out;
}

bool sameBits(const std::vector<float>& a, const std::vector<float>& b)
{
    return !a.empty() && a.size() == b.size() && std::memcmp(a.data(), b.data(), a.size() * sizeof(float)) == 0;
}

bool sameBits(const std::vector<std::vector<float>>& a, const std::vector<std::vector<float>>& b)
{
    if (a.empty() || a.size() != b.size())
        return false;
    for (size_t ch = 0; ch < a.size(); ++ch)
        if (!sameBits(a[ch], b[ch]))
            return false;
    return true;
}

// Level of the second half (after the attack) in dB.
double tailDb(const std::vector<float>& x)
{
    const size_t start = x.size() / 2;
    const size_t count = x.size() - start;
    double sum = 0.0;
    for (size_t i = start; i < x.size(); ++i)
        sum += static_cast<double>(x[i]) * x[i];
    return count > 0 ? 10.0 * std::log10(sum / static_cast<double>(count) + 1e-30) : -300.0;
}

// A routing check passes when its two renders match bit for bit and the key really keys:
// at least 3 dB off the unkeyed render, so a key that reached nothing cannot pass.
bool report(const char* what, bool same, double reductionDb)
{
    const bool ok = same && reductionDb >= 3.0;
    std::printf("%-66s %s, key takes %.2f dB: %s\n", what, same ? "matches" : "DIFFERS", reductionDb, ok ? "PASS" : "FAIL");
    return ok;
}

double reduction(const KeyedRender& keyed, int channel)
{
    KeyedRender unkeyed = keyed;
    unkeyed.keyLeft = unkeyed.keyRight = 0.0f;
    const auto a = renderKeyed(unkeyed), b = renderKeyed(keyed);
    if (a.size() <= static_cast<size_t>(channel) || b.size() <= static_cast<size_t>(channel))
        return 0.0;
    return tailDb(a[static_cast<size_t>(channel)]) - tailDb(b[static_cast<size_t>(channel)]);
}

bool checkMonoTrackStereoKey()
{
    bool ok = true;
    const KeyedRender leftOnly;                          // mono track, stereo key, left side only
    KeyedRender monoKey = leftOnly;
    monoKey.sideChannels = 1;
    KeyedRender rightOnly = leftOnly;
    rightOnly.keyLeft = 0.0f;
    rightOnly.keyRight = 1.0f;
    ok &= report("mono track, stereo key on the left only = that key on a mono bus",
                 sameBits(renderKeyed(leftOnly), renderKeyed(monoKey)), reduction(leftOnly, 0));
    ok &= report("mono track, stereo key on the right only = that key on a mono bus",
                 sameBits(renderKeyed(rightOnly), renderKeyed(monoKey)), reduction(rightOnly, 0));

    // Both sides, the right lagging: the one detector follows max(|L|, |R|) of the filtered
    // key. With the filters transparent that is max(|L|, |R|) sent as a mono key; with the
    // high-pass in, it is what the stereo link gives a stereo track's left channel.
    KeyedRender both = leftOnly;
    both.keyRight = 1.0f;
    both.rightLag = 7;
    KeyedRender folded = both;
    folded.sideChannels = 1;
    folded.foldedKey = true;
    ok &= report("mono track, key on both sides = max(|L|, |R|) on a mono bus",
                 sameBits(renderKeyed(both), renderKeyed(folded)), reduction(both, 0));
    KeyedRender bothHp = both;
    bothHp.sidechainHpHz = 150.0f;
    KeyedRender stereoHp = bothHp;
    stereoHp.mainChannels = 2;
    const auto monoOut = renderKeyed(bothHp), stereoOut = renderKeyed(stereoHp);
    ok &= report("mono track, both sides, HP 150 Hz = linked stereo track's left",
                 monoOut.size() == 1 && stereoOut.size() == 2 && sameBits(monoOut[0], stereoOut[0]),
                 reduction(bothHp, 0));
    // The same through the oversampled detector feed, and through the native-rate loops.
    for (const bool internalOversampling : { true, false })
    {
        KeyedRender m = bothHp;
        m.oversampling = 1;
        m.internalOversampling = internalOversampling;
        KeyedRender st = m;
        st.mainChannels = 2;
        const auto a = renderKeyed(m), b = renderKeyed(st);
        ok &= report(internalOversampling ? "  ... at 2x" : "  ... with internal oversampling off",
                     a.size() == 1 && b.size() == 2 && sameBits(a[0], b[0]), reduction(m, 0));
    }

    // Multiband splits both key channels into bands and follows the larger band: a key on
    // either side alone keys it at full level, as the same key on a mono bus does.
    KeyedRender mbLeft = leftOnly;
    mbLeft.mode = CompressorMode::Multiband;
    KeyedRender mbRight = rightOnly;
    mbRight.mode = CompressorMode::Multiband;
    KeyedRender mbMonoKey = monoKey;
    mbMonoKey.mode = CompressorMode::Multiband;
    ok &= report("Multiband, mono track, stereo key on the left only = mono bus",
                 sameBits(renderKeyed(mbLeft), renderKeyed(mbMonoKey)), reduction(mbLeft, 0));
    ok &= report("Multiband, mono track, stereo key on the right only = mono bus",
                 sameBits(renderKeyed(mbRight), renderKeyed(mbMonoKey)), reduction(mbRight, 0));

    // Listen plays (L + R) / 2 of the separately filtered key, not a switched composite.
    KeyedRender listenMono = bothHp;
    listenMono.listen = true;
    KeyedRender listenStereo = listenMono;
    listenStereo.mainChannels = 2;
    const auto lm = renderKeyed(listenMono), ls = renderKeyed(listenStereo);
    bool same = lm.size() == 1 && ls.size() == 2 && lm[0].size() == ls[0].size() && ls[0].size() == ls[1].size();
    float peak = 0.0f;
    for (size_t i = 0; same && i < lm[0].size(); ++i)
    {
        const float mix = 0.5f * (ls[0][i] + ls[1][i]);
        same = std::memcmp(&mix, &lm[0][i], sizeof(float)) == 0;
        peak = std::max(peak, std::abs(lm[0][i]));
    }
    const bool listenOk = same && peak > 0.1f;
    std::printf("%-66s %s, peak %.3f: %s\n", "mono track listening to a stereo key, HP 150 Hz = (L + R) / 2",
                same ? "matches" : "DIFFERS", peak, listenOk ? "PASS" : "FAIL");
    ok &= listenOk;
    return ok;
}

bool checkStereoTrackMonoKey()
{
    // Dual Mono, so each detector reads only its own key channel: the right one must get
    // the key too, as a stereo key carrying it on both sides gives it.
    KeyedRender monoKey;
    monoKey.mainChannels = 2;
    monoKey.sideChannels = 1;
    monoKey.linkMode = 2;
    KeyedRender dualKey = monoKey;
    dualKey.sideChannels = 2;
    dualKey.keyRight = 1.0f;
    return report("stereo track, mono key (Dual Mono) = that key on both sides",
                  sameBits(renderKeyed(monoKey), renderKeyed(dualKey)), reduction(dualKey, 1));
}
}

// Mid-Side keys Multiband with the key's own mid and side, as it does the other modes: a mono
// key has no side, and a key that is all side (L = -R) has no mid. Each must render bit for
// bit as the same key silent, and the key must take 3 dB or more off where it has something
// to key.
bool checkMultibandMidSideKey()
{
    bool ok = true;
    KeyedRender monoKey;                 // Multiband, stereo track, mono key, Mid-Side
    monoKey.mode = CompressorMode::Multiband;
    monoKey.mainChannels = 2;
    monoKey.sideChannels = 1;
    monoKey.linkMode = 1;
    KeyedRender sideProgramme = monoKey;
    sideProgramme.programmeRight = -1.0f;
    KeyedRender sideProgrammeSilent = sideProgramme;
    sideProgrammeSilent.keyLeft = 0.0f;
    ok &= report("Multiband Mid-Side, mono key on side-only programme = no key",
                 sameBits(renderKeyed(sideProgramme), renderKeyed(sideProgrammeSilent)), reduction(monoKey, 0));

    KeyedRender sideKey = monoKey;       // a stereo key that is all side, on mid-only programme
    sideKey.sideChannels = 2;
    sideKey.keyRight = -1.0f;
    KeyedRender sideKeySilent = sideKey;
    sideKeySilent.keyLeft = sideKeySilent.keyRight = 0.0f;
    KeyedRender midKey = sideKey;
    midKey.keyRight = 1.0f;
    ok &= report("Multiband Mid-Side, all-side key on mid-only programme = no key",
                 sameBits(renderKeyed(sideKey), renderKeyed(sideKeySilent)), reduction(midKey, 0));

    // The key is encoded at the programme's scale, mid and side alike: mid-only programme keyed in
    // mono, and side-only programme keyed by an all-side key, render in Mid-Side exactly as in Dual
    // Mono, where nothing is encoded at all.
    KeyedRender dualMono = monoKey;
    dualMono.linkMode = 2;
    ok &= report("Multiband Mid-Side, mono key on mid-only programme = Dual Mono",
                 sameBits(renderKeyed(monoKey), renderKeyed(dualMono)), reduction(monoKey, 0));
    KeyedRender sideOnSide = sideKey;
    sideOnSide.programmeRight = -1.0f;
    KeyedRender sideOnSideDual = sideOnSide;
    sideOnSideDual.linkMode = 2;
    ok &= report("Multiband Mid-Side, all-side key on side-only programme = Dual Mono",
                 sameBits(renderKeyed(sideOnSide), renderKeyed(sideOnSideDual)), reduction(sideOnSide, 0));
    return ok;
}

// Loud legal input, up to just under the ceiling, in every mode: at the default settings and at
// full drive (every gain at its maximum) with FET's All ratio at its slowest attack, at 1x and 2x, on a
// mono and a stereo track, as one sample or a 10-block burst. FET, Bus and Studio FET used to
// overflow float in their output transformers from 112, 400 and 256 and leave the channel NaN;
// every output sample must stay finite.
bool checkLegalOverload()
{
    const std::pair<const char*, float> fullDrive[] = {
        { "fet_input", 40.0f }, { "fet_output", 20.0f }, { "opto_gain", 100.0f }, { "opto_peak_reduction", 100.0f },
        { "vca_output", 20.0f }, { "bus_makeup", 20.0f }, { "studio_vca_output", 20.0f },
        { "digital_output", 24.0f }, { "mb_output", 24.0f }, { "fet_ratio", 4.0f }, { "fet_attack", 80.0f } };
    const char* modeNames[] = { "Opto", "FET", "VCA", "Bus", "Studio FET", "Studio VCA", "Digital", "Multiband" };

    // Non-finite output samples in one render, or -1 if the layout was refused.
    const auto nonFiniteSamples = [&](int mode, bool drive, int oversampling, int channels, bool burst, float level)
    {
        UniversalCompressor plugin;
        if (!prepare(plugin, channels, 0, static_cast<CompressorMode>(mode), oversampling, false))
            return -1;
        if (drive)
            for (const auto& [id, value] : fullDrive)
                *plugin.getParameters().getRawParameterValue(id) = value;
        juce::AudioBuffer<float> buffer(channels, blockSize);
        juce::MidiBuffer midi;
        int nonFinite = 0;
        for (int block = 0; block < 40; ++block)
        {
            for (int ch = 0; ch < channels; ++ch)
                for (int i = 0; i < blockSize; ++i)
                {
                    const double tone = std::sin(0.04 * (block * blockSize + i) + ch);
                    const bool loud = burst && block >= faultBlock && block < faultBlock + 10;
                    buffer.setSample(ch, i, static_cast<float>((loud ? level : 0.25) * tone));
                }
            if (!burst && block == faultBlock)
                buffer.setSample(0, 5, level);
            plugin.processBlock(buffer, midi);
            for (int ch = 0; ch < channels; ++ch)
                for (int i = 0; i < blockSize; ++i)
                    if (!std::isfinite(buffer.getSample(ch, i)))
                        ++nonFinite;
        }
        return nonFinite;
    };

    bool ok = true;
    for (int mode = 0; mode < 8; ++mode)
    {
        int renders = 0, failing = 0;
        for (const bool drive : { false, true })
            for (const int oversampling : { 0, 1 })
                for (const int channels : { 1, 2 })
                    for (const bool burst : { false, true })
                        for (const float level : { 128.0f, 512.0f, 1023.9f })
                        {
                            const int nonFinite = nonFiniteSamples(mode, drive, oversampling, channels, burst, level);
                            ++renders;
                            if (nonFinite != 0)
                            {
                                ++failing;
                                std::printf("  %s, %s, %s, %s, %s at %.1f: %d non-finite output samples\n",
                                            modeNames[mode], drive ? "full drive" : "default",
                                            oversampling == 0 ? "1x" : "2x", channels == 1 ? "mono" : "stereo",
                                            burst ? "burst" : "spike", level, nonFinite);
                            }
                        }
        std::printf("legal overload, %-10s %2d of %2d renders finite: %s\n", modeNames[mode], renders - failing, renders,
                    failing == 0 ? "PASS" : "FAIL");
        ok &= failing == 0;
    }
    return ok;
}

int main()
{
    juce::ScopedJuceInitialiser_GUI init;
    using M = CompressorMode;
    using P = SignalPath;
    bool ok = true;

    // Every mode keeps its own filter and envelope state.
    const Case everyMode[] = {
        { "Opto stereo 1x", M::Opto, 2, 0, 0, P::Wet },
        { "FET stereo 1x", M::FET, 2, 0, 0, P::Wet },
        { "VCA stereo 1x", M::VCA, 2, 0, 0, P::Wet },
        { "Bus stereo 1x", M::Bus, 2, 0, 0, P::Wet },
        { "Studio FET stereo 1x", M::StudioFET, 2, 0, 0, P::Wet },
        { "Studio VCA stereo 1x", M::StudioVCA, 2, 0, 0, P::Wet },
        { "Digital stereo 1x", M::Digital, 2, 0, 0, P::Wet },
        { "Multiband stereo 1x", M::Multiband, 2, 0, 0, P::Wet },
    };
    for (const auto& c : everyMode)
        ok &= check<float>(c);

    // FET, the mode #426 crashed in, through every other path.
    ok &= check<float>({ "FET mono 4x", M::FET, 1, 0, 2, P::Wet });
    ok &= check<double>({ "FET double 2x", M::FET, 2, 0, 1, P::Wet });
    ok &= check<float>({ "FET minimal", M::FET, 2, 0, 0, P::Minimal });
    ok &= check<float>({ "bypass to FET", M::FET, 2, 0, 2, P::Bypass });
    // Faults on the key: listened to, and keying the compressor. A keying key must be
    // over the threshold: an unguarded Inf turns the FET's keyed reduction off for good,
    // which only shows while the key is reducing gain.
    ok &= check<float>({ "stereo key, listen", M::FET, 2, 2, 0, P::SidechainListen });
    ok &= check<float>({ "stereo key, keyed", M::FET, 2, 2, 0, P::Wet, 0.8 });
    ok &= check<float>({ "mono track, stereo key, keyed", M::FET, 1, 2, 0, P::Wet, 0.8 });
    ok &= check<float>({ "mono key, listen", M::FET, 2, 1, 0, P::SidechainListen });
    ok &= check<double>({ "mono key, listen, double 2x", M::FET, 2, 1, 1, P::SidechainListen });
    ok &= check<float>({ "mono key, keyed", M::FET, 2, 1, 0, P::Wet, 0.8 });
    ok &= checkHostBypass();
    ok &= checkMonoTrackStereoKey();
    ok &= checkStereoTrackMonoKey();
    ok &= checkMultibandMidSideKey();
    ok &= checkLegalOverload();
    return ok ? 0 : 1;
}
