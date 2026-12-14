// Copyright (C) 2026 Dusk Audio — GNU GPL v3.0 or later (see repository LICENSE).
//
// MultiQTubeTransfer.hpp — the Tube character's settings as Digital bands.
//
// "Transfer to Digital" replaces the Tube character with parametric bands that
// approximate what it is doing. The bands are read off the Tube networks themselves:
// each section's own curve (that section alone, relative to the path at rest) gives
// a first reading of its bands (frequency and gain of the extreme, Q from the half-gain
// width; a shelf's gain at the band end). The bands of each group of controls that load
// each other (the two low controls, the two high controls, the mid section) are then
// fitted together to that group's curve, using what the Digital designer itself plays
// for them at the host rate. That matters: at 44.1 and 48 kHz a wide bell at a high
// centre does not come out of the designer as the bell its Q names, and a cut under a
// boost cannot be read off either curve alone. A handful of bells and shelves cannot
// carry everything (least of all the resonance of high boost against high cut, and a
// control at 10 can leave a few dB at the top of the band at 44.1 and 48 kHz), so this
// stays an approximation. The dip that low boost and low cut leave together needs a
// band of its own and takes one the other sections leave free; with all five in use it
// has none.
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

// The coefficients the Digital designer makes for `b`.
inline MqBiquadCoeffs designed(const Band& b, Kind kind, double sampleRate) noexcept
{
    MqBiquadCoeffs c;
    if (kind == Kind::bell)           amb::computePeaking(c, b.hz, sampleRate, b.gainDb, b.q);
    else if (kind == Kind::lowShelf)  amb::computeLowShelf(c, b.hz, sampleRate, b.gainDb, b.q);
    else                              amb::computeHighShelf(c, b.hz, sampleRate, b.gainDb, b.q);
    return c;
}

inline float magnitudeDb(const MqBiquadCoeffs& c, float hz, double sampleRate) noexcept
{
    return static_cast<float>(20.0 * std::log10(std::max(c.getMagnitudeForFrequency(hz, sampleRate), 1e-9)));
}

// What the Digital band plays for `b` at hz, in dB.
inline float realisedDb(const Band& b, Kind kind, float hz, double sampleRate) noexcept
{
    return b.on ? magnitudeDb(designed(b, kind, sampleRate), hz, sampleRate) : 0.0f;
}

struct Result
{
    Band lowShelf;    // low boost / low cut, as a shelf from the bottom of the band
    Band lowDip;      // the dip (or bump) the two low controls leave above the shelf when both are up
    int lowDipSlot = 0;   // the band it goes to: 1 low-mid's, 2 the dip's, 3 high-mid's, 4 the high
                          // boost's, 5 the high cut's (as a bell); 0 when off
    Band highPeak;    // high boost
    Band highShelf;   // high cut, and what a bell near Nyquist leaves of the boost's skirt
    Band midLow, midDip, midHigh;
    float masterDb = 0.0f;   // level of the path at rest, trims included
};

inline constexpr int kPoints = 240;
inline constexpr float kLowHz = 20.0f, kHighHz = 20000.0f;
inline constexpr float kSmallestMoveDb = 0.1f;   // below this a section gets no band
inline constexpr float kBothUp = 0.5f;           // knob divisions: both low controls count as up from here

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

// One band of a group being fitted.
struct Slot
{
    Band* band;
    Kind kind;
};

inline constexpr int kMaxGroup = 3;   // bands fitted together: the mid section's three

inline double misfit(const Slot* slots, int count, const float* target, double sampleRate) noexcept
{
    count = std::min(count, kMaxGroup);
    MqBiquadCoeffs c[kMaxGroup];   // each band is designed once per evaluation
    for (int k = 0; k < count; ++k)
        if (slots[k].band->on)
            c[k] = designed(*slots[k].band, slots[k].kind, sampleRate);
    double sum = 0.0;
    for (int i = 0; i < kPoints; ++i)
    {
        float db = 0.0f;
        for (int k = 0; k < count; ++k)
            if (slots[k].band->on)
                db += magnitudeDb(c[k], gridHz(i), sampleRate);
        const double e = static_cast<double>(db) - static_cast<double>(target[i]);
        sum += e * e * e * e;   // fourth power: the worst point counts for more than the average
    }
    return sum;
}

