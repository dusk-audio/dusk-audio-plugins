// Copyright (C) 2026 Dusk Audio — GNU GPL v3.0 or later (see repository LICENSE).
//
// The Tube character keeps audio in flight: its oversampler, the networks' state and
// the amplifiers' filters. While another character runs, the Tube path is not
// processed, so all of that would sit frozen and play out when Tube comes back.
// Tube must start afresh each time it is selected.
//
// A loud low tone runs through Tube, the character switches to Digital and silence
// follows, then Tube is selected again, still on silence: from its first sample the
// output must be silent. The same when the host stops processing instead (the shell's
// bypass, which calls interrupted()) and resumes on silence. At 44.1 and 48 kHz (where
// the path oversamples even with Oversampling off) and at 96 kHz, at every Oversampling
// setting.
#include "../core/MultiQDSP.hpp"

#include <cmath>
#include <cstdio>
#include <memory>
#include <vector>

namespace
{
int checks = 0, failures = 0;

double reentryPeak(double sr, int oversampling, bool byInterruption)
{
    constexpr int block = 256;
    auto dsp = std::make_unique<duskaudio::MultiQDSP>();
    duskaudio::MultiQDSP::Params p;
    p.eqType = (int) duskaudio::EQType::Tube;
    p.oversampling = oversampling;
    p.tube.lfBoostGain = 8.0f;      // a low boost and a sharp high boost: long-ringing networks
    p.tube.hfBoostGain = 6.0f;
    p.tube.hfBoostBandwidth = 0.0f;
    p.tube.midLowPeak = 5.0f;
    dsp->prepare(sr, block);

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
                peak = std::max(peak, (double) std::max(std::abs(outL[(size_t) i]), std::abs(outR[(size_t) i])));
        }
        return peak;
    };
    run((int) (0.3 * sr / block), true);          // Tube with a loud tone
    if (byInterruption)
        dsp->interrupted();                       // blocks not processed (bypass)
    else
    {
        p.eqType = (int) duskaudio::EQType::Digital;
        run((int) (0.1 * sr / block), false);     // Digital on silence
        p.eqType = (int) duskaudio::EQType::Tube;
    }
    return run((int) (0.1 * sr / block), false);  // Tube again, on silence
}
} // namespace

int main()
{
    for (bool byInterruption : { false, true })
        for (double sr : { 44100.0, 48000.0, 96000.0 })
            for (int os : { 0, 1, 2 })
            {
                const double peak = reentryPeak(sr, os, byInterruption);
                const char* how = byInterruption ? "after an interruption" : "after another character";
                std::printf("Tube re-entry %s: sr=%.0f oversampling=%d  peak on silence %.3g\n", how, sr, os, peak);
                ++checks;
                if (! (peak < 1e-7))
                {
                    ++failures;
                    std::fprintf(stderr, "FAIL: Tube played old audio %s (sr %.0f, oversampling %d)\n", how, sr, os);
                }
            }
    std::printf("Multi-Q Tube re-entry: %d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
