// Copyright (C) 2026 Dusk Audio — GNU GPL v3.0 or later (see repository LICENSE).
//
// Two things about TapeMachine 2's core.
//
// 1. Gain Link is the exact inverse of Input Gain and nothing else. A linked instance must
//    give the bits of an unlinked one whose Output is set to minus Input (the "plain"
//    instance below), in steady programme and through every kind of change. "The bits" is
//    the point: anything that measured the level and corrected it, however gently, would
//    pass a tolerance and still be riding the programme.
//
// 2. A preset-sized change starts from a clean state. A filter that keeps its state while
//    its coefficients jump can put out tens of dB more than the programme; so can the
//    path's memory after bypass or Thru. The state is cleared where that would start, so
//    after such a change nothing is louder than what played before and what plays after,
//    the programme is back within milliseconds, and the cut itself is not a click. A knob
//    gesture is not such a change and must not be treated as one.
//
// `CleanChangeTest --print` lists every measured value next to its bound.
#include "TapeMachineDSP.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <limits>
#include <string>
#include <vector>

namespace
{
using duskaudio::TapeMachineDSP;

int failures = 0;
bool printValues = false;

// Holds `value <= bound` (or >= with atLeast), and lists it under --print.
void hold (const std::string& what, const char* reading, double value, double bound, bool atLeast = false)
{
    const bool ok = atLeast ? value >= bound : value <= bound;      // false for NaN either way
    if (printValues || ! ok)
        std::printf ("%s %s: %s = %.3f (%s %.3f)\n", ok ? "  ok" : "FAIL", what.c_str(), reading, value,
                     atLeast ? "at least" : "at most", bound);
    if (! ok) ++failures;
}

double toDb (double lin) { return 20.0 * std::log10 (std::max (lin, 1.0e-12)); }

// The programme: by default a four-sine chord, the right channel a little lower and without
// the top partial so the two channels are not copies. `level` scales it sample by sample.
// The others are for what a chord that stops at 3.3 kHz cannot show: treble (the tape's
// level-dependent top end) and a single tone, at 1 kHz or at 5 kHz (anything added under it
// stands out).
enum Programme { chordProgramme, trebleProgramme, toneProgramme, highToneProgramme };
struct Chord
{
    double rate;
    Programme kind;
    double phase[4] = { 0.0, 0.0, 0.0, 0.0 };
    Chord (double sampleRate, Programme programme) : rate (sampleRate), kind (programme) {}

    void next (float level, float& left, float& right)
    {
        static constexpr double freqs[4][4] = { { 110.0, 440.0, 1200.0, 3300.0 },
                                                { 440.0, 440.0, 9000.0, 13000.0 },
                                                { 1000.0, 1000.0, 1000.0, 1000.0 },
                                                { 5000.0, 5000.0, 5000.0, 5000.0 } };
        const double* freq = freqs[kind];
        static constexpr double twoPi = 6.283185307179586;
        double sum = 0.0, sumNoTop = 0.0;
        for (int i = 0; i < 4; ++i)
        {
            const double v = std::sin (phase[i]);
            sum += v;
            if (i < 3) sumNoTop += v;
            phase[i] += twoPi * freq[i] / rate;
            if (phase[i] > twoPi) phase[i] -= twoPi;
        }
        left  = level * static_cast<float> (sum * 0.25);
        right = level * static_cast<float> (sumNoTop * 0.2);
    }
};

struct Render
{
    double rate = 48000.0;
    std::vector<float> left, right;

    size_t at (double ms) const { return static_cast<size_t> (std::llround (ms * rate / 1000.0)); }

    // Peak, RMS and largest sample-to-sample jump over [from + ms0, from + ms1), in dB.
    double peak (size_t from, double ms0, double ms1) const
    {
        float p = 0.0f;
        for (size_t i = from + at (ms0); i < std::min (from + at (ms1), left.size()); ++i)
            p = std::max (p, std::max (std::abs (left[i]), std::abs (right[i])));
        return toDb (p);
    }
    double rms (size_t from, double ms0, double ms1) const
    {
        double acc = 0.0;
        size_t count = 0;
        for (size_t i = from + at (ms0); i < std::min (from + at (ms1), left.size()); ++i, ++count)
            acc += static_cast<double> (left[i]) * left[i] + static_cast<double> (right[i]) * right[i];
        return toDb (std::sqrt (acc / static_cast<double> (std::max<size_t> (2 * count, 1))));
    }
    double jump (size_t from, double ms0, double ms1) const
    {
        float j = 0.0f;
        for (size_t i = std::max<size_t> (from + at (ms0), 1); i < std::min (from + at (ms1), left.size()); ++i)
            j = std::max (j, std::max (std::abs (left[i] - left[i - 1]), std::abs (right[i] - right[i - 1])));
        return toDb (j);
    }
};

// A scripted run: `setup (dsp, isPlain)` before prepare, `events (dsp, isPlain, pos)` before
// every block, `level (n)` the programme.
struct Script
{
    std::string name;
    double rate;
    int block;
    double seconds;
    std::function<void (TapeMachineDSP&, bool isPlain)> setup;
    std::function<void (TapeMachineDSP&, bool isPlain, size_t pos)> events;
    std::function<float (size_t n)> level;
    int channels = 2;
    Programme programme = chordProgramme;

