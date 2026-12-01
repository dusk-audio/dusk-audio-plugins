// Copyright (C) 2026 Dusk Audio — GNU GPL v3.0 or later (see repository LICENSE).
//
// MultiQTubeTransfer.hpp — the Tube character's settings as Digital bands.
//
// "Transfer to Digital" replaces the Tube character with parametric bands that
// approximate what it is doing. The bands are read off the Tube networks themselves:
// each section's own curve (that section alone, relative to the path at rest) gives
// its band's frequency and gain, and the band's Q (or a shelf's frequency) is then set so
// that the Digital band, as its own designer realises it at the host rate, passes
// through the curve's half-gain point. That last step matters: at 44.1 and 48 kHz a
// wide bell at a high centre does not come out of the designer as the bell its Q
// names. A handful of bells and shelves cannot carry the interactions between the
// sections (least of all the resonance of high boost against high cut), so this is an
// approximation by construction.
//
// Not for the audio thread (it solves the networks per frequency).

#pragma once

#include "MultiQFilters.hpp"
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
    float halfHz = 0.0f;   // where the section's curve is at half this gain (dB); 0 if nowhere in the band
};

enum class Kind { bell, lowShelf, highShelf };

// What the Digital band plays for `b` at hz, in dB.
inline float realisedDb(const Band& b, Kind kind, float hz, double sampleRate) noexcept
{
    if (! b.on)
        return 0.0f;
    MqBiquadCoeffs c;
    if (kind == Kind::bell)           amb::computePeaking(c, b.hz, sampleRate, b.gainDb, b.q);
    else if (kind == Kind::lowShelf)  amb::computeLowShelf(c, b.hz, sampleRate, b.gainDb, b.q);
    else                              amb::computeHighShelf(c, b.hz, sampleRate, b.gainDb, b.q);
    return static_cast<float>(20.0 * std::log10(std::max(c.getMagnitudeForFrequency(hz, sampleRate), 1e-9)));
}

struct Result
{
    Band lowShelf;    // low boost / low cut, as a shelf from the bottom of the band
    Band lowDip;      // the dip (or bump) the two low controls leave above the shelf when both are up
    Band highPeak;    // high boost
    Band highShelf;   // high cut, and what a bell near Nyquist leaves of the boost's skirt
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
    b.halfHz = lo > 0.0f ? lo : hi;     // the low side when there is one: Nyquist bends the high side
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
    b.q = 0.71f;
    const float half = 0.5f * b.gainDb;
    b.hz = low ? kHighHz : kLowHz;
    if (low)
    {
        for (int i = 0; i < kPoints - 1; ++i)
            if ((db[i] - half) * (db[i + 1] - half) <= 0.0f) { b.hz = b.halfHz = crossing(db, i, half); break; }
    }
    else
    {
        for (int i = kPoints - 2; i >= 0; --i)
            if ((db[i] - half) * (db[i + 1] - half) <= 0.0f) { b.hz = b.halfHz = crossing(db, i, half); break; }
    }
    return b;
}

// Bisect one field of a band (log scale between lo and hi) until the realised band is at
// half gain at b.halfHz. `rising` says whether the realised magnitude there grows with the field.
inline void settle(Band& b, Kind kind, float Band::* field, float lo, float hi, bool rising, double sampleRate) noexcept
{
    if (! b.on || b.halfHz <= 0.0f)
        return;
    const float want = std::abs(0.5f * b.gainDb);
    for (int i = 0; i < 24; ++i)
    {
        const float mid = std::sqrt(lo * hi);
        b.*field = mid;
        const bool tooMuch = std::abs(realisedDb(b, kind, b.halfHz, sampleRate)) > want;
        if (tooMuch == rising) hi = mid; else lo = mid;
    }
    b.*field = std::sqrt(lo * hi);
}

// A wider bell (lower Q) reads more at its half-gain point.
inline void settleBell(Band& b, double sampleRate) noexcept
{
    settle(b, Kind::bell, &Band::q, 0.1f, 10.0f, false, sampleRate);
}

