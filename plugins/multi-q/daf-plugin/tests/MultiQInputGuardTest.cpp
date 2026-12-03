// Copyright (C) 2026 Dusk Audio — GNU GPL v3.0 or later (see repository LICENSE).
// The input ceiling (shared-daf/dsp/DuskInputGuard.hpp) in Multi-Q 2.
//
// A sample that is not audio (non-finite, or at or above 2^10, +60.2 dBFS) is silence for
// that sample in every character and in the hard bypass, and leaves nothing behind. One
// finite sample near 1e38 at +12 dB input gain once left the Tube character silent for good:
// it overflowed the oversampler, and the amplifiers' clamps turned the NaN it left in the
// networks into a finite, silent output, so the path's own non-finite check never fired. The
// same burst left the British character 26.6 dB louder 1.5 s later.
//
// Runs the real plugin through DAF's PluginExporter and its host parameters.
#include "../MultiQPlugin.cpp"
#include "src/DafPluginInternal.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <memory>
#include <vector>

namespace
{
int checks = 0, failures = 0;
void check(bool ok, const char* what)
{
    ++checks;
    if (!ok)
    {
        ++failures;
        std::fprintf(stderr, "FAIL: %s\n", what);
    }
}

enum EqType { Digital = 0, Match = 1, British = 2, Tube = 3 };
const char* const kEqTypeNames[] = {"Digital", "Match", "British", "Tube"};

class Plugin
{
public:
    // `setup` sets host parameters before activation, as a host restoring a session does.
    template <typename Setup>
    Plugin(double sr, int block, Setup&& setup)
    {
        // As a DAF wrapper does before it creates the plugin.
        DAF_NAMESPACE::d_nextBufferSize = (uint32_t)block;
        DAF_NAMESPACE::d_nextSampleRate = sr;
        plugin = std::make_unique<DAF_NAMESPACE::PluginExporter>(nullptr, nullptr, nullptr, nullptr);
        setup(*plugin);
        plugin->setSampleRate(sr, true);
        plugin->setBufferSize((uint32_t)block, true);
        plugin->activate();
    }
    void run(const float* inL, const float* inR, float* outL, float* outR, int frames)
    {
        const float* in[] = {inL, inR};
        float* out[] = {outL, outR};
        plugin->run(in, out, (uint32_t)frames);
    }
    void set(uint32_t id, float value) { plugin->setParameterValue(id, value); }

private:
    std::unique_ptr<DAF_NAMESPACE::PluginExporter> plugin;
};

double rmsOver(const std::vector<float>& y, double sr, double fromSeconds, double toSeconds)
{
    const size_t from = (size_t)(fromSeconds * sr), to = (size_t)(toSeconds * sr);
    double sum = 0.0;
    for (size_t i = from; i < to; ++i) sum += (double)y[i] * (double)y[i];
    return std::sqrt(sum / (double)(to - from));
}

// A 1 kHz tone at -20 dBFS on both channels in 512-sample blocks, with `length` samples of
// `bad` at 1 s on both channels, and a valid sample just under the ceiling on each side of
// them. Every output sample must be finite, and 1.5 s after the burst each channel must play at
// its level from before it. The output must equal, bit for bit, that of a second instance fed
// the same input with only the rejected samples already silenced: a guard that silenced more
// (the whole block, or a neighbour under the ceiling) would show there. In place the host's
// buffers are both input and output; out of place the output goes to buffers of its own, and
// the input buffers must come back untouched.
void character(double sr, int eqType, float tubeInputDb, float bad, int length, bool inPlace = true)
{
    auto setup = [&](DAF_NAMESPACE::PluginExporter& p) {
        p.setParameterValue(kParamEqType, (float)eqType);
        p.setParameterValue(kParamTubeEqInputGain, tubeInputDb);
    };
    Plugin plugin(sr, 512, setup), reference(sr, 512, setup);
    const int total = (int)(3.0 * sr);
    std::vector<float> l((size_t)total), r((size_t)total);
    for (int i = 0; i < total; ++i)
        l[(size_t)i] = r[(size_t)i] = (float)(0.1 * std::sin(2.0 * 3.14159265358979323846 * 1000.0 * i / sr));
    const int at = (int)sr + 100;
    l[(size_t)(at - 1)] = r[(size_t)(at - 1)] = 1023.99f;                  // just under the ceiling
    l[(size_t)(at + length)] = r[(size_t)(at + length)] = -1023.99f;
    std::vector<float> refL(l), refR(r);
    for (int i = 0; i < length; ++i)
    {
        l[(size_t)(at + i)] = r[(size_t)(at + i)] = bad;
        refL[(size_t)(at + i)] = refR[(size_t)(at + i)] = 0.0f;              // the burst already silenced
    }
    const std::vector<float> inL(l), inR(r);
    std::vector<float> outL(inPlace ? 0 : (size_t)total), outR(inPlace ? 0 : (size_t)total);
    for (int pos = 0; pos < total; pos += 512)
    {
        const int n = std::min(512, total - pos);
        float* const toL = inPlace ? &l[(size_t)pos] : &outL[(size_t)pos];
        float* const toR = inPlace ? &r[(size_t)pos] : &outR[(size_t)pos];
        plugin.run(&l[(size_t)pos], &r[(size_t)pos], toL, toR, n);
        reference.run(&refL[(size_t)pos], &refR[(size_t)pos], &refL[(size_t)pos], &refR[(size_t)pos], n);
    }
    const std::vector<float>& yL = inPlace ? l : outL;
    const std::vector<float>& yR = inPlace ? r : outR;
    check(std::memcmp(yL.data(), refL.data(), sizeof(float) * (size_t)total) == 0
              && std::memcmp(yR.data(), refR.data(), sizeof(float) * (size_t)total) == 0,
          "only the rejected samples are silenced: the output is the reference's, bit for bit");
    // The samples just under the ceiling are audio and reach the output, ten times the tone's
    // peak and more. The reference runs the same guard, so a lower threshold would silence them
    // in both and pass the comparison above; it fails here.
    float peakNear = 0.0f;
    for (int i = at - 1; i < std::min(total, at + 4096); ++i)
        peakNear = std::max(peakNear, std::max(std::abs(yL[(size_t)i]), std::abs(yR[(size_t)i])));
    check(peakNear > 1.0f, "the samples just under the ceiling play");
    bool finite = true;
    for (int i = 0; i < total; ++i) finite = finite && std::isfinite(yL[(size_t)i]) && std::isfinite(yR[(size_t)i]);
    const double changeL = 20.0 * std::log10(rmsOver(yL, sr, 2.5, 3.0) / rmsOver(yL, sr, 0.5, 1.0));
    const double changeR = 20.0 * std::log10(rmsOver(yR, sr, 2.5, 3.0) / rmsOver(yR, sr, 0.5, 1.0));
    const bool recovered = std::abs(changeL) <= 0.1 && std::abs(changeR) <= 0.1;
    std::printf("  %-7s %6.0f Hz, input %+3.0f dB, %-6g x%-2d, %s: level 1.5 s after %+7.2f / %+7.2f dB, output finite %d\n",
                kEqTypeNames[eqType], sr, (double)tubeInputDb, (double)bad, length, inPlace ? "in place    " : "out of place",
                changeL, changeR, (int)finite);
    check(finite, "every output sample is finite");
    check(recovered, "the character plays at its level again after the burst and the samples just under the ceiling");
    // Byte compares: a NaN in the input never equals itself.
    if (!inPlace)
        check(std::memcmp(l.data(), inL.data(), sizeof(float) * (size_t)total) == 0
                  && std::memcmp(r.data(), inR.data(), sizeof(float) * (size_t)total) == 0,
              "the host's input buffers are left alone");
}

// A value outside a parameter's range plays as the range's end. A host need not keep values in
// range (an LV2 host's control ports, for one): one 512-sample block of a Tube input gain of
// 800 dB overflowed the Tube path and left it silent for good. The tone at -20 dBFS, the gain
// out of range for one block at 1 s, then back at 0 dB: 1.5 s later the character plays at its
// level from before, and every output sample is finite.
void outOfRange(double sr, uint32_t id, float value)
{
    Plugin plugin(sr, 512, [](DAF_NAMESPACE::PluginExporter& p) { p.setParameterValue(kParamEqType, (float)Tube); });
    const float normal = kMqParams[id].def;
    const int total = (int)(3.0 * sr);
    std::vector<float> l((size_t)total), r((size_t)total);
    for (int i = 0; i < total; ++i)
        l[(size_t)i] = r[(size_t)i] = (float)(0.1 * std::sin(2.0 * 3.14159265358979323846 * 1000.0 * i / sr));
    const int at = (int)sr;
    for (int pos = 0; pos < total; pos += 512)
    {
        plugin.set(id, pos >= at && pos < at + 512 ? value : normal);
        const int n = std::min(512, total - pos);
        plugin.run(&l[(size_t)pos], &r[(size_t)pos], &l[(size_t)pos], &r[(size_t)pos], n);
    }
    bool finite = true;
    for (int i = 0; i < total; ++i) finite = finite && std::isfinite(l[(size_t)i]) && std::isfinite(r[(size_t)i]);
    const double changeL = 20.0 * std::log10(rmsOver(l, sr, 2.5, 3.0) / rmsOver(l, sr, 0.5, 1.0));
    const double changeR = 20.0 * std::log10(rmsOver(r, sr, 2.5, 3.0) / rmsOver(r, sr, 0.5, 1.0));
    std::printf("  Tube    %6.0f Hz, %s %g for one block: level 1.5 s after %+7.2f / %+7.2f dB, output finite %d\n",
                sr, kMqParams[id].name, (double)value, changeL, changeR, (int)finite);
    check(finite, "every output sample is finite");
    check(std::abs(changeL) <= 0.1 && std::abs(changeR) <= 0.1, "an out-of-range value leaves nothing behind");
}

// In the hard bypass the output is the input with every sample that is not audio silenced,
// bit for bit: in place and into separate output buffers.
void bypassIsTheGuardedInput(bool inPlace)
{
    Plugin plugin(48000.0, 64, [](DAF_NAMESPACE::PluginExporter& p) { p.setParameterValue(kParamBypass, 1.0f); });
    const float nan = std::numeric_limits<float>::quiet_NaN();
    const float inf = std::numeric_limits<float>::infinity();
    const float in[] = {0.25f, -0.5f, 1023.9999f, -1023.9999f, 1024.0f, -1024.0f, 2048.0f, 1.0e38f,
                        -3.0e38f, nan, -nan, inf, -inf, 1.0e-40f, 0.0f, -0.0f};
    const int n = (int)(sizeof(in) / sizeof(in[0]));
    std::vector<float> l(in, in + n), r(in, in + n);
    std::reverse(r.begin(), r.end());
    std::vector<float> expectL(l), expectR(r);
    for (auto* v : {&expectL, &expectR})
        for (float& x : *v)
            if (!std::isfinite(x) || std::abs(x) >= 1024.0f) x = 0.0f;
    std::vector<float> outL(l.size(), 7.0f), outR(r.size(), 7.0f);
    if (inPlace)
        plugin.run(l.data(), r.data(), l.data(), r.data(), n);
    else
        plugin.run(l.data(), r.data(), outL.data(), outR.data(), n);
    const std::vector<float>& gotL = inPlace ? l : outL;
    const std::vector<float>& gotR = inPlace ? r : outR;
    const bool exact = std::memcmp(gotL.data(), expectL.data(), sizeof(float) * (size_t)n) == 0
                    && std::memcmp(gotR.data(), expectR.data(), sizeof(float) * (size_t)n) == 0;
    std::printf("  bypass, %s: output is the guarded input bit for bit %d\n",
                inPlace ? "in place" : "separate buffers", (int)exact);
    check(exact, "the hard bypass passes the guarded input bit for bit");
}
}

