// Copyright (C) 2026 Dusk Audio — GNU GPL v3.0 or later (see repository LICENSE).
//
// MultiQTubeTransfer.hpp — the Tube character's settings as Digital bands.
//
// "Transfer to Digital" replaces the Tube character with parametric bands that
// approximate what it is doing. The bands are read off the Tube networks themselves:
// each section's own curve (that section alone, relative to the path at rest) gives
// its band's frequency, gain and Q. A handful of bells and shelves cannot carry the
// interactions between the sections, so this is an approximation by construction;
// it is exact in where each section's extreme sits and how large it is.
//
// Not for the audio thread (it solves the networks per frequency).

#pragma once

#include "MultiQTube.hpp"

#include <algorithm>
#include <cmath>

namespace duskaudio
{
namespace tubetransfer
{

struct Band
{
    bool on = false;
    float hz = 1000.0f;
    float gainDb = 0.0f;
    float q = 0.707f;
};

struct Result
{
    Band lowShelf;    // low boost / low cut, as a shelf from the bottom of the band
    Band lowDip;      // the dip (or bump) the two low controls leave above the shelf when both are up
    Band highPeak;    // high boost
    Band highShelf;   // high cut
    Band midLow, midDip, midHigh;
    float masterDb = 0.0f;   // level of the path at rest, trims included
};

inline constexpr int kPoints = 240;
inline constexpr float kLowHz = 20.0f, kHighHz = 20000.0f;
inline constexpr float kSmallestMoveDb = 0.1f;   // below this a section gets no band

inline float gridHz(int i) noexcept
{
    return kLowHz * std::pow(kHighHz / kLowHz, static_cast<float>(i) / (kPoints - 1));
}

namespace detail
{
// Frequency between grid points i and i+1 where the curve crosses `level`.
inline float crossing(const float* db, int i, float level) noexcept
{
    const float a = db[i], b = db[i + 1];
    const float t = (a == b) ? 0.5f : std::clamp((level - a) / (b - a), 0.0f, 1.0f);
    return gridHz(i) * std::pow(gridHz(i + 1) / gridHz(i), t);
}

// A bell: its extreme, and Q from the width between the half-gain (dB) points, the
// convention of the Digital bands. A side that never comes down to half gain inside the
// band is taken as the mirror of the other.
inline Band bell(const float* db, int from = 0, int to = kPoints - 1) noexcept
{
    int peak = from;
    for (int i = from; i <= to; ++i)
        if (std::abs(db[i]) > std::abs(db[peak])) peak = i;
    Band b;
    b.gainDb = db[peak];
    if (std::abs(b.gainDb) < kSmallestMoveDb)
        return b;
    b.on = true;
    b.hz = gridHz(peak);
    const float half = 0.5f * b.gainDb;
    float lo = 0.0f, hi = 0.0f;
    for (int i = peak; i > 0; --i)
        if (std::abs(db[i - 1]) <= std::abs(half)) { lo = crossing(db, i - 1, half); break; }
    for (int i = peak; i < kPoints - 1; ++i)
        if (std::abs(db[i + 1]) <= std::abs(half)) { hi = crossing(db, i, half); break; }
    if (lo <= 0.0f && hi <= 0.0f)
        return b;                       // wider than the band: leave the default Q
    if (lo <= 0.0f) lo = b.hz * b.hz / hi;
    if (hi <= 0.0f) hi = b.hz * b.hz / lo;
    b.q = std::clamp(b.hz / std::max(hi - lo, 1.0f), 0.1f, 10.0f);
    return b;
}

// A shelf: its gain at the end of the band it rests on, its frequency where it is half
// way there (dB).
inline Band shelf(const float* db, bool low) noexcept
{
    Band b;
    b.gainDb = low ? db[0] : db[kPoints - 1];
    if (std::abs(b.gainDb) < kSmallestMoveDb)
        return b;
    b.on = true;
    const float half = 0.5f * b.gainDb;
    b.hz = low ? kHighHz : kLowHz;
    if (low)
    {
        for (int i = 0; i < kPoints - 1; ++i)
            if ((db[i] - half) * (db[i + 1] - half) <= 0.0f) { b.hz = crossing(db, i, half); break; }
    }
    else
    {
        for (int i = kPoints - 2; i >= 0; --i)
            if ((db[i] - half) * (db[i + 1] - half) <= 0.0f) { b.hz = crossing(db, i, half); break; }
    }
    return b;
}
} // namespace detail

inline Result fromTube(const MultiQTube::Parameters& full) noexcept
{
    float hz[kPoints], rest[kPoints], curve[kPoints];
    for (int i = 0; i < kPoints; ++i) hz[i] = gridHz(i);

    MultiQTube::Parameters flat = full;
    flat.lfBoostGain = flat.lfAttenGain = flat.hfBoostGain = flat.hfAttenGain = 0.0f;
    flat.midLowPeak = flat.midDip = flat.midHighPeak = 0.0f;
    flat.midEnabled = false;
    flat.inputGain = flat.outputGain = 0.0f;
    MultiQTube::responseDb(flat, hz, kPoints, rest);

    auto section = [&](const MultiQTube::Parameters& p) noexcept
    {
        MultiQTube::responseDb(p, hz, kPoints, curve);
        for (int i = 0; i < kPoints; ++i) curve[i] -= rest[i];
    };

    Result r;
    MultiQTube::Parameters p = flat;

    // Low controls. Alone, each is a shelf. Together they leave a shelf at the bottom and,
    // above it, a dip (or a bump) of the other sign: that one gets a bell of its own.
    p.lfBoostGain = full.lfBoostGain; p.lfAttenGain = full.lfAttenGain;
    section(p);
    r.lowShelf = detail::shelf(curve, true);
    if (r.lowShelf.on && full.lfBoostGain > 0.0f && full.lfAttenGain > 0.0f)
    {
        float other[kPoints];
        const float sign = r.lowShelf.gainDb > 0.0f ? -1.0f : 1.0f;
        for (int i = 0; i < kPoints; ++i) other[i] = std::max(0.0f, curve[i] * sign) * sign;
        r.lowDip = detail::bell(other);
        if (std::abs(r.lowDip.gainDb) < 1.0f)
            r.lowDip.on = false;
    }

    p = flat; p.hfBoostGain = full.hfBoostGain;
    section(p);
    r.highPeak = detail::bell(curve);

    p = flat; p.hfAttenGain = full.hfAttenGain;
    section(p);
    r.highShelf = detail::shelf(curve, false);

    if (full.midEnabled)
    {
        MultiQTube::Parameters mid = flat;
        mid.midEnabled = true;
        float midRest[kPoints];
        MultiQTube::responseDb(mid, hz, kPoints, midRest);
        auto midSection = [&](const MultiQTube::Parameters& q) noexcept
        {
            MultiQTube::responseDb(q, hz, kPoints, curve);
            for (int i = 0; i < kPoints; ++i) curve[i] -= midRest[i];
        };
        p = mid; p.midLowPeak = full.midLowPeak;   midSection(p); r.midLow = detail::bell(curve);
        p = mid; p.midDip = full.midDip;           midSection(p); r.midDip = detail::bell(curve);
        p = mid; p.midHighPeak = full.midHighPeak; midSection(p); r.midHigh = detail::bell(curve);
    }

    // Level of the path at rest (the amplifiers' makeup is not exactly unity) plus the trims.
    MultiQTube::Parameters level = flat;
    level.midEnabled = full.midEnabled;
    level.inputGain = full.inputGain; level.outputGain = full.outputGain;
    const float oneK = 1000.0f;
    MultiQTube::responseDb(level, &oneK, 1, &r.masterDb);
    return r;
}

} // namespace tubetransfer
} // namespace duskaudio