    std::string label() const
    {
        char text[160];
        std::snprintf (text, sizeof (text), "%s, %.0f Hz, block %d", name.c_str(), rate, block);
        return text;
    }
};

Render render (const Script& sc, bool isPlain)
{
    TapeMachineDSP dsp;
    sc.setup (dsp, isPlain);
    dsp.prepare (sc.rate, sc.block);
    const size_t total = static_cast<size_t> (sc.rate * sc.seconds), block = static_cast<size_t> (sc.block);
    Render out;
    out.rate = sc.rate;
    out.left.resize (total);
    out.right.resize (total);
    std::vector<float> inL (block), inR (block);
    Chord chord (sc.rate, sc.programme);
    for (size_t pos = 0; pos < total; pos += block)
    {
        const size_t n = std::min (block, total - pos);
        sc.events (dsp, isPlain, pos);
        for (size_t i = 0; i < n; ++i)
            chord.next (sc.level (pos + i), inL[i], inR[i]);
        const float* ins[2] = { inL.data(), inR.data() };
        float* outs[2] = { out.left.data() + pos, out.right.data() + pos };
        dsp.processBlock (ins, outs, sc.channels, static_cast<int> (n));
        if (sc.channels == 1)       // the readings above take both channels
            std::copy (out.left.begin() + static_cast<std::ptrdiff_t> (pos),
                       out.left.begin() + static_cast<std::ptrdiff_t> (pos + n),
                       out.right.begin() + static_cast<std::ptrdiff_t> (pos));
    }
    return out;
}

// Renders the script linked and plain, holds the linked render to the plain one's bits from
// the first sample to the last, and returns the plain render for the level checks.
Render linkedIsPlain (const Script& sc)
{
    const Render linked = render (sc, false), plain = render (sc, true);
    hold (sc.label(), "plain render peak, dBFS (it must not be silent)", plain.peak (0, 0.0, sc.seconds * 1000.0), -40.0, true);
    // Finite first: two renders with the same NaN in the same place have the same bits, and
    // the level readings would step over it.
    size_t notFinite = 0;
    for (size_t i = 0; i < linked.left.size(); ++i)
        notFinite += ! (std::isfinite (linked.left[i]) && std::isfinite (linked.right[i])
                        && std::isfinite (plain.left[i]) && std::isfinite (plain.right[i]));
    hold (sc.label(), "non-finite samples in the linked and the plain render", static_cast<double> (notFinite), 0.0);
    size_t at = linked.left.size();
    for (size_t i = 0; i < linked.left.size() && at == linked.left.size(); ++i)
        if (std::memcmp (&linked.left[i], &plain.left[i], sizeof (float)) != 0
            || std::memcmp (&linked.right[i], &plain.right[i], sizeof (float)) != 0)
            at = i;
    if (at != linked.left.size())
    {
        ++failures;
        std::printf ("FAIL %s: linked differs from the plain instance at sample %zu (%.9g vs %.9g)\n", sc.label().c_str(),
                     at, static_cast<double> (linked.left[at]), static_cast<double> (plain.left[at]));
    }
    else if (printValues)
        std::printf ("  ok %s: linked is the plain instance, bit for bit\n", sc.label().c_str());
    return plain;
}

// The event lands on the first block boundary at or after `seconds`.
size_t boundary (double seconds, double rate, int block)
{
    const size_t s = static_cast<size_t> (seconds * rate), b = static_cast<size_t> (block);
    return (s + b - 1) / b * b;
}

// --- settings -----------------------------------------------------------------------------
// Two settings about as far apart as the factory presets get: a hot drum-bus one with a
// large low bell and top lift in the reproduce EQ, and a quiet clean one. Without a clean
// start, going from the first to the second peaks about 37 dB over the programme.
void hotBus (TapeMachineDSP& d)
{
    d.setTapeMachine (0); d.setTapeSpeed (1); d.setTapeType (1); d.setCalibration (1);
    d.setAutoCal (false); d.setBias (62.0f);
    d.setReproHf (8.7f); d.setReproSubBell (17.5f);
    d.setProgHmfTrim (-14.0f); d.setProgHfTrim (-14.0f);
}
// Two more pairs from the factory presets' range, for what a clean start has to set and not
// ramp: a saturated setting to another with far less drive, and a very low bias to a high one.
void thick (TapeMachineDSP& d)
{
    d.setTapeMachine (0); d.setTapeSpeed (1); d.setTapeType (1); d.setCalibration (3);
    d.setAutoCal (false); d.setBias (40.0f);
    d.setReproHf (6.1f); d.setReproSubBell (19.0f);
    d.setProgHmfTrim (-8.0f); d.setProgHfTrim (-8.0f);
}
void lowBias (TapeMachineDSP& d)
{
    d.setTapeMachine (1); d.setTapeSpeed (0); d.setTapeType (1); d.setCalibration (0);
    d.setAutoCal (false); d.setBias (26.0f);
    d.setReproHf (0.8f); d.setReproSubBell (15.0f);
    d.setProgHmfTrim (0.0f); d.setProgHfTrim (-3.0f);
}
void highBias (TapeMachineDSP& d)
{
    d.setTapeMachine (0); d.setTapeSpeed (2); d.setTapeType (2); d.setCalibration (3);
    d.setAutoCal (false); d.setBias (64.2f);
    d.setReproHf (1.7f); d.setReproSubBell (10.0f);
    d.setProgHmfTrim (0.0f); d.setProgHfTrim (0.0f);
}
// An American mastering setting: the one on which a drop of Input alone overshoots most.
void americanMaster (TapeMachineDSP& d)
{
    d.setTapeMachine (1); d.setTapeSpeed (1); d.setTapeType (0); d.setCalibration (0); d.setHeadWidth (1);
    d.setAutoCal (true);
    d.setReproLf (0.7f); d.setReproLmf (0.5f); d.setReproHmf (-0.5f); d.setReproHf (2.1f); d.setReproSubBell (18.0f);
}
// The hot bus deck with its reproduce EQ and trims set flat: the same topology, other filters.
void hotBusFlat (TapeMachineDSP& d)
{
    hotBus (d);
    d.setReproHf (0.0f); d.setReproSubBell (0.0f);
    d.setProgHmfTrim (0.0f); d.setProgHfTrim (0.0f);
}
// A slow deck with a lot of wow and flutter, and the thick setting with none: the depth of
// both has the longest way to go here.
void wobbly (TapeMachineDSP& d)
{
    d.setTapeMachine (1); d.setTapeSpeed (3); d.setTapeType (3); d.setCalibration (3);
    d.setAutoCal (false); d.setBias (37.3f);
    d.setWow (14.0f); d.setFlutter (10.0f);
    d.setReproHf (9.1f); d.setReproSubBell (15.5f);
    d.setProgHmfTrim (8.0f); d.setProgHfTrim (20.0f);
}
void wowOnly (TapeMachineDSP& d)     { wobbly (d); d.setFlutter (0.0f); }
void flutterOnly (TapeMachineDSP& d) { wobbly (d); d.setWow (0.0f); }
void thickAndSteady (TapeMachineDSP& d)
{
    thick (d);
    d.setWow (0.0f); d.setFlutter (0.0f);
}
void cleanDeck (TapeMachineDSP& d)
{
    d.setTapeMachine (0); d.setTapeSpeed (2); d.setTapeType (2); d.setCalibration (0);
    d.setAutoCal (true); d.setBias (50.0f);
    d.setReproHf (-0.6f); d.setReproSubBell (0.0f);
    d.setProgHmfTrim (0.0f); d.setProgHfTrim (0.0f);
}

// Input Gain on both kinds of instance: the plain one carries the inverse in Output itself,
// the linked one a stored Output of +5 dB that the link must ignore.
void setInput (TapeMachineDSP& d, bool isPlain, float inputDb)
{
    d.setInputGainDb (inputDb);
    d.setOutputGainDb (isPlain ? -inputDb : 5.0f);
}

using Setting = void (*) (TapeMachineDSP&);

// One thing changed on the hot bus setting, and nothing else.
// The machine alone, at the same speed: from the American deck at 30 IPS on one-inch heads
// to the Swiss one. Kept state bursts by 26 dB there (from the hot bus setting it does not).
void wideAmerican (TapeMachineDSP& d)
{
    d.setTapeMachine (1); d.setTapeSpeed (2); d.setTapeType (1); d.setCalibration (1); d.setHeadWidth (2);
    d.setAutoCal (true);
}
void toSwiss (TapeMachineDSP& d)           { d.setTapeMachine (0); }
void otherSpeed (TapeMachineDSP& d)        { d.setTapeSpeed (2); }
void otherTape (TapeMachineDSP& d)         { d.setTapeType (3); }
void otherCalibration (TapeMachineDSP& d)  { d.setCalibration (3); }
void otherEqStandard (TapeMachineDSP& d)   { d.setEqStandard (1); }
void inputPath (TapeMachineDSP& d)         { d.setSignalPath (2); }
void otherHeadWidth (TapeMachineDSP& d)    { d.setHeadWidth (2); }
// The Swiss deck has no 3.75 IPS and runs it at 15: from 15 to 3.75 nothing changes there.
void swissAt15 (TapeMachineDSP& d)         { d.setTapeMachine (0); d.setTapeSpeed (1); }
void sameSpeedOnSwiss (TapeMachineDSP& d)  { d.setTapeSpeed (3); }

// --- checks -------------------------------------------------------------------------------
// A preset-sized change at one second, from one setting and Input Gain to another.
void checkChange (const char* name, double rate, int block, float level,
                  Setting before, float inputBefore, Setting after, float inputAfter,
                  Programme programme = chordProgramme, int channels = 2, double maxOver = 0.5)
{
    const size_t at = boundary (1.0, rate, block);
    Script sc {
        name, rate, block, 2.5,
        [=] (TapeMachineDSP& d, bool isPlain) { before (d); setInput (d, isPlain, inputBefore); d.setAutoComp (! isPlain); },
        [=] (TapeMachineDSP& d, bool isPlain, size_t pos) {
            if (pos != at) return;
            after (d);
            setInput (d, isPlain, inputAfter);
        },
        [level] (size_t) { return level; } };
    sc.programme = programme;
    sc.channels = channels;
    const Render p = linkedIsPlain (sc);
    const std::string what = sc.label();

    // Nothing after the change is louder than both what played before and what plays after.
    const double allowed = std::max (p.peak (at, -250.0, 0.0), p.peak (at, 1000.0, 1250.0));
    hold (what, "peak in the 250 ms after the change over the louder of before and after, dB",
          p.peak (at, 0.0, 250.0) - allowed, maxOver);
    // The programme is back: from 10 ms on, no 5 ms of it is far under the quieter of the two.
    const double floorLevel = std::min (p.rms (at, -250.0, 0.0), p.rms (at, 1000.0, 1250.0));
    double worst = 0.0;
    for (int ms = 10; ms < 300; ms += 5)
        worst = std::min (worst, p.rms (at, ms, ms + 5) - floorLevel);
    hold (what, "level from 10 ms after the change under the quieter of before and after, dB", worst, -3.0, true);
    // The cut is not a click: no jump between samples far beyond what the programme does.
    hold (what, "largest sample jump in the 5 ms after the change over the largest before, dB",
          p.jump (at, 0.0, 5.0) - std::max (p.jump (at, -250.0, 0.0), p.jump (at, 1000.0, 1250.0)), 3.0);
}

// A switch that does not make the path burst is not a clean start: no dip at all.
void checkLeftAlone (const char* name, double rate, int block, Setting before, float inputBefore,
                     Setting after, float inputAfter)
{
    const size_t at = boundary (1.0, rate, block);
    const Script sc {
        name, rate, block, 2.0,
        [=] (TapeMachineDSP& d, bool isPlain) { before (d); setInput (d, isPlain, inputBefore); d.setAutoComp (! isPlain); },
        [=] (TapeMachineDSP& d, bool isPlain, size_t pos) {
            if (pos != at) return;
            after (d);
            setInput (d, isPlain, inputAfter);
        },
        [] (size_t) { return 0.25f; } };
    const Render p = linkedIsPlain (sc);
    const double floorLevel = std::min (p.rms (at, -250.0, 0.0), p.rms (at, 500.0, 750.0));
    double worst = 0.0;
    for (int ms = 0; ms < 100; ms += 5)
        worst = std::min (worst, p.rms (at, ms, ms + 5) - floorLevel);
    hold (sc.label(), "level in any 5 ms after it under the quieter of before and after, dB", worst, -1.5, true);
    const double allowed = std::max (p.peak (at, -250.0, 0.0), p.peak (at, 500.0, 750.0));
    hold (sc.label(), "peak in the 250 ms after it over the louder of before and after, dB", p.peak (at, 0.0, 250.0) - allowed, 1.0);
}

// Long after the change: a wow or flutter depth still on its way down from the old setting
// would modulate the new programme through a line that was emptied, and a sample or a few
// of that stand out a quarter of a second later. Whether they do depends on where in the
// modulation the switch falls, so it is read at four instants. By then the output is the new
// setting, so the reading is against the settled peak alone.
void checkLongAfter (double rate, int block)
{
    for (int later = 0; later < 4; ++later)
    {
        const size_t at = boundary (1.0, rate, block) + static_cast<size_t> (later) * static_cast<size_t> (block);
        char name[96];
        std::snprintf (name, sizeof (name), "deck with wow and flutter to a steady thick setting, %d blocks on", later);
        const Script sc {
            name, rate, block, 2.75,
            [] (TapeMachineDSP& d, bool isPlain) { wobbly (d); setInput (d, isPlain, -12.0f); d.setAutoComp (! isPlain); },
            [=] (TapeMachineDSP& d, bool isPlain, size_t pos) {
                if (pos != at) return;
                thickAndSteady (d);
                setInput (d, isPlain, 2.2f);
            },
            [] (size_t) { return 0.25f; } };
        const Render p = linkedIsPlain (sc);
        hold (sc.label(), "peak 200 to 500 ms after the change over the settled peak, dB",
              p.peak (at, 200.0, 500.0) - p.peak (at, 1000.0, 1250.0), 0.5);
    }
}

// With only one of the two depths still on its way down, the four instants above show no
// peak (at others it does show, smaller and more rarely). What one depth alone always
// leaves is the new programme modulated for as long as the depth takes to get there. So:
// the same change from the same deck with the depth at zero all along. After a clean start
// the two runs differ only by what the old deck left behind, and from 50 ms on by nothing:
// they are the same samples (-318 dB is what the reading does with a difference of zero).
// Before the change they differ by the modulation alone, since the line the depth works on
// is in the path with the depth at zero too: -21.9 dB for the wow and -44.4 dB for the
// flutter of this deck. (While the line was in the path only with a depth, the two runs
// were 20 samples apart before the change and read +3.5 dB whatever the depth: that is
// what the control's old bound of -10 dB was passing on. Owner's ruling of 2026-11-30:
// the control at -50 dB, the check itself from -40 to -200 dB.)
void checkOldDepthIsGone (const char* which, Setting deck, double rate, int block)
{
    const size_t at = boundary (1.0, rate, block);
    const auto script = [=] (bool modulated) {
        char name[96];
        std::snprintf (name, sizeof (name), "deck with %s to a steady thick setting, against the deck without", which);
        return Script { name, rate, block, 2.5,
                        [=] (TapeMachineDSP& d, bool isPlain) {
                            deck (d);
                            if (! modulated) { d.setWow (0.0f); d.setFlutter (0.0f); }
                            setInput (d, isPlain, -12.0f); d.setAutoComp (! isPlain);
                        },
                        [=] (TapeMachineDSP& d, bool isPlain, size_t pos) {
                            if (pos != at) return;
                            thickAndSteady (d);
                            setInput (d, isPlain, 2.2f);
                        },
                        [] (size_t) { return 0.25f; } };
    };
    const Render with = linkedIsPlain (script (true)), without = render (script (false), true);
    // Both channels; `from` in ms relative to the change, over the 100 ms that follow.
    const auto difference = [&] (double from) {
        double diff = 0.0, ref = 0.0;
        const size_t begin = from < 0.0 ? at - with.at (-from) : at + with.at (from);
        for (size_t i = begin; i < begin + with.at (100.0); ++i)
        {
            diff += (with.left[i] - without.left[i]) * static_cast<double> (with.left[i] - without.left[i])
                  + (with.right[i] - without.right[i]) * static_cast<double> (with.right[i] - without.right[i]);
            ref += static_cast<double> (without.left[i]) * without.left[i] + static_cast<double> (without.right[i]) * without.right[i];
        }
        return 10.0 * std::log10 (std::max (diff, 1e-30) / std::max (ref, 1e-30));
    };
    // The depth does something on the old deck, or the comparison below would hold nothing.
    hold (script (true).label(), "difference over the 100 ms from 250 ms before the change, dB relative to the signal", difference (-250.0), -50.0, true);
    for (const double from : { 50.0, 150.0 })
    {
        char reading[112];
        std::snprintf (reading, sizeof (reading), "difference over the 100 ms from %.0f ms after the change, dB relative to the signal", from);
        hold (script (true).label(), reading, difference (from), -200.0);
    }
}

// A preset whose parameters reach the core over two blocks. Either the deck first and Input
// one block later, or the deck and Input first and bias and the reproduce EQ one block
// later. Both halves belong to one change.
void checkSplitPreset (bool inputLater, double rate, int block)
{
    const size_t at = boundary (1.0, rate, block), next = at + static_cast<size_t> (block);
    const Script sc {
        inputLater ? "preset over two blocks, Input in the second" : "preset over two blocks, bias and EQ in the second",
        rate, block, 2.5,
        [] (TapeMachineDSP& d, bool isPlain) { hotBus (d); setInput (d, isPlain, 10.9f); d.setAutoComp (! isPlain); },
        [=] (TapeMachineDSP& d, bool isPlain, size_t pos) {
            if (pos == at)
            {
                d.setTapeMachine (0); d.setTapeSpeed (2); d.setTapeType (2); d.setCalibration (0);
                if (inputLater) cleanDeck (d); else setInput (d, isPlain, -9.1f);
            }
            if (pos == next)
            {
                if (inputLater) setInput (d, isPlain, -9.1f); else cleanDeck (d);
            }
        },
        [] (size_t) { return 0.7f; } };
    const Render p = linkedIsPlain (sc);
    const double allowed = std::max (p.peak (at, -250.0, 0.0), p.peak (at, 1000.0, 1250.0));
    hold (sc.label(), "peak in the 250 ms after the first part over the louder of before and after, dB",
          p.peak (at, 0.0, 250.0) - allowed, 0.5);
    const double floorLevel = std::min (p.rms (at, -250.0, 0.0), p.rms (at, 1000.0, 1250.0));
    double worst = 0.0;
    for (int ms = 10; ms < 300; ms += 5)
        worst = std::min (worst, p.rms (next, ms, ms + 5) - floorLevel);
    hold (sc.label(), "level from 10 ms after the second part under the quieter of before and after, dB", worst, -3.0, true);
}

// The settling time after a topology change, from each side.
void checkSettling()
{
    const double rate = 48000.0;
    const auto level = [] (size_t) { return 0.7f; };
    const auto setup = [] (TapeMachineDSP& d, bool isPlain) { hotBus (d); setInput (d, isPlain, 10.9f); d.setAutoComp (! isPlain); };
    const auto deckOnly = [] (TapeMachineDSP& d) { d.setTapeMachine (0); d.setTapeSpeed (2); d.setTapeType (2); d.setCalibration (0); };
    // Reads the peak over the louder of before and after, and the level from 10 ms after
    // `from` under the quieter of the two.
    const auto read = [] (const Script& sc, size_t at, size_t from, double maxOver, double minLevel) {
        const Render p = linkedIsPlain (sc);
        const double allowed = std::max (p.peak (at, -250.0, 0.0), p.peak (at, 1000.0, 1250.0));
        hold (sc.label(), "peak in the 250 ms after the first part over the louder of before and after, dB",
              p.peak (at, 0.0, 250.0) - allowed, maxOver);
        const double floorLevel = std::min (p.rms (at, -250.0, 0.0), p.rms (at, 1000.0, 1250.0));
        double worst = 0.0;
        for (int ms = 10; ms < 300; ms += 5)
            worst = std::min (worst, p.rms (from, ms, ms + 5) - floorLevel);
        hold (sc.label(), "level from 10 ms after the last part under the quieter of before and after, dB", worst, minLevel, true);
    };
    {   // The second part two blocks later, 21 ms after the first: still inside.
        const int block = 512;
        const size_t at = boundary (1.0, rate, block), later = at + 2 * static_cast<size_t> (block);
        read ({ "preset over three blocks of 512, Input in the third", rate, block, 2.5, setup,
                [=] (TapeMachineDSP& d, bool isPlain, size_t pos) {
                    if (pos == at) deckOnly (d);
                    if (pos == later) { setInput (d, isPlain, -9.1f); cleanDeck (d); }
                }, level }, at, later, 0.5, -3.0);
    }
    {   // A host block longer than the settling time: the next block still belongs to it.
        const int block = 4096;
        const size_t at = boundary (1.0, rate, block), later = at + static_cast<size_t> (block);
        read ({ "preset over two blocks of 4096, Input in the second", rate, block, 3.0, setup,
                [=] (TapeMachineDSP& d, bool isPlain, size_t pos) {
                    if (pos == at) deckOnly (d);
                    if (pos == later) { setInput (d, isPlain, -9.1f); cleanDeck (d); }
                }, level }, at, later, 0.5, -3.0);
    }
    {   // 200 ms after the change the window is long closed: a knob moved then is a knob.
        const int block = 64;
        const size_t at = boundary (1.0, rate, block), later = boundary (1.2, rate, block);
        const Script sc { "a knob moved 200 ms after a machine switch", rate, block, 2.5,
                          [] (TapeMachineDSP& d, bool isPlain) { d.setTapeMachine (0); setInput (d, isPlain, 3.0f); d.setAutoComp (! isPlain); },
                          [=] (TapeMachineDSP& d, bool isPlain, size_t pos) {
                              if (pos == at) d.setTapeMachine (1);
                              if (pos == later) { setInput (d, isPlain, 1.0f); d.setReproHf (2.0f); }
                          }, level };
        const Render p = linkedIsPlain (sc);
        const double floorLevel = std::min (p.rms (at, 100.0, 190.0), p.rms (at, 1000.0, 1250.0));
        double worst = 0.0;
        for (int ms = 0; ms < 100; ms += 5)
            worst = std::min (worst, p.rms (later, ms, ms + 5) - floorLevel);
        hold (sc.label(), "level in any 5 ms after the knob moved under the quieter of before and after, dB", worst, -1.5, true);
    }
    {   // A parameter the host moves a little on every block (automation) while bypass is
        // switched off, and while the machine is switched: the path must not be held empty.
        const int block = 64;
        const size_t at = boundary (1.0, rate, block), off = boundary (2.0, rate, block);
        for (const bool viaBypass : { true, false })
        {
            const Script sc { viaBypass ? "bypass off while Input is under automation" : "machine switched while Input is under automation",
                              rate, block, 3.5,
                              [] (TapeMachineDSP& d, bool isPlain) { d.setTapeMachine (0); setInput (d, isPlain, 0.0f); d.setAutoComp (! isPlain); },
                              [=] (TapeMachineDSP& d, bool isPlain, size_t pos) {
                                  setInput (d, isPlain, static_cast<float> (pos) / static_cast<float> (rate));   // 1 dB/s
                                  if (viaBypass && pos == at)  d.setBypass (true);
                                  if (viaBypass && pos == off) d.setBypass (false);
                                  if (! viaBypass && pos == off) d.setTapeMachine (1);
                              }, level };
            const Render p = linkedIsPlain (sc);
            const double reference = viaBypass ? p.rms (at, -250.0, 0.0) : p.rms (off, -250.0, 0.0);
            double worst = 0.0;
            for (int ms = 10; ms < 600; ms += 5)
                worst = std::min (worst, p.rms (off, ms, ms + 5) - reference);
            hold (sc.label(), "level from 10 ms after the event under the level before, dB", worst, -3.0, true);
        }
    }
    {   // After a lone drop of Input nothing is settling: a knob nudged in the next block is a
        // knob. Against the same run without the nudge, the 20 ms after it differ by what a
        // fifth of a dB of reproduce EQ does, not by a path started over.
        const int block = 512;
        const size_t at = boundary (1.0, rate, block), later = at + static_cast<size_t> (block);
        const auto script = [=] (bool withNudge) {
            return Script { "a knob nudged in the block after a lone Input drop", rate, block, 2.5,
                            [] (TapeMachineDSP& d, bool isPlain) { americanMaster (d); setInput (d, isPlain, 2.7f); d.setAutoComp (! isPlain); },
                            [=] (TapeMachineDSP& d, bool isPlain, size_t pos) {
                                if (pos == at) setInput (d, isPlain, -9.3f);
                                if (withNudge && pos == later) d.setReproHf (2.3f);
                            }, level };
        };
        const Render with = linkedIsPlain (script (true)), without = render (script (false), true);
        double diff = 0.0, ref = 0.0;
        for (size_t i = later; i < later + with.at (20.0); ++i)
        {
            diff += (with.left[i] - without.left[i]) * static_cast<double> (with.left[i] - without.left[i]);
            ref += static_cast<double> (without.left[i]) * without.left[i];
        }
        hold (script (true).label(), "difference from the run without the nudge over the 20 ms after it, dB under the signal",
              10.0 * std::log10 (std::max (diff, 1e-30) / std::max (ref, 1e-30)), -20.0);
    }
    {   // A machine switch, then bypass 5 ms later for a second: what was settling does not
        // outlive the passthrough. A knob nudged in the block after the way back is a knob.
        const int block = 64;
        const size_t at = boundary (1.0, rate, block), on = at + 4 * static_cast<size_t> (block);
        const size_t off = boundary (2.0, rate, block), later = off + static_cast<size_t> (block);
        const auto script = [=] (bool withNudge) {
            return Script { "a knob nudged after a bypass that began inside a settling time", rate, block, 3.5,
                            [] (TapeMachineDSP& d, bool isPlain) { d.setTapeMachine (0); setInput (d, isPlain, 3.0f); d.setAutoComp (! isPlain); },
                            [=] (TapeMachineDSP& d, bool isPlain, size_t pos) {
                                if (pos == at)  d.setTapeMachine (1);
                                if (pos == on)  d.setBypass (true);
                                if (pos == off) d.setBypass (false);
                                if (withNudge && pos == later) setInput (d, isPlain, 2.0f);
                            }, level };
        };
        const Render with = linkedIsPlain (script (true)), without = render (script (false), true);
        double diff = 0.0, ref = 0.0;
        for (size_t i = later; i < later + with.at (5.0); ++i)
        {
            diff += (with.left[i] - without.left[i]) * static_cast<double> (with.left[i] - without.left[i]);
            ref += static_cast<double> (without.left[i]) * without.left[i];
        }
        hold (script (true).label(), "difference from the run without the nudge over the 5 ms after it, dB under the signal",
              10.0 * std::log10 (std::max (diff, 1e-30) / std::max (ref, 1e-30)), -15.0);
    }
    {   // Two lone drops 300 ms apart: the hold is 100 ms, so each starts clean.
        const int block = 64;
        const size_t at = boundary (1.0, rate, block), later = boundary (1.3, rate, block);
        const Script sc { "two Input drops of 9 dB, 300 ms apart", rate, block, 2.8,
                          [] (TapeMachineDSP& d, bool isPlain) { americanMaster (d); setInput (d, isPlain, 8.7f); d.setAutoComp (! isPlain); },
                          [=] (TapeMachineDSP& d, bool isPlain, size_t pos) {
                              if (pos == at) setInput (d, isPlain, -0.3f);
                              if (pos == later) setInput (d, isPlain, -9.3f);
                          }, level };
        const Render p = linkedIsPlain (sc);
        const double allowed = std::max (p.peak (later, -100.0, 0.0), p.peak (later, 1000.0, 1250.0));
        hold (sc.label(), "peak in the 250 ms after the second drop over the louder of before and after, dB",
              p.peak (later, 0.0, 250.0) - allowed, 0.5);
    }
}

// A preset with a lot in its second half: a bright American setting to a worn cassette one,
// the deck, the switches and Input in one block (the first eleven of the preset's
// parameters) and bias, the filters, wow, flutter, noise and the reproduce EQ in the next.
void checkSplitWithEverythingLater()
{
    const double rate = 48000.0; const int block = 64;
    const size_t at = boundary (1.0, rate, block), next = at + static_cast<size_t> (block);
    const Script sc {
        "bright deck to worn cassette over two blocks, bias and filters in the second", rate, block, 2.5,
        [] (TapeMachineDSP& d, bool isPlain) {
            d.setTapeMachine (1); d.setTapeSpeed (0); d.setTapeType (1); d.setCalibration (0); d.setHeadWidth (0);
            d.setCrosstalk (false); d.setAutoCal (false); d.setBias (26.0f);
            d.setHighpassHz (20.0f); d.setLowpassHz (19000.0f); d.setWow (5.0f); d.setFlutter (3.0f);
            d.setReproLf (-3.1f); d.setReproLmf (0.3f); d.setReproHf (0.8f); d.setReproSubBell (15.0f);
            setInput (d, isPlain, -10.2f); d.setAutoComp (! isPlain);
        },
        [=] (TapeMachineDSP& d, bool isPlain, size_t pos) {
            if (pos == at)
            {
                d.setTapeMachine (1); d.setTapeSpeed (3); d.setTapeType (2); d.setCalibration (0); d.setHeadWidth (0);
                d.setCrosstalk (true);
                setInput (d, isPlain, 10.9f);
            }
            if (pos == next)
            {
                d.setAutoCal (false); d.setBias (78.0f);
                d.setHighpassHz (34.0f); d.setLowpassHz (10800.0f); d.setLpQ (0.89f); d.setWow (18.0f); d.setFlutter (12.0f);
                d.setReproLf (0.75f); d.setReproLmf (-3.8f); d.setReproHmf (-4.7f); d.setReproHf (-8.3f); d.setReproSubBell (0.0f);
            }
        },
        [] (size_t) { return 0.7f; } };
    const Render p = linkedIsPlain (sc);
    const double allowed = std::max (p.peak (at, -250.0, 0.0), p.peak (at, 1000.0, 1250.0));
    hold (sc.label(), "peak in the 250 ms after the first part over the louder of before and after, dB", p.peak (at, 0.0, 250.0) - allowed, 1.0);
    const double floorLevel = std::min (p.rms (at, -250.0, 0.0), p.rms (at, 1000.0, 1250.0));
    double worst = 0.0;
    for (int ms = 5; ms < 100; ms += 5)
        worst = std::min (worst, p.rms (next, ms, ms + 5) - floorLevel);
    hold (sc.label(), "level from 5 ms after the second part under the quieter of before and after, dB", worst, -3.0, true);
}

// Whatever a preset's second part sets makes it a later part: each setting alone, and a part
// that only turns the sign of an even number of them. (Held as one 32-bit number, the
// settings before and after such a part were the same number: the top bit of a value goes
// through that sum as the top bit, and a second one takes it out again.)
//
// The instrument is a setting the path does not use but the comparison sees: Wow or Flutter
// on the American deck with its Wow & Flutter switch off, or a Noise amount under the one
// that switches the hiss in. Sent along with a part, it makes that part a later part
// whatever else is in it. So a part that is one already renders the same bits with and
// without it, and a part that is not seen renders others.
void checkEverySettingIsALaterPart()
{
    const double rate = 48000.0; const int block = 64;
    const size_t at = boundary (1.0, rate, block), next = at + static_cast<size_t> (block);
    enum Unused { none, wow, flutter, noise };
    const auto run = [=] (Setting part, Unused unused) {
        return render ({ "a second part in the block after a machine switch", rate, block, 1.5,
                         [] (TapeMachineDSP& d, bool) {
                             d.setTapeMachine (0); d.setTapeSpeed (2); d.setTapeType (1); d.setCalibration (1);
                             d.setSignalPath (0); d.setEqStandard (0); d.setHeadWidth (1);
                             d.setBias (50.0f); d.setHighpassHz (30.0f); d.setLowpassHz (15000.0f); d.setLpQ (0.707f);
                             d.setNoiseAmount (0.0f); d.setWow (0.0f); d.setFlutter (0.0f);
                             d.setReproLf (3.0f); d.setReproLmf (2.0f); d.setReproHmf (1.5f); d.setReproHf (2.5f);
                             d.setReproSubBell (0.0f); d.setLevelHmfTrim (0.0f); d.setLevelHfTrim (0.0f);
                             d.setProgHmfTrim (0.0f); d.setProgHfTrim (0.0f); d.setProgLfTrim (0.0f);
                             d.setAutoCal (false); d.setCrosstalk (true); d.setWowFlutterEnabled (false); d.setTransformer (true);
                             d.setInputGainDb (3.0f); d.setOutputGainDb (-3.0f); d.setAutoComp (false);
                         },
                         [=] (TapeMachineDSP& d, bool, size_t pos) {
                             if (pos == at) d.setTapeMachine (1);
                             if (pos != next) return;
                             part (d);
                             if (unused == wow)     d.setWow (0.5f);
                             if (unused == flutter) d.setFlutter (0.5f);
                             if (unused == noise)   d.setNoiseAmount (0.02f);
                         },
                         [] (size_t) { return 0.7f; } }, true);
    };
    // The first sample at which two renders differ, or their length.
    const auto firstDifference = [] (const Render& a, const Render& b) {
        for (size_t i = 0; i < a.left.size(); ++i)
            if (std::memcmp (&a.left[i], &b.left[i], sizeof (float)) != 0
                || std::memcmp (&a.right[i], &b.right[i], sizeof (float)) != 0)
                return i;
        return a.left.size();
    };
    const auto isALaterPart = [&] (const char* name, Setting part, Unused unused = wow) {
        const Render with = run (part, unused), without = run (part, none);
        const bool ok = firstDifference (with, without) == with.left.size();
        if (! ok) ++failures;
        if (printValues || ! ok)
            std::printf ("%s %s in the block after a machine switch: %s\n", ok ? "  ok" : "FAIL", name,
                         ok ? "a later part (the bits of the same part sent with a setting the path does not use)"
                            : "not taken as a later part (other bits than the same part sent with a setting the path does not use)");
    };
    const char* const what = "a second part in the block after a machine switch";
    const Setting nothing = [] (TapeMachineDSP&) {};
    const Render plain = run (nothing, none);
    // Finite and not silent from the second part on: two renders with the same NaN in the
    // same place have the same bits.
    size_t notFinite = 0;
    for (size_t i = 0; i < plain.left.size(); ++i)
        notFinite += ! (std::isfinite (plain.left[i]) && std::isfinite (plain.right[i]));
    hold (what, "non-finite samples in the render", static_cast<double> (notFinite), 0.0);
    hold (what, "render peak from the second part on, dBFS (it must not be silent)", plain.peak (next, 0.0, 400.0), -40.0, true);
    // The instrument itself. Alone it starts the path over, in the block it arrives in, and
    // that is all it does: the three of them alone render the same bits.
    const Render wowAlone = run (nothing, wow);
    for (const Unused unused : { wow, flutter, noise })
    {
        const char* const name = unused == wow ? "Wow" : unused == flutter ? "Flutter" : "Noise";
        const Render alone = run (nothing, unused);
        const size_t differs = firstDifference (alone, plain);
        const bool starts = differs >= next && differs < next + static_cast<size_t> (block);
        if (! starts) ++failures;
        if (printValues || ! starts)
            std::printf ("%s the unused %s alone in the block after a machine switch: first other sample at %zu (the block is %zu to %zu)\n",
                         starts ? "  ok" : "FAIL", name, differs, next, next + static_cast<size_t> (block));
        if (unused == wow) continue;
        const bool nothingElse = firstDifference (alone, wowAlone) == alone.left.size();
        if (! nothingElse) ++failures;
        if (printValues || ! nothingElse)
            std::printf ("%s the unused %s alone in the block after a machine switch: %s\n", nothingElse ? "  ok" : "FAIL", name,
                         nothingElse ? "the bits of the unused Wow alone" : "other bits than the unused Wow alone (the path uses it)");
    }
    // Each setting alone. (Machine, speed and calibration are a clean start of their own.)
    isALaterPart ("tape type",             [] (TapeMachineDSP& d) { d.setTapeType (3); });
    isALaterPart ("EQ standard",           [] (TapeMachineDSP& d) { d.setEqStandard (1); });
    isALaterPart ("head width",            [] (TapeMachineDSP& d) { d.setHeadWidth (2); });
    isALaterPart ("signal path",           [] (TapeMachineDSP& d) { d.setSignalPath (2); });
    isALaterPart ("Input 1 dB down",       [] (TapeMachineDSP& d) { d.setInputGainDb (2.0f); });
    isALaterPart ("bias",                  [] (TapeMachineDSP& d) { d.setBias (60.0f); });
    isALaterPart ("highpass",              [] (TapeMachineDSP& d) { d.setHighpassHz (40.0f); });
    isALaterPart ("lowpass",               [] (TapeMachineDSP& d) { d.setLowpassHz (12000.0f); });
    isALaterPart ("lowpass Q",             [] (TapeMachineDSP& d) { d.setLpQ (0.9f); });
    isALaterPart ("Noise",                 [] (TapeMachineDSP& d) { d.setNoiseAmount (0.03f); });
    isALaterPart ("Wow",                   [] (TapeMachineDSP& d) { d.setWow (0.7f); }, flutter);
    isALaterPart ("Flutter",               [] (TapeMachineDSP& d) { d.setFlutter (0.7f); });
    isALaterPart ("reproduce EQ, low",     [] (TapeMachineDSP& d) { d.setReproLf (1.0f); });
    isALaterPart ("reproduce EQ, low mid", [] (TapeMachineDSP& d) { d.setReproLmf (1.0f); });
    isALaterPart ("reproduce EQ, high mid", [] (TapeMachineDSP& d) { d.setReproHmf (1.0f); });
    isALaterPart ("reproduce EQ, high",    [] (TapeMachineDSP& d) { d.setReproHf (1.0f); });
    isALaterPart ("reproduce EQ, sub bell", [] (TapeMachineDSP& d) { d.setReproSubBell (2.0f); });
    isALaterPart ("level trim, high mid",  [] (TapeMachineDSP& d) { d.setLevelHmfTrim (1.0f); });
    isALaterPart ("level trim, high",      [] (TapeMachineDSP& d) { d.setLevelHfTrim (1.0f); });
    isALaterPart ("programme trim, high mid", [] (TapeMachineDSP& d) { d.setProgHmfTrim (1.0f); });
    isALaterPart ("programme trim, high",  [] (TapeMachineDSP& d) { d.setProgHfTrim (1.0f); });
    isALaterPart ("programme trim, low",   [] (TapeMachineDSP& d) { d.setProgLfTrim (1.0f); });
    isALaterPart ("auto calibration",      [] (TapeMachineDSP& d) { d.setAutoCal (true); });
    isALaterPart ("crosstalk switch",      [] (TapeMachineDSP& d) { d.setCrosstalk (false); });
    isALaterPart ("Wow & Flutter switch",  [] (TapeMachineDSP& d) { d.setWowFlutterEnabled (true); }, noise);
    isALaterPart ("transformer switch",    [] (TapeMachineDSP& d) { d.setTransformer (false); });
    // Signs turned together.
    isALaterPart ("one sign turned",       [] (TapeMachineDSP& d) { d.setReproLf (-3.0f); });
    isALaterPart ("two signs turned together", [] (TapeMachineDSP& d) { d.setReproLf (-3.0f); d.setReproLmf (-2.0f); });
    isALaterPart ("two other signs turned together", [] (TapeMachineDSP& d) { d.setReproHmf (-1.5f); d.setReproHf (-2.5f); });
    isALaterPart ("four signs turned together", [] (TapeMachineDSP& d) {
        d.setReproLf (-3.0f); d.setReproLmf (-2.0f); d.setReproHmf (-1.5f); d.setReproHf (-2.5f); });
}

// The stored Output is ignored while the link is on, inside a settling time too: two linked
// instances, one of which is sent a new Output in the block after a machine switch.
void checkStoredOutputInsideTheWindow()
{
    const double rate = 48000.0; const int block = 64;
    const size_t at = boundary (1.0, rate, block), next = at + static_cast<size_t> (block);
    const auto script = [=] (bool withOutput) {
        return Script { "a stored Output sent in the block after a machine switch, linked", rate, block, 2.0,
                        [] (TapeMachineDSP& d, bool) { d.setTapeMachine (0); d.setInputGainDb (6.0f); d.setAutoComp (true); },
                        [=] (TapeMachineDSP& d, bool, size_t pos) {
                            if (pos == at) d.setTapeMachine (1);
                            if (withOutput && pos == next) d.setOutputGainDb (-7.0f);
                        },
                        [] (size_t) { return 0.25f; } };
    };
    const Render a = render (script (false), false), b = render (script (true), false);
    size_t differing = 0;
    for (size_t i = 0; i < a.left.size(); ++i)
        differing += std::memcmp (&a.left[i], &b.left[i], sizeof (float)) != 0 || std::memcmp (&a.right[i], &b.right[i], sizeof (float)) != 0;
    hold (script (true).label(), "samples that differ from the render without it", static_cast<double> (differing), 0.0);
}

// Bypass for a second in steady quiet treble, which is how bypass is used to compare. The
// tape's level-dependent top end is where the level followers show: started over at neutral
// they leave the first 50 ms several dB over; they start at their targets instead.
void checkBypassInQuietTreble (Setting setting, float inputDb, const char* name)
{
    const double rate = 48000.0; const int block = 64;
    const size_t on = boundary (1.0, rate, block), off = boundary (2.0, rate, block);
    Script sc {
        name, rate, block, 3.5,
        [=] (TapeMachineDSP& d, bool isPlain) { setting (d); setInput (d, isPlain, inputDb); d.setAutoComp (! isPlain); },
        [=] (TapeMachineDSP& d, bool, size_t pos) {
            if (pos == on)  d.setBypass (true);
            if (pos == off) d.setBypass (false);
        },
        [] (size_t) { return 0.02f; } };
    sc.programme = trebleProgramme;
    const Render p = linkedIsPlain (sc);
    const double settled = p.rms (off, 1000.0, 1250.0);
    double highest = -1.0e9, lowest = 0.0;
    for (int ms = 5; ms < 200; ms += 5)
    {
        highest = std::max (highest, p.rms (off, ms, ms + 10) - settled);
        lowest = std::min (lowest, p.rms (off, ms, ms + 10) - settled);
    }
    hold (sc.label(), "highest 10 ms of the 200 ms after the exit over the settled level, dB", highest, 1.0);
    hold (sc.label(), "lowest 10 ms of the 200 ms after the exit under the settled level, dB", lowest, -1.0, true);
}

// One non-finite input sample, then a change 100 ms later: the clean start must leave
// nothing of it behind, and that includes what it runs out.
void checkAfterANonFiniteSample (float bad, const char* name)
{
    const double rate = 48000.0; const int block = 64;
    const size_t at = boundary (1.0, rate, block), badAt = at - static_cast<size_t> (0.1 * rate) + 7;
    const Script sc {
        name, rate, block, 2.0,
        [] (TapeMachineDSP& d, bool isPlain) { hotBus (d); setInput (d, isPlain, 6.0f); d.setAutoComp (! isPlain); },
        [=] (TapeMachineDSP& d, bool, size_t pos) { if (pos == at) d.setCalibration (3); },
        [=] (size_t n) { return n == badAt ? bad : 0.25f; } };
    const Render p = render (sc, true), l = render (sc, false);
    size_t notFinite = 0;
    for (size_t i = at + p.at (20.0); i < p.left.size(); ++i)
        notFinite += ! (std::isfinite (p.left[i]) && std::isfinite (p.right[i]) && std::isfinite (l.left[i]) && std::isfinite (l.right[i]));
    hold (sc.label(), "non-finite output samples from 20 ms after the change", static_cast<double> (notFinite), 0.0);
    hold (sc.label(), "peak from 20 ms after the change, dBFS (programme, not silence and not a stuck value)",
          p.peak (at, 20.0, 900.0), -30.0, true);
    hold (sc.label(), "peak from 20 ms after the change, dBFS", p.peak (at, 20.0, 900.0), 0.0);
    // And it plays as if the sample had never been there: the same run without it.
    Script clean = sc;
    clean.level = [] (size_t) { return 0.25f; };
    const Render reference = render (clean, true);
    hold (sc.label(), "level half a second after the change against the run without the sample, dB (either way)",
          std::abs (p.rms (at, 500.0, 900.0) - reference.rms (at, 500.0, 900.0)), 0.1);
}

// The Swiss deck has no 3.75 IPS: set to it, it is the deck at 15 IPS, sample for sample.
// Held from prepare() on and through a preset-sized change with the speed kept, and for a
// switch from 15 to 3.75 IPS in running programme, which is then no event at all.
void checkSwissSlowSpeedIsFifteen()
{
    const double rate = 48000.0; const int block = 64;
    const size_t at = boundary (1.0, rate, block);
    const auto differing = [] (const Render& a, const Render& b) {
        size_t n = 0;
        for (size_t i = 0; i < a.left.size(); ++i)
            n += std::memcmp (&a.left[i], &b.left[i], sizeof (float)) != 0 || std::memcmp (&a.right[i], &b.right[i], sizeof (float)) != 0;
        return static_cast<double> (n);
    };
    {
        const auto script = [=] (int speed) {
            return Script { "Swiss deck at 3.75 IPS, through a preset-sized change", rate, block, 2.0,
                            [=] (TapeMachineDSP& d, bool) { d.setTapeMachine (0); d.setTapeSpeed (speed); setInput (d, true, 6.0f); },
                            [=] (TapeMachineDSP& d, bool, size_t pos) { if (pos == at) { hotBus (d); d.setTapeSpeed (speed); } },
                            [] (size_t) { return 0.25f; } };
        };
        const Render slow = render (script (3), true), fifteen = render (script (1), true);
        hold (script (3).label(), "samples that differ from the same run at 15 IPS", differing (slow, fifteen), 0.0);
        hold (script (3).label(), "render peak, dBFS (it must not be silent)", slow.peak (0, 0.0, 2000.0), -40.0, true);
    }
    {
        const auto script = [=] (bool switched) {
            return Script { "Swiss deck switched from 15 to 3.75 IPS", rate, block, 2.0,
                            [] (TapeMachineDSP& d, bool) { hotBus (d); setInput (d, true, 6.0f); },
                            [=] (TapeMachineDSP& d, bool, size_t pos) { if (switched && pos == at) d.setTapeSpeed (3); },
                            [] (size_t) { return 0.25f; } };
        };
        const Render switched = render (script (true), true), left = render (script (false), true);
        hold (script (true).label(), "samples that differ from the run without the switch", differing (switched, left), 0.0);
        hold (script (true).label(), "render peak, dBFS (it must not be silent)", switched.peak (0, 0.0, 2000.0), -40.0, true);
    }
}

// A tone through a calibration switch. What runs out of the old signal has no net area, so
// nothing is left under the tone: the mean of the 20 ms after the change stays far below the
// tone.
// That mean has a second source, which is not a thump: the tone itself, cut and brought back
// in, is no longer whole cycles in the window, and the part cycles have an area of their own.
// It is a sinusoid in the tone's phase at the switch and falls by 6 dB per octave of the
// tone. At 1 kHz it is about as large as the bound: -44.9 dB at the instant read here,
// -40.9 and -38.1 dB one and two blocks later, and over the bound at 22 of the 48 instants
// of a cycle. The 1 kHz reading therefore holds the instant it is taken at, and a change
// that moves the output by a few samples can turn it red without a thump. It stays all the
// same: it reads a run-out with a tenth of the area of a one-sided one (-37.1 dB), and with
// the 5 kHz reading below a leftover area from 6 % of a one-sided one in one sign and from
// 8 % in the other is red in one of the two.
// On a 5 kHz tone the tone's own part is small (-48.8 dB at the worst of three instants a
// block apart, -48.5 dB over all 48), so the bound can sit closer, at -45 dB, and holds at
// every instant: a one-sided run-out reads -23.4, -39.7 and -21.6 dB, one with a tenth of
// the area -42.8, -53.0 and -40.9 dB. Three instants because the area scales with the last
// value before the cut, which is near zero at one of them.
void checkNoThump (Programme programme = toneProgramme, int blocksOn = 0, double bound = -40.0)
{
    const double rate = 48000.0; const int block = 64;
    const size_t at = boundary (1.0, rate, block) + static_cast<size_t> (blocksOn) * static_cast<size_t> (block);
    char name[96];
    const char* tone = programme == toneProgramme ? "1 kHz" : programme == highToneProgramme ? "5 kHz" : "?";
    if (blocksOn == 0) std::snprintf (name, sizeof (name), "%s tone through a calibration switch", tone);
    else               std::snprintf (name, sizeof (name), "%s tone through a calibration switch, %d blocks on", tone, blocksOn);
    Script sc {
        name, rate, block, 2.0,
        [] (TapeMachineDSP& d, bool isPlain) { d.setTapeMachine (0); d.setCalibration (0); setInput (d, isPlain, 0.0f); d.setAutoComp (! isPlain); },
        [=] (TapeMachineDSP& d, bool, size_t pos) { if (pos == at) d.setCalibration (1); },
        [] (size_t) { return 0.5f; } };
    sc.programme = programme;
    const Render p = linkedIsPlain (sc);
    double sum = 0.0;
    const size_t n = p.at (20.0);
    for (size_t i = at; i < at + n; ++i)
        sum += p.left[i];
    hold (sc.label(), "mean of the 20 ms after the change against the tone's level, dB",
          toDb (std::abs (sum / static_cast<double> (n))) - p.rms (at, 500.0, 750.0), bound);
}

// The first block after prepare() or reset() is not a clean start: both store the settings
// the block will find. A clean start there would bring the input in over 2 ms, so the first
// cycle of a 1 kHz tone that comes out is read against a later one: -2.8 dB as it is (the
// path's own onset), -15.7 dB with the input brought in.
void checkFirstBlockIsNotAStart()
{
    const double rate = 48000.0; const int block = 64;
    const size_t again = boundary (0.5, rate, block);
    for (const bool afterReset : { false, true })
    {
        Script sc {
            afterReset ? "first block after reset()" : "first block after prepare()", rate, block, 1.0,
            [] (TapeMachineDSP& d, bool isPlain) { hotBus (d); setInput (d, isPlain, 6.0f); d.setAutoComp (! isPlain); },
            [=] (TapeMachineDSP& d, bool, size_t pos) { if (afterReset && pos == again) d.reset(); },
            [] (size_t) { return 0.25f; } };
        sc.programme = toneProgramme;
        const Render p = linkedIsPlain (sc);
        // The first sample that is not silence is where the tone comes out (the path's latency).
        const size_t from = afterReset ? again : 0;
        size_t onset = from;
        while (onset < p.left.size() && std::abs (p.left[onset]) < 1.0e-6f) ++onset;
        // Found, and within the path's latency: with no onset the two windows below are empty.
        hold (sc.label(), "samples of silence before the tone comes out", static_cast<double> (onset - from), 0.005 * rate);
        hold (sc.label(), "first 1 ms that comes out against the 1 ms from 20 ms on, dB", p.rms (onset, 0.0, 1.0) - p.rms (onset, 20.0, 21.0), -9.0, true);
    }
}

// reset() and a second prepare() in the middle of programme: the linked render is still
// the plain one. (What each does to the audio is not this test's business.)
void checkResetAndPrepare()
{
    const double rate = 48000.0; const int block = 64;
    const size_t first = boundary (0.5, rate, block), second = boundary (1.0, rate, block);
    const Script sc {
        "reset() and prepare() again in running programme", rate, block, 1.5,
        [] (TapeMachineDSP& d, bool isPlain) { hotBus (d); setInput (d, isPlain, 6.0f); d.setAutoComp (! isPlain); },
        [=] (TapeMachineDSP& d, bool, size_t pos) {
            if (pos == first)  d.reset();
            if (pos == second) d.prepare (rate, block);
        },
        [] (size_t) { return 0.25f; } };
    linkedIsPlain (sc);
}

// Bypass or Thru switched on in loud programme and off again after it dropped 40 dB. The
// path's memory is the loud programme; none of it may come out on top of the quiet one.
void checkBackFromPassthrough (bool thru, bool drop, double rate, int block, int laterBlocks = 0,
                               Programme programme = chordProgramme, Setting setting = hotBus, float inputDb = 6.0f,
                               double maxOver = 1.0)
{
    const size_t on = boundary (1.0, rate, block), off = boundary (2.0, rate, block) + static_cast<size_t> (laterBlocks * block);
    const size_t quietFrom = on + static_cast<size_t> (0.3 * rate);
    std::string name = thru ? "back from Thru" : "back from bypass";
    name += drop ? " after the programme dropped 40 dB" : " in steady programme";
    if (programme == trebleProgramme) name += ", treble";
    if (programme == toneProgramme) name += ", 1 kHz tone";
    Script sc {
        name, rate, block, 3.5,
        [=] (TapeMachineDSP& d, bool isPlain) { setting (d); setInput (d, isPlain, inputDb); d.setAutoComp (! isPlain); },
        [=] (TapeMachineDSP& d, bool, size_t pos) {
            if (pos == on)  { if (thru) d.setSignalPath (3); else d.setBypass (true); }
            if (pos == off) { if (thru) d.setSignalPath (0); else d.setBypass (false); }
        },
        [=] (size_t n) { return drop && n >= quietFrom ? 0.007f : 0.7f; } };
    sc.programme = programme;
    const Render p = linkedIsPlain (sc);
    const double settled = p.peak (off, 1000.0, 1250.0);
    if (programme == toneProgramme)
    {
        // What runs out of the dry signal has no net area either.
        double sum = 0.0;
        const size_t n = p.at (20.0);
        for (size_t i = off; i < off + n; ++i)
            sum += p.left[i];
        hold (sc.label(), "mean of the 20 ms after the event against the tone's level, dB",
              toDb (std::abs (sum / static_cast<double> (n))) - p.rms (off, 1000.0, 1250.0), -30.0);
    }
    // Louder than both what was playing (the dry signal, which is what runs out) and what settles.
    hold (sc.label(), "peak in the 250 ms after the event over the louder of the dry signal before and the settled peak, dB",
          p.peak (off, 0.0, 250.0) - std::max (settled, p.peak (off, -250.0, 0.0)), maxOver);
    double worst = 0.0;
    for (int ms = 10; ms < 300; ms += 5)
        worst = std::min (worst, p.rms (off, ms, ms + 5) - p.rms (off, 1000.0, 1250.0));
    hold (sc.label(), "level from 10 ms after the event under the settled level, dB", worst, -3.0, true);
    // Against the dry signal just before the exit and the settled one after it, not against
    // the loud processed signal from before the passthrough.
    hold (sc.label(), "largest sample jump in the 5 ms after the event over the largest just before and after, dB",
          p.jump (off, 0.0, 5.0) - std::max (p.jump (off, -250.0, 0.0), p.jump (off, 1000.0, 1250.0)), 3.0);
}

// Knob gestures run on the smoothers and leave no dip: a 2 dB step, a 4 dB drop, and a
// full sweep of Input at a large host block, up and down, at 4 dB per block. A drop of more
// than 6 dB in one block is the one Input move that starts clean (it would overshoot).
// The latency reported is the path's, on every signal path and with wow and flutter on or
// off. It counts what is late by a fixed number of samples (the oversampling filters, the
// two stages inside the core, and the wow and flutter line, which is in the path at the
// delay it has with nothing modulating it, whether anything modulates it or not), and the
// 0.104 ms by which the path's own filters put the programme later still. The Input path
// leaves the tape out and is delayed to be as late as the paths that play it. So a track
// mixed with its own input delayed by the latency (a parallel track the host compensates)
// is as much in step as one delay can make it. Held two ways:
//   - the figure itself at every rate from 44.1 to 192 kHz, on every signal path;
//   - by phase, tone by tone from 100 Hz to 16 kHz at 44.1, 48, 88.2, 96 and 192 kHz, on the
//     Repro path with wow and flutter at 0 and at the plugin's defaults and on the Input
//     path: no tone is more than 120 degrees from the input delayed by the reported latency
//     at 44.1, 48 and 96 kHz (6 dB down in an equal mix; the path is not a pure delay, so no
//     delay brings that to zero), and none more than 125 at 88.2 and 192 kHz (it reads 122
//     on the American deck's Input path at 88.2 kHz, and up to 115 elsewhere). At 44.1 and
//     48 kHz the delay for which the largest error is least is the reported one, to the
//     sample. Above that the two decks' own best delays are one to two samples apart and
//     one latency serves both (at 192 kHz the Swiss deck reads 114 where its best delay
//     would read 84). With wow and flutter at the defaults the reading moves with the wow:
//     112 here at 192 kHz on the Swiss deck, 118 over a second;
//   - at 44.1 and 48 kHz, by the lag at which the output correlates most with the input on
//     white noise: the reported latency, to the sample. (Not above that: white noise is
//     then mostly above 20 kHz, where the path is earlier, and the lag reads up to 7 samples
//     short at 96 kHz. And it is the weaker of the two holds: on the American deck that
//     peak is 4 % over the next one, two samples on. It catches a shift of one sample; the
//     phase carries the claim.)
//   - the Input path passes 100 Hz, 1 kHz and 10 kHz at one level, to 0.25 dB: what it
//     delays is the signal the tape block is given, not another one. On the Swiss deck
//     that is the level they come in at, to 0.5 dB; the American deck's Input path is
//     0.9 dB under it at every tone, as it was.
// Known delta, held as what it is: the American deck at 3.75 IPS is 1 to 3 samples later
// than the latency (one latency for every speed): 148.6 degrees out near 5.8 kHz with wow
// and flutter at 0, and up to 153 at the defaults, where the reading moves with the wow.
// And switched to in running programme, the Input path has the programme at once, and so
// has wow and flutter turned up from 0: no hole the length of what they are late by.
struct PathPhase { int reported = 0; double atReported = 0.0; int least = 0; };
PathPhase pathPhase (double rate, int machine, int speed, int signalPath, bool wowAndFlutter)
{
    const int block = 64, tones = 16;
    const double twoPi = 6.283185307179586;
    const size_t settle = static_cast<size_t> (0.3 * rate) / 64 * 64, total = 2 * settle;
    std::vector<double> freq, phase;
    PathPhase r;
    for (int k = 0; k < tones; ++k)
    {
        const double f = 100.0 * std::pow (160.0, static_cast<double> (k) / (tones - 1));
        TapeMachineDSP d;
        d.setTapeMachine (machine); d.setSignalPath (signalPath); d.setNoiseAmount (0.0f);
        if (speed >= 0) d.setTapeSpeed (speed);
        if (! wowAndFlutter) { d.setWow (0.0f); d.setFlutter (0.0f); }
        d.prepare (rate, block);
        r.reported = d.latencySamples();
        std::vector<float> in (64), out (64), right (64);
        double re = 0.0, im = 0.0;
        for (size_t pos = 0; pos < total; pos += 64)
        {
            for (size_t i = 0; i < 64; ++i) in[i] = static_cast<float> (0.126 * std::sin (twoPi * f * static_cast<double> (pos + i) / rate));
            const float* ins[2] = { in.data(), in.data() };
            float* outs[2] = { out.data(), right.data() };
            d.processBlock (ins, outs, 2, block);
            if (pos < settle) continue;
            for (size_t i = 0; i < 64; ++i)
            {
                const double t = twoPi * f * static_cast<double> (pos + i) / rate;
                re += out[i] * std::sin (t);
                im += out[i] * std::cos (t);
            }
        }
        freq.push_back (f);
        phase.push_back (std::atan2 (im, re));
        // A path that puts out something other than numbers has no phase: that is the worst
        // reading there is, and must not pass as none (std::max lets a NaN through). Nor has
        // a path that puts out no tone (atan2 (0, 0) reads 0): under -120 dB of the tone put
        // in, the reading is the worst too (found by the automated review).
        const double tonePutIn = 0.5 * 0.126 * static_cast<double> (total - settle);
        if (! std::isfinite (re) || ! std::isfinite (im) || std::hypot (re, im) < 1.0e-6 * tonePutIn)
        {
            r.atReported = 360.0;
            r.least = r.reported + 1000;
            return r;
        }
    }
    // The output lags by -phase; the input delayed by D samples lags by 2 pi f D / rate.
    const auto largestError = [&] (int delay) {
        double worst = 0.0;
        for (size_t k = 0; k < freq.size(); ++k)
            worst = std::max (worst, std::abs (std::remainder (phase[k] + twoPi * freq[k] * static_cast<double> (delay) / rate, twoPi)));
        return worst * 360.0 / twoPi;
    };
    r.atReported = largestError (r.reported);
    double least = 1.0e9;
    for (int delay = r.reported - 20; delay <= r.reported + 20; ++delay)
        if (largestError (delay) < least) { least = largestError (delay); r.least = delay; }
    return r;
}

void checkLatencyIsThePaths()
{
    struct Row { const char* name; int signalPath; bool wowAndFlutter; };
    const Row rows[] = { { "Repro path, wow and flutter at 0", 0, false }, { "Repro path, wow and flutter at the defaults", 0, true }, { "Input path", 2, true } };
    {   // The figure: the samples the path is late by and 0.104 ms, to the nearest sample.
        struct Rate { double rate; int latency; };
        for (const Rate& r : { Rate { 44100.0, 87 }, Rate { 48000.0, 87 }, Rate { 88200.0, 91 }, Rate { 96000.0, 92 }, Rate { 176400.0, 100 }, Rate { 192000.0, 102 } })
            for (const int machine : { 0, 1 })
                for (const int signalPath : { 0, 1, 2 })
                    for (const bool wowAndFlutter : { false, true })
                    {
                        TapeMachineDSP d;
                        d.setTapeMachine (machine); d.setSignalPath (signalPath);
                        if (! wowAndFlutter) { d.setWow (0.0f); d.setFlutter (0.0f); }
                        d.prepare (r.rate, 64);
                        char what[128];
                        std::snprintf (what, sizeof (what), "the latency, %s deck, %.0f Hz, signal path %d, wow and flutter %s", machine == 0 ? "Swiss" : "American", r.rate, signalPath, wowAndFlutter ? "at the defaults" : "at 0");
                        hold (what, "samples reported, from the figure for the rate", std::abs (d.latencySamples() - r.latency), 0.0);
                    }
    }
    for (const double rate : { 44100.0, 48000.0, 88200.0, 96000.0, 192000.0 })
        for (const int machine : { 0, 1 })
        {
            for (const Row& row : rows)
            {
                const PathPhase p = pathPhase (rate, machine, -1, row.signalPath, row.wowAndFlutter);
                char what[128];
                std::snprintf (what, sizeof (what), "the latency, %s deck, %.0f Hz, %s", machine == 0 ? "Swiss" : "American", rate, row.name);
                const bool measuredFor = rate == 44100.0 || rate == 48000.0 || rate == 96000.0;
                hold (what, "largest phase error from 100 Hz to 16 kHz against the input delayed by the reported latency, degrees", p.atReported, measuredFor ? 120.0 : 125.0);
                if (rate < 50000.0)
                    hold (what, "the delay with the least such error, samples from the reported latency", std::abs (p.least - p.reported), 0.0);
            }
            if (rate > 50000.0) continue;
            const int block = 64;
            const size_t total = static_cast<size_t> (rate) / 64 * 64, skip = total / 4;
            std::vector<float> in (total);
            uint32_t seed = 20261129u;
            for (float& v : in) { seed = seed * 1664525u + 1013904223u; v = 0.1f * (static_cast<float> (seed >> 8) / 8388608.0f - 1.0f); }
            int reported = 0;
            const auto lagOf = [&] (int signalPath, bool wowAndFlutter) {
                TapeMachineDSP d;
                d.setTapeMachine (machine); d.setSignalPath (signalPath); d.setNoiseAmount (0.0f);
                if (! wowAndFlutter) { d.setWow (0.0f); d.setFlutter (0.0f); }
                d.prepare (rate, block);
                reported = d.latencySamples();
                std::vector<float> out (total), right (64);
                for (size_t pos = 0; pos < total; pos += 64)
                {
                    const float* ins[2] = { in.data() + pos, in.data() + pos };
                    float* outs[2] = { out.data() + pos, right.data() };
                    d.processBlock (ins, outs, 2, block);
                }
                int best = -1; double most = -1.0e30;
                // Every lag tried stays inside the input, whatever is reported (a report past it
                // would read before the input's start: found by the automated review).
                const int lagMost = std::min (3 * std::max (reported, 0), static_cast<int> (skip));
                for (int lag = 0; lag <= lagMost; ++lag)
                {
                    double xy = 0.0;
                    for (size_t i = skip; i < total; ++i) xy += static_cast<double> (in[i - static_cast<size_t> (lag)]) * out[i];
                    if (xy > most) { most = xy; best = lag; }
                }
                return best;
            };
            for (const Row& row : rows)
            {
                const int lag = lagOf (row.signalPath, row.wowAndFlutter);
                char what[128];
                std::snprintf (what, sizeof (what), "the latency, %s deck, %.0f Hz, %s", machine == 0 ? "Swiss" : "American", rate, row.name);
                hold (what, "lag of the largest correlation with the input on white noise, samples from the reported latency", std::abs (lag - reported), 0.0);
            }
        }
    for (const bool wowAndFlutter : { false, true })
    {   // The known delta.
        const PathPhase p = pathPhase (48000.0, 1, 3, 0, wowAndFlutter);
        const char* what = wowAndFlutter ? "the latency, American deck at 3.75 IPS, 48000 Hz, wow and flutter at the defaults" : "the latency, American deck at 3.75 IPS, 48000 Hz, wow and flutter at 0";
        hold (what, "largest phase error against the input delayed by the reported latency, degrees", p.atReported, 155.0);
        hold (what, "the delay with the least such error, samples over the reported latency", p.least - p.reported, 3.0);
        hold (what, "the same, at least", p.least - p.reported, 1.0, true);
    }
    for (const int machine : { 0, 1 })
    {   // The Input path's level, tone by tone.
        const double rate = 48000.0; const int block = 64;
        double level[3] = { 0.0, 0.0, 0.0 };
        const double tones[3] = { 100.0, 1000.0, 10000.0 };
        for (int k = 0; k < 3; ++k)
        {
            TapeMachineDSP d;
            d.setTapeMachine (machine); d.setSignalPath (2); d.setNoiseAmount (0.0f);
            d.prepare (rate, block);
            std::vector<float> in (64), outL (64), outR (64);
            double sumIn = 0.0, sumOut = 0.0;
            for (size_t pos = 0; pos < 48000; pos += 64)
            {
                for (size_t i = 0; i < 64; ++i) in[i] = static_cast<float> (0.1 * std::sin (6.283185307179586 * tones[k] * static_cast<double> (pos + i) / rate));
                const float* ins[2] = { in.data(), in.data() };
                float* outs[2] = { outL.data(), outR.data() };
                d.processBlock (ins, outs, 2, block);
                if (pos < 24000) continue;
                for (size_t i = 0; i < 64; ++i) { sumIn += static_cast<double> (in[i]) * in[i]; sumOut += static_cast<double> (outL[i]) * outL[i]; }
            }
            level[k] = 10.0 * std::log10 (std::max (sumOut, 1.0e-30) / std::max (sumIn, 1.0e-30));
        }
        for (int k = 0; k < 3; ++k)
        {
            char reading[96];
            std::snprintf (reading, sizeof (reading), "level of a %.0f Hz tone out of the Input path against its level in, dB", tones[k]);
            const char* what = machine == 0 ? "the Input path's level, Swiss deck" : "the Input path's level, American deck";
            hold (what, reading, level[k], machine == 0 ? 0.5 : 0.0);
            hold (what, reading, level[k], machine == 0 ? -0.5 : -1.5, true);
            hold (what, "the same against the 1 kHz tone's, dB (the path is flat)", std::abs (level[k] - level[1]), 0.25);
        }
    }
    for (const double rate : { 48000.0, 96000.0 })
    {   // The line with nothing to modulate is a delay and nothing else, also where its
        // buffer comes round (every 0.1 s at 48 kHz): a quiet 1 kHz tone comes out as a
        // tone, with no jump from one sample to the next beyond what a sine of its level
        // makes (2 pi f / rate of its peak).
        const int block = 64;
        TapeMachineDSP d;
        d.setTapeMachine (0); d.setWow (0.0f); d.setFlutter (0.0f); d.setNoiseAmount (0.0f);
        d.prepare (rate, block);
        std::vector<float> in (64), outL (64), outR (64);
        double sum = 0.0, jump = 0.0; float last = 0.0f; size_t counted = 0;
        const size_t total = static_cast<size_t> (rate) / 64 * 64;
        for (size_t pos = 0; pos < total; pos += 64)
        {
            for (size_t i = 0; i < 64; ++i) in[i] = static_cast<float> (0.03 * std::sin (6.283185307179586 * 1000.0 * static_cast<double> (pos + i) / rate));
            const float* ins[2] = { in.data(), in.data() };
            float* outs[2] = { outL.data(), outR.data() };
            d.processBlock (ins, outs, 2, block);
            for (size_t i = 0; i < 64; ++i)
            {
                if (pos >= total / 4) { sum += static_cast<double> (outL[i]) * outL[i]; jump = std::max (jump, static_cast<double> (std::abs (outL[i] - last))); ++counted; }
                last = outL[i];
            }
        }
        const double peak = std::sqrt (2.0 * sum / static_cast<double> (counted));
        char what[96];
        std::snprintf (what, sizeof (what), "a 1 kHz tone through the line with nothing to modulate, %.0f Hz", rate);
        hold (what, "largest jump from one sample to the next, over a sine's of the output's level", jump / (peak * 6.283185307179586 * 1000.0 / rate), 1.1);
        hold (what, "the output's level, dBFS (it must not be silent)", toDb (peak), -60.0, true);
    }
    {   // Wow and flutter turned up from 0 in a 5 kHz tone: no half millisecond of the 3 ms
        // after it is more than 3 dB under the level of 5 ms later. (The line is 20 samples long;
        // not written while nothing modulated it, it would be a hole of that length.)
        const double rate = 48000.0; const int block = 64;
        const size_t at = boundary (1.0, rate, block);
        const Script sc { "wow and flutter turned up from 0", rate, block, 1.5,
                          [] (TapeMachineDSP& d, bool isPlain) { d.setTapeMachine (0); d.setWow (0.0f); d.setFlutter (0.0f); setInput (d, isPlain, 0.0f); d.setAutoComp (! isPlain); },
                          [=] (TapeMachineDSP& d, bool, size_t pos) { if (pos == at) { d.setWow (7.0f); d.setFlutter (3.0f); } },
                          [] (size_t) { return 0.5f; }, 2, highToneProgramme };
        const Render p = linkedIsPlain (sc);
        double lowest = 0.0;
        for (double ms = 0.0; ms <= 2.5; ms += 0.125)
            lowest = std::min (lowest, p.rms (at, ms, ms + 0.5) - p.rms (at, 5.0, 5.5));
        hold (sc.label(), "lowest half millisecond of the 3 ms after it under the level 5 ms after it, dB", lowest, -3.0, true);
    }
    {   // A 5 kHz tone, the path switched from Repro to Input at 1 s: no half millisecond of
        // the 3 ms after the switch is under the level of 5 ms later by more than 3 dB. (The
        // delay the Input path goes through is 59 samples long here; empty at the switch,
        // it would be a hole of that length.)
        const double rate = 48000.0; const int block = 64;
        const size_t at = boundary (1.0, rate, block);
        const Script sc { "signal path Repro to Input", rate, block, 1.5,
                          [] (TapeMachineDSP& d, bool isPlain) { d.setTapeMachine (0); setInput (d, isPlain, 0.0f); d.setAutoComp (! isPlain); },
                          [=] (TapeMachineDSP& d, bool, size_t pos) { if (pos == at) d.setSignalPath (2); },
                          [] (size_t) { return 0.5f; }, 2, highToneProgramme };
        const Render p = linkedIsPlain (sc);
        double lowest = 0.0;
        for (double ms = 0.0; ms <= 2.5; ms += 0.125)
            lowest = std::min (lowest, p.rms (at, ms, ms + 0.5) - p.rms (at, 5.0, 5.5));
        hold (sc.label(), "lowest half millisecond of the 3 ms after the switch under the level 5 ms after it, dB", lowest, -3.0, true);
    }
    {   // restart() empties that delay: an instance that played programme on the Input path
        // and was restarted gives the bits of one that was only prepared.
        const double rate = 48000.0; const int block = 64;
        const auto setup = [] (TapeMachineDSP& d) { d.setTapeMachine (1); d.setSignalPath (2); d.setWow (0.0f); d.setFlutter (0.0f); d.setNoiseAmount (0.0f); };
        TapeMachineDSP played, fresh;
        setup (played); setup (fresh);
        played.prepare (rate, block);
        fresh.prepare (rate, block);
        Chord before (rate, chordProgramme), after (rate, chordProgramme);
        std::vector<float> inL (64), inR (64), aL (64), aR (64), bL (64), bR (64);
        const float* ins[2] = { inL.data(), inR.data() };
        float* outsA[2] = { aL.data(), aR.data() };
        float* outsB[2] = { bL.data(), bR.data() };
        for (int b = 0; b < 100; ++b)
        {
            for (size_t i = 0; i < 64; ++i) before.next (0.7f, inL[i], inR[i]);
            played.processBlock (ins, outsA, 2, block);
        }
        played.restart();
        size_t differing = 0;
        float peak = 0.0f;
        for (int b = 0; b < 20; ++b)
        {
            for (size_t i = 0; i < 64; ++i) after.next (0.7f, inL[i], inR[i]);
            played.processBlock (ins, outsA, 2, block);
            fresh.processBlock (ins, outsB, 2, block);
            for (size_t i = 0; i < 64; ++i)
            {
                differing += std::memcmp (&aL[i], &bL[i], sizeof (float)) != 0 || std::memcmp (&aR[i], &bR[i], sizeof (float)) != 0;
                peak = std::max (peak, std::abs (bL[i]));
            }
        }
        hold ("the Input path after restart()", "samples that differ from an instance that was only prepared", static_cast<double> (differing), 0.0);
        hold ("the Input path after restart()", "peak of that instance's output, dBFS (it must not be silent)", toDb (peak), -40.0, true);
    }
}

// The lowpass runs while it is open (19 kHz and above), with its output dropped, so that its
// state is the programme's when it is moved down into the path. A move from the open end to an
// engaged setting used to click: the filter resumed from the state it held when it last ran
// (zero after prepare). The controls are two engaged settings moved between one another, and the
// move up to open, which were clean before the fix. Both decks, at the plugin's default wow and
// flutter. The reading is CleanChangeTest's own (the largest sample jump in the 5 ms after the
// move over the largest before and after, at most 3 dB).
void checkLowpassEntry()
{
    const double rate = 48000.0; const int block = 64;
    const size_t at = boundary (1.0, rate, block);
    struct Move { const char* name; float from, to; };
    const Move moves[] = {
        { "open to 12 kHz", 20000.0f, 12000.0f },
        { "open to 5 kHz", 20000.0f, 5000.0f },
        { "18 kHz to 12 kHz (both engaged)", 18000.0f, 12000.0f },
        { "12 kHz to 16 kHz (both engaged)", 12000.0f, 16000.0f },
        { "12 kHz to open", 12000.0f, 20000.0f },
    };
    for (const int machine : { 0, 1 })
        for (const Move& move : moves)
        {
            char name[160];
            std::snprintf (name, sizeof (name), "Lowpass %s, %s deck", move.name, machine == 0 ? "Swiss" : "American");
            Script sc {
                name, rate, block, 2.0,
                [=] (TapeMachineDSP& d, bool isPlain) {
                    d.setTapeMachine (machine); d.setSignalPath (0); d.setNoiseAmount (0.0f);
                    d.setLowpassHz (move.from);
                    setInput (d, isPlain, 0.0f); d.setAutoComp (! isPlain);
                },
                [=] (TapeMachineDSP& d, bool, size_t pos) { if (pos == at) d.setLowpassHz (move.to); },
                [] (size_t) { return 0.5f; } };
            sc.programme = toneProgramme;
            const Render p = linkedIsPlain (sc);
            hold (sc.label(), "largest sample jump in the 5 ms after the move over the largest before and after, dB",
                  p.jump (at, 0.0, 5.0) - std::max (p.jump (at, -250.0, 0.0), p.jump (at, 100.0, 150.0)), 3.0);
        }
}

void checkGestures()
{
    const auto noDip = [] (const Script& sc, size_t at, int ms0, int ms1, double bound) {
        const Render p = linkedIsPlain (sc);
        const double floorLevel = std::min (p.rms (at, -250.0, 0.0), p.rms (at, ms1 + 250.0, ms1 + 500.0));
        double worst = 0.0;
        for (int ms = ms0; ms < ms1; ms += 5)
            worst = std::min (worst, p.rms (at, ms, ms + 5) - floorLevel);
        hold (sc.label(), "level in any 5 ms of it under the quieter of before and after, dB", worst, bound, true);
    };
    const auto setup = [] (float input) {
        return [input] (TapeMachineDSP& d, bool isPlain) { d.setTapeMachine (0); setInput (d, isPlain, input); d.setAutoComp (! isPlain); };
    };
    const auto level = [] (size_t) { return 0.25f; };
    {
        const size_t at = boundary (1.0, 48000.0, 64);
        noDip ({ "Input +2 dB in one block", 48000.0, 64, 2.0, setup (0.0f),
                 [=] (TapeMachineDSP& d, bool isPlain, size_t pos) { if (pos == at) setInput (d, isPlain, 2.0f); }, level }, at, 0, 100, -1.0);
        noDip ({ "Input -4 dB in one block", 48000.0, 64, 2.0, setup (4.0f),
                 [=] (TapeMachineDSP& d, bool isPlain, size_t pos) { if (pos == at) setInput (d, isPlain, 0.0f); }, level }, at, 0, 100, -1.0);
    }
    {
        // Input falling 8 dB per block for three blocks of 43 ms: the first is a clean
        // start, the next two fall inside the hold and run on the smoother.
        const double rate = 48000.0; const int block = 2048;
        const size_t at = boundary (1.0, rate, block), b = static_cast<size_t> (block);
        noDip ({ "Input swept +12 to -12 dB at 8 dB per block", rate, block, 3.0, setup (12.0f),
                 [=] (TapeMachineDSP& d, bool isPlain, size_t pos) {
                     for (size_t k = 0; k < 3; ++k)
                         if (pos == at + k * b) setInput (d, isPlain, 12.0f - 8.0f * static_cast<float> (k + 1));
                 }, level }, at, 20, 200, -3.0);
    }
    for (const float direction : { 1.0f, -1.0f })
    {
        const double rate = 48000.0; const int block = 2048;
        const size_t at = boundary (1.0, rate, block), b = static_cast<size_t> (block);
        const float from = -12.0f * direction;
        noDip ({ direction > 0.0f ? "Input swept -12 to +12 dB at 4 dB per block" : "Input swept +12 to -12 dB at 4 dB per block",
                 rate, block, 3.0, setup (from),
                 [=] (TapeMachineDSP& d, bool isPlain, size_t pos) {
                     for (size_t k = 0; k < 6; ++k)
                         if (pos == at + k * b) setInput (d, isPlain, from + direction * 4.0f * static_cast<float> (k + 1));
                 }, level }, at, 0, 300, -3.0);
    }
}

// Programme with everything a level matcher would react to, and no change at all.
void checkSteady (double rate, int block, int channels, int machine, float inputDb)
{
    char name[96];
    std::snprintf (name, sizeof (name), "steady (%d ch, machine %d, input %+.0f dB)", channels, machine, static_cast<double> (inputDb));
    Script sc {
        name, rate, block, 2.0,
        [=] (TapeMachineDSP& d, bool isPlain) { d.setTapeMachine (machine); setInput (d, isPlain, inputDb); d.setAutoComp (! isPlain); },
        [] (TapeMachineDSP&, bool, size_t) {},
        [rate] (size_t n) {
            const double t = static_cast<double> (n) / rate;
            if (t < 0.4) return 0.25f;                          // -12 dBFS
            if (t < 0.8) return 0.02f;                          // -34 dBFS
            if (t < 1.2) return 0.9f;                           //  -1 dBFS
            if (t < 1.4) return 0.0f;
            return std::fmod (t, 0.25) < 0.03 ? 0.7f : 0.0f;    // 30 ms bursts
        } };
    sc.channels = channels;
    linkedIsPlain (sc);
}

// The link switched on, and a preset that arrives from an unlinked state over two blocks
// (settings and Input in one, the link in the next): the linked render is the plain one.
void checkLinkOn (bool withPreset)
{
    const double rate = 48000.0; const int block = 64;
    const size_t at = boundary (1.0, rate, block), next = at + static_cast<size_t> (block);
    const Script sc {
        withPreset ? "preset from an unlinked state over two blocks" : "Gain Link switched on", rate, block, 2.5,
        [] (TapeMachineDSP& d, bool) { hotBus (d); d.setInputGainDb (10.9f); d.setOutputGainDb (-10.9f); d.setAutoComp (false); },
        [=] (TapeMachineDSP& d, bool isPlain, size_t pos) {
            if (withPreset && pos == at) { cleanDeck (d); d.setInputGainDb (-9.1f); d.setOutputGainDb (9.1f); }
            if (pos == next && ! isPlain) d.setAutoComp (true);
        },
        [] (size_t) { return 0.25f; } };
    const Render p = linkedIsPlain (sc);
    const double allowed = std::max (p.peak (at, -250.0, 0.0), p.peak (at, 1000.0, 1250.0));
    hold (sc.label(), "peak in the 250 ms after the event over the louder of before and after, dB",
          p.peak (at, 0.0, 250.0) - allowed, 0.5);
}

void noSetting (TapeMachineDSP&) {}
void american (TapeMachineDSP& d) { d.setTapeMachine (1); }
void swiss (TapeMachineDSP& d) { d.setTapeMachine (0); }
} // namespace

