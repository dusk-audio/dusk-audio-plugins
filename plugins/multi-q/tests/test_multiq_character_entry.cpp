// Copyright (C) 2026 Dusk Audio — GNU GPL v3.0 or later (see repository LICENSE).
// A character entered from another starts its core clean. While the Digital
// character runs, the British and Tube cores keep in their oversamplers and
// delay lines what they last played. A tone through one of them, the Digital
// character on silence, then that character again on silence: what comes out
// must be silence, not the end of the tone.
#include "../core/MultiQDSP.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <limits>
#include <memory>
#include <vector>

namespace
{
int checks = 0, failures = 0;
void check(bool ok, const char* message)
{
    ++checks;
    if (!ok) { ++failures; std::fprintf(stderr, "FAIL: %s\n", message); }
}

// The largest sample the character plays when entered again on silence.
double replayed(int character, int oversampling)
{
    constexpr double sr = 48000.0;
    constexpr int block = 512;
    auto dsp = std::make_unique<duskaudio::MultiQDSP>();
    duskaudio::MultiQDSP::Params p;
    p.oversampling = oversampling;
    p.tube.lfBoostGain = 4.0f;
    p.british.lmGain = 6.0f;
    dsp->prepare(sr, block);

    std::vector<float> inL(block), inR(block), outL(block), outR(block);
    const float* ins[2] = { inL.data(), inR.data() };
    float* outs[2] = { outL.data(), outR.data() };
    long n = 0;
    auto run = [&](int eqType, bool tone, int blocks) {
        p.eqType = eqType;
        double peak = 0.0;
        for (int b = 0; b < blocks; ++b)
        {
            for (int i = 0; i < block; ++i, ++n)
                inL[i] = inR[i] = tone ? (float)(0.5 * std::sin(2.0 * 3.14159265358979 * 1000.0 * (double)n / sr)) : 0.0f;
            dsp->process(ins, outs, 2, block, p);
            for (int i = 0; i < block; ++i)
                peak = std::isfinite(outL[i]) && std::isfinite(outR[i])   // a non-finite sample fails for good
                     ? std::max(peak, (double)std::max(std::abs(outL[i]), std::abs(outR[i])))
                     : std::numeric_limits<double>::infinity();
        }
        return peak;
    };
    const double played = run(character, true, 40);
    const double between = run(0, false, 20);
    check(std::isfinite(played) && played > 0.1, "the character plays the tone, finite, before the switch");
    check(std::isfinite(between), "the Digital character in between plays finite audio");
    return run(character, false, 4);
}
} // namespace

int main()
{
    for (const int oversampling : { 0, 1, 2 })
    {
        const double tube = replayed(3, oversampling), british = replayed(2, oversampling);
        std::printf("oversampling %d: entered again on silence, Tube peaks at %.3g, British at %.3g\n",
                    oversampling, tube, british);
        check(tube <= 1e-6, "Tube entered again on silence plays silence");
        check(british <= 1e-6, "British entered again on silence plays silence");
    }
    std::printf("%d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
