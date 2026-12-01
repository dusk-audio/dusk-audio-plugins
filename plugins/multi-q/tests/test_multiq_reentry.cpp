// Copyright (C) 2026 Dusk Audio — GNU GPL v3.0 or later (see repository LICENSE).
//
// Every character keeps audio in flight: filter state, oversamplers, delay lines (the
// Tube networks and amplifiers, the British core, the Digital bands and their saturation
// oversamplers, the Match convolution). While a character is not processed, that state
// sits frozen. It must start from silence when the character is selected again, and when
// processing resumes after an interruption (the shell's hard bypass, which calls
// interrupted()); after an interruption the limiter's lookahead too. Otherwise it plays
// what it held when it stopped: peaks of 0.4 to 2.4 on silence before this check.
// Match turns every band off, so the bands freeze there too: Digital after Match.
//
// For each case a loud low tone runs through the character, then either another
// character runs on silence and this one is selected again, or the DSP is interrupted;
// then silence follows, and from its first sample the output must be silent (under 1e-7:
// a band with Tape saturation idles at 2e-8 on silence from a fresh start, its own bias).
// At 44.1, 48 and 96 kHz.
#include "../core/MultiQDSP.hpp"

#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <memory>
#include <string>
#include <vector>

namespace
{
using duskaudio::EQType;
using duskaudio::MultiQDSP;
using duskaudio::MultiQMatch;
int checks = 0, failures = 0;

// A Match state with an active correction: an impulse of `gain`, `delay` taps into the FIR.
// The serialised layout of MultiQMatch (see test_multiq_match_ir.cpp).
std::string matchState(float gain, int delay)
{
    std::vector<uint8_t> bytes;
    auto put = [&](auto value) {
        const auto* first = reinterpret_cast<const uint8_t*>(&value);
        bytes.insert(bytes.end(), first, first + sizeof(value));
    };
    for (char c : std::string("MQM1")) put(c);
    for (int32_t value : { 0, 0, 0, 0, 1 }) put(value);
    for (int i = 0; i < 2 * MultiQMatch::NUM_BINS; ++i) put(0.0);
    for (int i = 0; i < MultiQMatch::NUM_BINS; ++i) put(0.0f);
    for (int i = 0; i < MultiQMatch::FIR_LENGTH; ++i) put(i == delay ? gain : 0.0f);
    constexpr const char* alphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string text;
    for (size_t i = 0; i < bytes.size(); i += 3)
    {
        const uint32_t word = (uint32_t { bytes[i] } << 16)
            | (i + 1 < bytes.size() ? uint32_t { bytes[i + 1] } << 8 : 0u)
            | (i + 2 < bytes.size() ? bytes[i + 2] : 0u);
        text += alphabet[(word >> 18) & 63]; text += alphabet[(word >> 12) & 63];
        text += i + 1 < bytes.size() ? alphabet[(word >> 6) & 63] : '=';
        text += i + 2 < bytes.size() ? alphabet[word & 63] : '=';
    }
    return text;
}

struct Case
{
    const char* name;
    EQType character;
    EQType other;          // run on silence in between, for the re-selection case
    int oversampling;
    bool limiter;
};

void setUp(MultiQDSP& dsp, MultiQDSP::Params& p, const Case& c)
{
    p.oversampling = c.oversampling;
    p.limiterEnabled = c.limiter;
    // Tube: a low boost and a sharp high boost (long-ringing networks).
    p.tube.lfBoostGain = 8.0f; p.tube.hfBoostGain = 6.0f; p.tube.hfBoostBandwidth = 0.0f; p.tube.midLowPeak = 5.0f;
    // British: a big low shelf into the console saturation.
    p.british.lfGain = 12.0f; p.british.lfFreq = 60.0f; p.british.saturation = 50.0f;
    // Digital: a resonant low bell, saturated (oversampled from 2x).
    p.bandGain[2] = 12.0f; p.bandFreq[2] = 60.0f; p.bandQ[2] = 8.0f; p.bandSatType[2] = 1;
    if (c.character == EQType::Match)
        dsp.matchProcessor().deserialize(matchState(0.8f, 300));
}

double peakOnSilence(double sr, const Case& c, bool byInterruption)
{
    constexpr int block = 256;
    auto dsp = std::make_unique<MultiQDSP>();
    dsp->prepare(sr, block);
    MultiQDSP::Params p;
    setUp(*dsp, p, c);
    p.eqType = (int) c.character;

    std::vector<float> inL(block), inR(block), outL(block), outR(block);
    const float* in[] = { inL.data(), inR.data() };
    float* out[] = { outL.data(), outR.data() };
    long n = 0;
    auto run = [&](int blocks, bool tone)
    {
        double peak = 0.0;
        for (int b = 0; b < blocks; ++b)
        {
            for (int i = 0; i < block; ++i, ++n)
                inL[(size_t) i] = inR[(size_t) i] =
                    tone ? 0.5f * (float) std::sin(2.0 * 3.141592653589793 * 60.0 * (double) n / sr) : 0.0f;
            dsp->process(in, out, 2, block, p);
            for (int i = 0; i < block; ++i)
            {
                // A non-finite sample fails the case for good (std::max would drop it).
                const float l = outL[(size_t) i], r = outR[(size_t) i];
                peak = std::isfinite(l) && std::isfinite(r)
                     ? std::max(peak, (double) std::max(std::abs(l), std::abs(r)))
                     : std::numeric_limits<double>::infinity();
            }
        }
        return peak;
    };
    // A tone that did not engage the case, or went non-finite, fails it (-1), and so does
    // a non-finite render of the other character in between: a reset could hide either.
    const double loud = run((int) (0.3 * sr / block), true);
    if (! (std::isfinite(loud) && loud > 0.1))
        return -1.0;
    if (byInterruption)
        dsp->interrupted();                       // blocks not processed (bypass)
    else
    {
        p.eqType = (int) c.other;
        if (! std::isfinite(run((int) (0.1 * sr / block), false)))   // another character on silence
            return -1.0;
        p.eqType = (int) c.character;
    }
    return run((int) (0.1 * sr / block), false); // back, on silence
}
} // namespace

int main()
{
    const Case cases[] = {
        { "Tube, oversampling off", EQType::Tube, EQType::Digital, 0, false },
        { "Tube, 2x", EQType::Tube, EQType::Digital, 1, false },
        { "Tube, 4x", EQType::Tube, EQType::Digital, 2, false },
        { "British, 2x", EQType::British, EQType::Digital, 1, false },
        { "Digital, saturated band 2x", EQType::Digital, EQType::British, 1, false },
        { "Digital after Tube", EQType::Digital, EQType::Tube, 0, false },
        { "Digital after Match", EQType::Digital, EQType::Match, 1, false },
        { "Match, active correction", EQType::Match, EQType::Digital, 0, false },
        { "Digital with the limiter", EQType::Digital, EQType::British, 0, true },
    };
    for (bool byInterruption : { false, true })
        for (double sr : { 44100.0, 48000.0, 96000.0 })
            for (const Case& c : cases)
            {
                const double peak = peakOnSilence(sr, c, byInterruption);
                const char* how = byInterruption ? "after an interruption" : "selected again";
                std::printf("%-28s %-22s sr=%.0f  peak on silence %.3g\n", c.name, how, sr, peak);
                ++checks;
                if (! (peak >= 0.0 && peak < 1e-7))
                {
                    ++failures;
                    std::fprintf(stderr, "FAIL: %s played old audio %s (sr %.0f, peak %.3g)\n", c.name, how, sr, peak);
                }
            }
    std::printf("Multi-Q re-entry: %d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