// Switched back from the Input path, the tape path's line holds what came in on Input, not what
// it held when Input was chosen (found by the automated review: the line's 20 samples from
// before the switch came back first). Two runs, the same until the last 60 samples on Input: a
// tone on Repro, then Input with silence, and only in the second a tone in those last 60 samples
// before Repro again (more than the line's 20 and the oversampler's delay together, so that the
// line holds tone at the switch back; less than the Input path is late by). Nothing the output
// hears differs until then, and what differs at the switch back is in the line alone: the first 20 samples back on
// Repro (the line's length at every rate) must differ, and the samples before them must not.
// (With the line left as it was when Input was chosen, both runs read it the same.) Wow and
// flutter at 0 and as by default, both decks.
void checkLineFedOnInput (double rate)
{
    const size_t before = static_cast<size_t> (0.2 * rate) / 64 * 64, back = 2 * before, total = back + 64;
    for (const bool wowAndFlutter : { false, true })
        for (const int machine : { 0, 1 })
        {
            const auto run = [&] (bool toneBeforeBack) {
                TapeMachineDSP d;
                d.setTapeMachine (machine); d.setSignalPath (0); d.setNoiseAmount (0.0f);
                if (! wowAndFlutter) { d.setWow (0.0f); d.setFlutter (0.0f); }
                d.prepare (rate, 64);
                std::vector<float> in (total, 0.0f), out (total), right (64);
                for (size_t n = 0; n < back; ++n)
                    if (n < before || (toneBeforeBack && n + 60 >= back))
                        in[n] = static_cast<float> (0.25 * std::sin (2.0 * 3.14159265358979 * 1000.0 * static_cast<double> (n) / rate));
                for (size_t pos = 0; pos < total; pos += 64)
                {
                    if (pos == before) d.setSignalPath (2);
                    if (pos == back) d.setSignalPath (0);
                    const float* ins[2] = { in.data() + pos, in.data() + pos };
                    float* outs[2] = { out.data() + pos, right.data() };
                    d.processBlock (ins, outs, 2, 64);
                }
                return out;
            };
            const std::vector<float> without = run (false), with = run (true);
            double untilBack = 0.0, firstBack = 0.0, notNumbers = 0.0;
            for (size_t i = 0; i < back + 20; ++i)
            {
                // A sample that is not a number would not show in either largest difference
                // (found by the automated review): it is counted, and must not be there.
                const bool finite = std::isfinite (with[i]) && std::isfinite (without[i]);
                notNumbers += finite ? 0.0 : 1.0;
                const double difference = finite ? std::abs (static_cast<double> (with[i]) - without[i]) : 0.0;
                double& largest = i < back ? untilBack : firstBack;
                largest = std::max (largest, difference);
            }
            char what[160];
            std::snprintf (what, sizeof (what), "the tape path back from Input, %s deck, %.0f Hz, wow and flutter %s",
                           machine == 0 ? "Swiss" : "American", rate, wowAndFlutter ? "as by default" : "at 0");
            // (Not to the bit: the oversampler's filters ring a little ahead of what the Input
            // path puts out, under 1e-9.)
            hold (what, "the two runs, samples that are not numbers (must be none)", notNumbers, 0.0);
            hold (what, "the two runs, largest difference before Repro again", untilBack, 1.0e-6);
            hold (what, "the two runs, largest difference over the first 20 samples back on Repro (they differ: the line holds what came in on Input)",
                  firstBack, 1.0e-4, true);
        }
}