int main()
{
    std::printf("Multi-Q 2 input ceiling\n");
    const float nan = std::numeric_limits<float>::quiet_NaN();
    const float inf = std::numeric_limits<float>::infinity();
    for (double sr : {48000.0, 96000.0})
    {
        for (int eqType : {Digital, Match, British, Tube})
        {
            for (float bad : {1.0e38f, nan, inf})
                character(sr, eqType, 0.0f, bad, 8);
            // Out of place the guard's copy into the outputs is what each character reads.
            for (float bad : {1.0e38f, nan, inf})
                character(sr, eqType, 0.0f, bad, 8, false);
        }
        // The Tube cases that latched: one sample, a short burst, and input gain in front.
        character(sr, Tube, 0.0f, 3.0e38f, 1);
        character(sr, Tube, 12.0f, 1.0e38f, 1);
        character(sr, Tube, 12.0f, 5.0e37f, 4);
        for (float value : {800.0f, 1.0e30f, -1.0e30f})
            outOfRange(sr, kParamTubeEqInputGain, value);
        outOfRange(sr, kParamTubeEqOutputGain, 1.0e30f);
    }
    bypassIsTheGuardedInput(true);
    bypassIsTheGuardedInput(false);
    std::printf("Multi-Q 2 input ceiling: %d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
