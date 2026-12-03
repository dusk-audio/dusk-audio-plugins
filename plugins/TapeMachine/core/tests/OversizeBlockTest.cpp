// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Dusk Audio — GNU GPL v3.0 or later (see repository LICENSE).
//
// OversizeBlockTest: TapeMachineDSP::processBlock with a block larger than the one prepare()
// sized its scratch buffers for. A direct caller used to write past the end of inGainArr and
// the oversampled arrays (GH #430); the plugin itself was safe because TapeMachineSwitcher
// already splits such a block. The core now splits it the same way, into prepared-size pieces.
//
// Each case renders one oversized block through the direct core and the same samples through
// a second instance in pieces of the prepared size. The outputs must agree to the bit: the
// settings reading and the clean-start decision of each piece are the same, and nothing was
// left over from the piece before it. Cases cover stereo and mono, both decks, the Repro and
// Input paths, and the actions that start a clean path (a machine switch, reset(), restart()).
// Run the target under AddressSanitizer to make the old write a hard failure, not a quiet
// corruption: configure with -DDUSK_TAPEMACHINE_ASAN=ON.
//
//   OversizeBlockTest            prints failures and a summary
//   OversizeBlockTest --print    every case
#include "TapeMachineDSP.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace
{
using duskaudio::TapeMachineDSP;

int failures = 0;
bool printAll = false;

void hold (const std::string& what, bool ok, const std::string& reading)
{
    if (! ok) ++failures;
    if (! ok || printAll) std::printf ("%s %s: %s\n", ok ? "  ok" : "FAIL", what.c_str(), reading.c_str());
}

// The programme, by sample position: a four-sine chord, the right channel lower and without
// the top partial. It is continuous across every piece boundary.
void programme (std::size_t pos, double rate, float& left, float& right)
{
    static constexpr double freqs[4] = { 110.0, 440.0, 1200.0, 3300.0 };
    const double t = static_cast<double> (pos) / rate;
    double all = 0.0, noTop = 0.0;
    for (int k = 0; k < 4; ++k)
    {
        const double v = std::sin (6.283185307179586 * freqs[k] * t);
        all += v;
        if (k < 3) noTop += v;
    }
    left  = static_cast<float> (0.7 * all / 4.0);
    right = static_cast<float> (0.5 * noTop / 3.0);
}

void setup (TapeMachineDSP& d, int machine, int signalPath)
{
    d.setTapeMachine (machine); d.setTapeSpeed (1); d.setTapeType (0); d.setCalibration (1);
    d.setSignalPath (signalPath); d.setNoiseAmount (0.0f);
}

enum class Action { none, machineSwitch, reset, restart };

void apply (TapeMachineDSP& d, Action action)
{
    switch (action)
    {
        case Action::none:          break;
        case Action::machineSwitch: d.setTapeMachine (1); break;
        case Action::reset:         d.reset(); break;
        case Action::restart:       d.restart(); break;
    }
}

void renderInPieces (TapeMachineDSP& d, const float* const* inputs, float* const* outputs,
                     int nCh, int nSamples, int piece)
{
    for (int done = 0; done < nSamples; )
    {
        const int n = std::min (nSamples - done, piece);
        const float* in[2] = { inputs[0] + done, nCh > 1 ? inputs[1] + done : inputs[0] + done };
        float* out[2] = { outputs[0] + done, nCh > 1 ? outputs[1] + done : outputs[0] + done };
        d.processBlock (in, out, nCh, n);
        done += n;
    }
}

void check (const char* name, double rate, int prepared, int block, int channels,
            int machine, int signalPath, Action action)
{
    std::vector<float> inL (static_cast<size_t> (block)), inR (static_cast<size_t> (block));
    for (int i = 0; i < block; ++i) programme (static_cast<size_t> (i), rate, inL[static_cast<size_t> (i)], inR[static_cast<size_t> (i)]);
    std::vector<float> directL (static_cast<size_t> (block)), directR (static_cast<size_t> (block));
    std::vector<float> piecesL (static_cast<size_t> (block)), piecesR (static_cast<size_t> (block));

    TapeMachineDSP direct, pieces;
    setup (direct, machine, signalPath);
    setup (pieces, machine, signalPath);
    direct.prepare (rate, prepared);
    pieces.prepare (rate, prepared);
    apply (direct, action);
    apply (pieces, action);

    const float* ins[2] = { inL.data(), inR.data() };
    float* directOut[2] = { directL.data(), channels > 1 ? directR.data() : directL.data() };
    float* piecesOut[2] = { piecesL.data(), channels > 1 ? piecesR.data() : piecesL.data() };
    direct.processBlock (ins, directOut, channels, block);
    renderInPieces (pieces, ins, piecesOut, channels, block, prepared);

    std::size_t differing = 0, notFinite = 0;
    float peak = 0.0f;
    for (int i = 0; i < block; ++i)
    {
        differing += std::memcmp (&directL[static_cast<size_t> (i)], &piecesL[static_cast<size_t> (i)], sizeof (float)) != 0;
        if (channels > 1)
            differing += std::memcmp (&directR[static_cast<size_t> (i)], &piecesR[static_cast<size_t> (i)], sizeof (float)) != 0;
        notFinite += ! (std::isfinite (directL[static_cast<size_t> (i)]) && std::isfinite (directR[static_cast<size_t> (i)]));
        peak = std::max (peak, std::abs (directL[static_cast<size_t> (i)]));
    }

    char label[200];
    std::snprintf (label, sizeof (label), "%s, %.0f Hz, prepared %d, one block of %d, %s", name, rate, prepared, block,
                   channels > 1 ? "stereo" : "mono");
    hold (label, notFinite == 0, std::to_string (notFinite) + " samples that are not finite numbers (must be 0)");
    hold (label, peak > 1.0e-4f, "the output is not silent");
    hold (label, differing == 0, std::to_string (differing) + " samples differ from the same samples in prepared-size pieces (must be 0)");
}
} // namespace

int main (int argc, char** argv)
{
    printAll = argc > 1 && std::strcmp (argv[1], "--print") == 0;

    check ("one oversized block", 48000.0, 64, 4096, 2, 0, 0, Action::none);
    check ("one oversized block, mono", 48000.0, 64, 4096, 1, 1, 0, Action::none);
    check ("one oversized block, prepared 37", 48000.0, 37, 4096, 2, 0, 0, Action::none);
    check ("one oversized block on the Input path", 48000.0, 64, 4096, 2, 1, 2, Action::none);
    check ("one oversized block, prepared 256, 10000 samples", 44100.0, 256, 10000, 2, 0, 0, Action::none);
    check ("machine switch before one oversized block", 48000.0, 64, 4096, 2, 0, 0, Action::machineSwitch);
    check ("reset() before one oversized block", 48000.0, 64, 4096, 2, 0, 0, Action::reset);
    check ("restart() before one oversized block", 48000.0, 64, 4096, 2, 0, 0, Action::restart);
    check ("machine switch before one oversized mono block", 48000.0, 64, 4096, 1, 0, 0, Action::machineSwitch);

    if (failures == 0) std::printf ("OversizeBlockTest: all checks passed\n");
    else               std::printf ("OversizeBlockTest: %d check(s) FAILED\n", failures);
    return failures == 0 ? 0 : 1;
}