int main (int argc, char** argv)
{
    printValues = argc > 1 && std::strcmp (argv[1], "--print") == 0;

    checkSteady (44100.0, 37, 2, 0, 9.0f);
    checkSteady (48000.0, 512, 2, 1, -6.0f);
    checkSteady (96000.0, 64, 2, 0, 0.0f);
    checkSteady (48000.0, 64, 1, 1, 9.0f);

    // Preset-sized changes: the settings and Input together, the settings alone, a machine
    // switch alone, Input alone, quiet and loud programme, small and large host blocks.
    for (const int block : { 16, 37, 64, 512, 2048 })
        checkChange ("hot bus to clean deck", 48000.0, block, 0.25f, hotBus, 10.9f, cleanDeck, -9.1f);
    checkChange ("hot bus to clean deck", 44100.0, 64, 0.25f, hotBus, 10.9f, cleanDeck, -9.1f);
    checkChange ("hot bus to clean deck", 96000.0, 512, 0.25f, hotBus, 10.9f, cleanDeck, -9.1f);
    checkChange ("hot bus to clean deck, loud programme", 48000.0, 64, 0.7f, hotBus, 10.9f, cleanDeck, -9.1f);
    checkChange ("clean deck to hot bus", 48000.0, 64, 0.25f, cleanDeck, -9.1f, hotBus, 10.9f);
    checkChange ("hot bus to clean deck, Input unchanged", 48000.0, 64, 0.25f, hotBus, 6.0f, cleanDeck, 6.0f);
    checkChange ("Swiss to American", 48000.0, 512, 0.25f, swiss, 3.0f, american, 3.0f);
    // Each setting that makes the path burst, changed alone.
    checkChange ("machine alone", 48000.0, 64, 0.25f, wideAmerican, 6.8f, toSwiss, 6.8f);
    checkChange ("speed alone", 48000.0, 64, 0.25f, hotBus, 6.0f, otherSpeed, 6.0f);
    checkChange ("calibration alone", 48000.0, 64, 0.7f, hotBus, 6.0f, otherCalibration, 6.0f);
    // The same change in mono, at two more rates, and in quiet treble, where the tape's
    // level-dependent top end would overshoot if the level followers started over.
    checkChange ("hot bus to clean deck, mono", 48000.0, 64, 0.25f, hotBus, 10.9f, cleanDeck, -9.1f, chordProgramme, 1);
    checkChange ("hot bus to clean deck", 88200.0, 256, 0.25f, hotBus, 10.9f, cleanDeck, -9.1f);
    checkChange ("hot bus to clean deck", 192000.0, 1024, 0.25f, hotBus, 10.9f, cleanDeck, -9.1f);
    checkChange ("low bias to high bias, quiet treble", 48000.0, 512, 0.02f, lowBias, -10.2f, highBias, 11.8f, trebleProgramme, 2, 2.0);
    checkChange ("high bias to low bias, quiet treble", 48000.0, 512, 0.02f, highBias, 11.8f, lowBias, -10.2f, trebleProgramme, 2, 2.0);
    // What does not burst is not a clean start.
    checkLeftAlone ("tape type alone", 48000.0, 64, hotBus, 6.0f, otherTape, 6.0f);
    checkLeftAlone ("EQ standard alone", 48000.0, 64, hotBus, 6.0f, otherEqStandard, 6.0f);
    checkLeftAlone ("signal path Repro to Input alone", 48000.0, 64, hotBus, 6.0f, inputPath, 6.0f);
    for (const double rate : { 44100.0, 48000.0, 96000.0 })
        checkLineFedOnInput (rate);
    checkLeftAlone ("head width alone", 48000.0, 64, american, 3.0f, otherHeadWidth, 3.0f);
    checkLeftAlone ("Swiss, 15 to 3.75 IPS (the same speed there)", 48000.0, 64, swissAt15, 3.0f, sameSpeedOnSwiss, 3.0f);
    checkLongAfter (48000.0, 512);
    checkOldDepthIsGone ("wow", wowOnly, 48000.0, 512);
    checkOldDepthIsGone ("flutter", flutterOnly, 48000.0, 512);
    checkSplitPreset (true, 48000.0, 64);
    checkSplitPreset (false, 48000.0, 64);
    checkSplitWithEverythingLater();
    checkEverySettingIsALaterPart();
    checkSettling();
    checkStoredOutputInsideTheWindow();
    checkAfterANonFiniteSample (std::numeric_limits<float>::quiet_NaN(), "a NaN sample, then a calibration switch");
    checkAfterANonFiniteSample (std::numeric_limits<float>::infinity(), "an infinite sample, then a calibration switch");
    checkSwissSlowSpeedIsFifteen();
    checkNoThump();
    for (int blocksOn = 0; blocksOn < 3; ++blocksOn)
        checkNoThump (highToneProgramme, blocksOn, -45.0);
    checkResetAndPrepare();
    checkFirstBlockIsNotAStart();
    checkChange ("hot bus to a thick setting", 48000.0, 512, 0.25f, hotBus, 10.9f, thick, 2.2f);
    checkChange ("low bias to high bias", 48000.0, 64, 0.25f, lowBias, -10.2f, highBias, 11.8f);
    checkChange ("low bias to high bias", 48000.0, 512, 0.25f, lowBias, -10.2f, highBias, 11.8f);
    // A preset on the same deck is not a preset-sized change: the EQ and the trims move
    // through their filters, Input through its smoother, and nothing has to be cleared.
    checkChange ("same deck, EQ set flat, Input 1 dB down", 48000.0, 64, 0.25f, hotBus, 10.9f, hotBusFlat, 9.9f);
    checkChange ("Input +12 to -12 dB alone", 48000.0, 64, 0.25f, swiss, 12.0f, noSetting, -12.0f);
    checkChange ("Input -12 to +12 dB alone", 48000.0, 512, 0.25f, swiss, -12.0f, noSetting, 12.0f);
    checkChange ("Input +9 to 0 dB alone, loud programme", 48000.0, 64, 0.7f, hotBus, 9.0f, noSetting, 0.0f);
    checkChange ("Input +3 to -9 dB alone, loud programme", 48000.0, 64, 0.7f, lowBias, 3.0f, noSetting, -9.0f);
    checkChange ("Input +2.7 to -9.3 dB alone, American master, loud programme", 48000.0, 64, 0.7f, americanMaster, 2.7f, noSetting, -9.3f);

    for (const bool thru : { false, true })
        for (const bool drop : { false, true })
            checkBackFromPassthrough (thru, drop, 48000.0, thru ? 512 : 64);
    checkBackFromPassthrough (false, true, 48000.0, 64, 0, trebleProgramme);
    // Other settings after the drop: the level followers must not carry the loud programme over.
    checkBackFromPassthrough (false, true, 48000.0, 512, 0, chordProgramme, thick, 2.2f);
    checkBackFromPassthrough (false, true, 48000.0, 512, 0, chordProgramme, lowBias, -10.2f);
    checkBackFromPassthrough (false, true, 48000.0, 512, 0, chordProgramme, highBias, 11.8f);
    checkBackFromPassthrough (false, true, 48000.0, 512, 0, chordProgramme, americanMaster, 2.7f);
    // The dry run-out has no net area wherever in the tone the exit falls.
    for (const int later : { 0, 1, 2 })
        checkBackFromPassthrough (false, false, 48000.0, 64, later, toneProgramme);
    checkBypassInQuietTreble (lowBias, -10.2f, "bypass for a second in quiet treble, low-bias setting");
    checkBypassInQuietTreble (thick, 2.2f, "bypass for a second in quiet treble, thick setting");
    // The way back is not a click wherever in the waveform it falls.
    for (const int later : { 1, 2, 3, 5, 8, 13 })
        checkBackFromPassthrough (false, false, 48000.0, 64, later);

    checkGestures();
    checkLowpassEntry();
    checkLatencyIsThePaths();
    checkLinkOn (false);
    checkLinkOn (true);

    if (failures == 0)
        std::printf ("CleanChangeTest: all checks passed\n");
    return failures == 0 ? 0 : 1;
}
