// Copyright (C) 2026 Dusk Audio — GNU GPL v3.0 or later (see repository LICENSE).
//
// MultiQOversamplerDelay.hpp — the delay a DuskOversampler round trip renders.
//
// The round trip renders a whole number of base samples, what DuskOversampler's
// latency() reports (63 for the 127-tap 2x stage, 66 at 4x). Multi-Q 2 reports
// the rendered delay as measured here, so hosts line its output up to the
// sample whatever the oversampler's arrangement.

#pragma once

#include <cmath>

namespace duskaudio
{

// Base-rate delay of an oversampler's up/down round trip at `factor` with an
// identity stage in between: the group delay at DC of its impulse response,
// sum(n * h[n]) / sum(h[n]). The halfbands are linear phase, so this is the
// delay at every frequency. The result is snapped to 1/64 sample so float
// noise cannot flip how a caller rounds it. Allocation-free, but it renders
// 512 samples: call it from prepare(), not per block.
template <class Oversampler>
double measureOversamplerDelay(int factor) noexcept
{
    if (factor <= 1)
        return 0.0;
    Oversampler os;
    os.setFactor(factor);
    os.reset();
    double sum = 0.0, moment = 0.0;
    for (int n = 0; n < 512; ++n)
    {
        const double h = os.processSample(n == 0 ? 1.0f : 0.0f, [](float s) noexcept { return s; });
        sum += h;
        moment += n * h;
    }
    return sum != 0.0 ? std::round(moment / sum * 64.0) / 64.0 : 0.0;
}

} // namespace duskaudio