// Fit the bands that are on to `target` (least fourth powers over the grid) by pattern search
// from where they stand: gain, frequency (within a factor 1.5 of its start) and, for
// bells, Q. Deterministic and bounded: at most 60 sweeps over at most 9 values.
inline double polish(const Slot* slots, int count, const float* target, double sampleRate) noexcept
{
    count = std::min(count, kMaxGroup);
    struct Var { float* value; float lo, hi, step; bool log; };
    Var vars[3 * kMaxGroup];
    int n = 0;
    for (int k = 0; k < count; ++k)
    {
        Band& b = *slots[k].band;
        if (! b.on) continue;
        vars[n++] = { &b.gainDb, -24.0f, 24.0f, 1.0f, false };
        vars[n++] = { &b.hz, std::max(kLowHz, b.hz / 1.5f), std::min(kHighHz, b.hz * 1.5f), 1.1f, true };
        if (slots[k].kind == Kind::bell)
            vars[n++] = { &b.q, 0.1f, 10.0f, 1.25f, true };
    }
    double best = misfit(slots, count, target, sampleRate);
    for (int sweep = 0; sweep < 60 && n > 0; ++sweep)
    {
        bool improved = false;
        for (int v = 0; v < n; ++v)
        {
            Var& var = vars[v];
            const float start = *var.value;
            for (int dir = -1; dir <= 1; dir += 2)
            {
                const float trial = var.log ? start * std::pow(var.step, static_cast<float>(dir)) : start + var.step * dir;
                *var.value = std::clamp(trial, var.lo, var.hi);
                const double cost = misfit(slots, count, target, sampleRate);
                if (cost < best) { best = cost; improved = true; break; }
                *var.value = start;
            }
        }
        if (! improved)
        {
            bool fine = true;
            for (int v = 0; v < n; ++v)
            {
                Var& var = vars[v];
                var.step = var.log ? std::sqrt(var.step) : var.step * 0.5f;
                if (var.log ? var.step > 1.002f : var.step > 0.01f) fine = false;
            }
            if (fine) break;
        }
    }
    return best;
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

inline Result fromTube(const MultiQTube::Parameters& settings, double sampleRate) noexcept
{
    if (! (sampleRate > 0.0))
        sampleRate = 48000.0;
    // A unit with its IN switch off plays the same whatever its knobs say: read it at rest.
    MultiQTube::Parameters full = settings;
    if (! full.programIn)
        full.lfBoostGain = full.lfAttenGain = full.hfBoostGain = full.hfAttenGain = 0.0f;
    if (! full.midIn)
        full.midLowPeak = full.midDip = full.midHighPeak = 0.0f;
    float hz[kPoints], rest[kPoints], curve[kPoints], left[kPoints];
    for (int i = 0; i < kPoints; ++i) hz[i] = gridHz(i);

    MultiQTube::Parameters flat = full;
    flat.lfBoostGain = flat.lfAttenGain = flat.hfBoostGain = flat.hfAttenGain = 0.0f;
    flat.midLowPeak = flat.midDip = flat.midHighPeak = 0.0f;
    flat.midEnabled = false;
    flat.inputGain = flat.outputGain = 0.0f;
    MultiQTube::responseDb(flat, sampleRate, hz, kPoints, rest);

    auto section = [&](const MultiQTube::Parameters& p) noexcept
    {
        MultiQTube::responseDb(p, sampleRate, hz, kPoints, curve);
        for (int i = 0; i < kPoints; ++i) curve[i] -= rest[i];
    };
    // What a band leaves of the curve for the next band to carry.
    auto remainder = [&](const Band& b, Kind kind) noexcept
    {
        for (int i = 0; i < kPoints; ++i) left[i] = curve[i] - realisedDb(b, kind, hz[i], sampleRate);
    };

    Result r;
    MultiQTube::Parameters p = flat;

    // The mid section and the high pair first, the low pair last: its second band needs to
    // know which bands the others leave free.
    if (full.midEnabled)
    {
        MultiQTube::Parameters mid = flat;
        mid.midEnabled = true;
        float midRest[kPoints];
        MultiQTube::responseDb(mid, sampleRate, hz, kPoints, midRest);
        auto midSection = [&](const MultiQTube::Parameters& q) noexcept
        {
            MultiQTube::responseDb(q, sampleRate, hz, kPoints, curve);
            for (int i = 0; i < kPoints; ++i) curve[i] -= midRest[i];
        };
        p = mid; p.midLowPeak = full.midLowPeak;   midSection(p); r.midLow = detail::bell(curve);
        p = mid; p.midDip = full.midDip;           midSection(p); r.midDip = detail::bell(curve);
        p = mid; p.midHighPeak = full.midHighPeak; midSection(p); r.midHigh = detail::bell(curve);
        detail::settleBell(r.midLow, sampleRate);
        detail::settleBell(r.midDip, sampleRate);
        detail::settleBell(r.midHigh, sampleRate);
        // The three load each other (a dip is shallower under a peak): fit them together.
        p = mid; p.midLowPeak = full.midLowPeak; p.midDip = full.midDip; p.midHighPeak = full.midHighPeak;
        midSection(p);
        const detail::Slot slots[3] = { { &r.midLow, Kind::bell }, { &r.midDip, Kind::bell }, { &r.midHigh, Kind::bell } };
        detail::polish(slots, 3, curve, sampleRate);
    }

    // High controls. The boost resonates against the cut's capacitor and the cut pulls the
    // curve down under the boost, so neither can be read off its own curve when both are
    // up. Two readings are made (each control alone; the two together, the boost as what
    // rises above rest and the cut as what that leaves), each is fitted to the curve of
    // the two together, and the closer one is kept. A shelf is also placed with no cut in
    // when the bell leaves more than 1 dB at the top of the band: near Nyquist a Digital
    // bell falls away faster than the network's skirt.
    {
        float joint[kPoints];
        p = flat; p.hfBoostGain = full.hfBoostGain; p.hfAttenGain = full.hfAttenGain;
        section(p);
        std::copy(curve, curve + kPoints, joint);

        auto finish = [&](Band& peak, Band& shelf) noexcept
        {
            if (full.hfAttenGain <= 0.0f && std::abs(shelf.gainDb) < 1.0f)
                shelf.on = false;
            detail::settleShelf(shelf, false, sampleRate);
            const detail::Slot slots[2] = { { &peak, Kind::bell }, { &shelf, Kind::highShelf } };
            return detail::polish(slots, 2, joint, sampleRate);
        };

        // Reading A: the two together.
        Band peakA, shelfA;
        if (full.hfBoostGain > 0.0f)
        {
            for (int i = 0; i < kPoints; ++i) left[i] = std::max(0.0f, joint[i]);
            peakA = detail::bell(left);
            detail::settleBell(peakA, sampleRate);
        }
        std::copy(joint, joint + kPoints, curve);
        remainder(peakA, Kind::bell);
        shelfA = detail::shelf(left, false);
        const double costA = finish(peakA, shelfA);
        r.highPeak = peakA;
        r.highShelf = shelfA;

        // Reading B: each control alone (only different when both are up).
        if (full.hfBoostGain > 0.0f && full.hfAttenGain > 0.0f)
        {
            Band peakB, shelfB;
            p = flat; p.hfBoostGain = full.hfBoostGain;
            section(p);
            peakB = detail::bell(curve);
            detail::settleBell(peakB, sampleRate);
            p = flat; p.hfAttenGain = full.hfAttenGain;
            section(p);
            shelfB = detail::shelf(curve, false);
            if (finish(peakB, shelfB) < costA)
            {
                r.highPeak = peakB;
                r.highShelf = shelfB;
            }
        }
    }

    // Low controls: a shelf from the bottom of the band. With both up they also leave a dip
    // (or a bump) above it, which gets a bell of its own, read off what the shelf leaves.
    // The two are then fitted together to the curve.
    p = flat; p.lfBoostGain = full.lfBoostGain; p.lfAttenGain = full.lfAttenGain;
    section(p);
    r.lowShelf = detail::shelf(curve, true);
    detail::settleShelf(r.lowShelf, true, sampleRate);
    // The dip takes the first band that is free: a mid band, else the high boost's, else the
    // high cut's (as a bell). With all five in use the shelf is fitted alone.
    r.lowDipSlot = ! r.midLow.on ? 1 : ! r.midDip.on ? 2 : ! r.midHigh.on ? 3
                 : ! r.highPeak.on ? 4 : ! r.highShelf.on ? 5 : 0;
    if (r.lowDipSlot != 0 && full.lfBoostGain >= kBothUp && full.lfAttenGain >= kBothUp)
    {
        remainder(r.lowShelf, Kind::lowShelf);
        r.lowDip = detail::bell(left);
        if (std::abs(r.lowDip.gainDb) < 1.0f)
            r.lowDip.on = false;
        detail::settleBell(r.lowDip, sampleRate);
    }
    if (! r.lowDip.on)
        r.lowDipSlot = 0;
    {
        const detail::Slot slots[2] = { { &r.lowShelf, Kind::lowShelf }, { &r.lowDip, Kind::bell } };
        detail::polish(slots, 2, curve, sampleRate);
    }

    // Level of the path at rest (the amplifiers' makeup is not exactly unity) plus the trims.
    MultiQTube::Parameters level = flat;
    level.midEnabled = full.midEnabled;
    level.inputGain = full.inputGain; level.outputGain = full.outputGain;
    const float oneK = 1000.0f;
    MultiQTube::responseDb(level, sampleRate, &oneK, 1, &r.masterDb);
    if (! std::isfinite(r.masterDb))
        r.masterDb = 0.0f;
    return r;
}

// What the whole transferred band set plays at hz, in dB, master gain apart.
inline float realisedDb(const Result& r, float hz, double sampleRate) noexcept
{
    return realisedDb(r.lowShelf, Kind::lowShelf, hz, sampleRate) + realisedDb(r.lowDip, Kind::bell, hz, sampleRate)
         + realisedDb(r.highPeak, Kind::bell, hz, sampleRate) + realisedDb(r.highShelf, Kind::highShelf, hz, sampleRate)
         + realisedDb(r.midLow, Kind::bell, hz, sampleRate) + realisedDb(r.midDip, Kind::bell, hz, sampleRate)
         + realisedDb(r.midHigh, Kind::bell, hz, sampleRate);
}

} // namespace tubetransfer
} // namespace duskaudio