// A low shelf reads more at a given frequency as its own frequency rises; a high shelf, less.
inline void settleShelf(Band& b, bool low, double sampleRate) noexcept
{
    settle(b, low ? Kind::lowShelf : Kind::highShelf, &Band::hz, kLowHz, kHighHz, low, sampleRate);
}
} // namespace detail

inline Result fromTube(const MultiQTube::Parameters& full, double sampleRate) noexcept
{
    float hz[kPoints], rest[kPoints], curve[kPoints], left[kPoints];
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
    // What a band leaves of the curve for the next band to carry.
    auto remainder = [&](const Band& b, Kind kind) noexcept
    {
        for (int i = 0; i < kPoints; ++i) left[i] = curve[i] - realisedDb(b, kind, hz[i], sampleRate);
    };

    Result r;
    MultiQTube::Parameters p = flat;

    // Low controls: a shelf from the bottom of the band. With both up they also leave a dip
    // (or a bump) above it, which gets a bell of its own, read off what the shelf leaves.
    p.lfBoostGain = full.lfBoostGain; p.lfAttenGain = full.lfAttenGain;
    section(p);
    r.lowShelf = detail::shelf(curve, true);
    detail::settleShelf(r.lowShelf, true, sampleRate);
    if (full.lfBoostGain > 0.0f && full.lfAttenGain > 0.0f)
    {
        remainder(r.lowShelf, Kind::lowShelf);
        r.lowDip = detail::bell(left);
        if (std::abs(r.lowDip.gainDb) < 1.0f)
            r.lowDip.on = false;
        detail::settleBell(r.lowDip, sampleRate);
    }

    // High controls, read off the two together (the boost resonates against the cut's
    // capacitor, so its peak with the cut in is not its peak alone): the boost is a bell on
    // what rises above rest, the cut a shelf on what that bell leaves. With no cut in, a
    // shelf is still placed when the bell leaves more than 1 dB at the top of the band:
    // near Nyquist a Digital bell falls away faster than the network's skirt.
    p = flat; p.hfBoostGain = full.hfBoostGain; p.hfAttenGain = full.hfAttenGain;
    section(p);
    if (full.hfBoostGain > 0.0f)
    {
        for (int i = 0; i < kPoints; ++i) left[i] = std::max(0.0f, curve[i]);
        r.highPeak = detail::bell(left);
        detail::settleBell(r.highPeak, sampleRate);
    }
    remainder(r.highPeak, Kind::bell);
    r.highShelf = detail::shelf(left, false);
    if (full.hfAttenGain <= 0.0f && std::abs(r.highShelf.gainDb) < 1.0f)
        r.highShelf.on = false;
    detail::settleShelf(r.highShelf, false, sampleRate);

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
        detail::settleBell(r.midLow, sampleRate);
        detail::settleBell(r.midDip, sampleRate);
        detail::settleBell(r.midHigh, sampleRate);
    }

    // Level of the path at rest (the amplifiers' makeup is not exactly unity) plus the trims.
    MultiQTube::Parameters level = flat;
    level.midEnabled = full.midEnabled;
    level.inputGain = full.inputGain; level.outputGain = full.outputGain;
    const float oneK = 1000.0f;
    MultiQTube::responseDb(level, &oneK, 1, &r.masterDb);
    if (! std::isfinite(r.masterDb))
        r.masterDb = 0.0f;
    return r;
}

// What the whole transferred band set plays at hz, in dB, master gain apart. The low dip is
// counted only when it has a band to go to (the low-mid peak takes Band 3 first).
inline float realisedDb(const Result& r, float hz, double sampleRate) noexcept
{
    float db = realisedDb(r.lowShelf, Kind::lowShelf, hz, sampleRate) + realisedDb(r.highPeak, Kind::bell, hz, sampleRate)
             + realisedDb(r.highShelf, Kind::highShelf, hz, sampleRate) + realisedDb(r.midLow, Kind::bell, hz, sampleRate)
             + realisedDb(r.midDip, Kind::bell, hz, sampleRate) + realisedDb(r.midHigh, Kind::bell, hz, sampleRate);
    if (! r.midLow.on)
        db += realisedDb(r.lowDip, Kind::bell, hz, sampleRate);
    return db;
}

} // namespace tubetransfer
} // namespace duskaudio
