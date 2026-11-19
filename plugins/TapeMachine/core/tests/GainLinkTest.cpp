// Copyright (C) 2026 Dusk Audio — GNU GPL v3.0 or later (see repository LICENSE).
//
// Gain Link on TapeMachine 2: the output gain is the exact inverse of Input Gain and
// nothing else. No level is measured into the gain while programme plays, so a linked
// instance must give the bits of an unlinked one whose Output is set to minus Input (the
// "plain" instance below). "The bits" is the point: a level matcher that happens to sit
// near 0 dB would pass any tolerance and still be riding the programme.
//
// The one thing the link adds is a transition guard. A preset-sized change can throw a
// burst well above the programme, because filters keep their state across new
// coefficients; for a quarter second after such a change the guard holds the output to
// what was playing. Four things are held here:
//   1. the burst is real in the plain instance (the control) and gone in the linked one;
//   2. the guard does not take the programme away: outside the burst the linked level
//      stays close to the lower of the plain level and what was playing before;
//   3. it lets go completely, back to the plain instance's bits;
//   4. what does not burst is left alone: turning the link on, coming back from bypass or
//      Thru on steady programme, and a gain step to a state that is not louder all arm the
//      guard and must stay within a fraction of a dB of the plain instance throughout;
//   5. what review broke in earlier versions stays fixed: stale state dumped on the way
//      back from a bypass during which the programme got quieter, a preset that arrives
//      from an unlinked state over two blocks, a second change right after a loud hit, and
//      a change in the first milliseconds of programme.
//
// `GainLinkTest --print` lists every measured value next to its bound.
#include "TapeMachineDSP.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <string>
#include <vector>

namespace
{
using duskaudio::TapeMachineDSP;

int failures = 0;
bool printValues = false;

void fail (const std::string& what, const std::string& detail)
{
    ++failures;
    std::printf ("FAIL %s: %s\n", what.c_str(), detail.c_str());
}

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

// Four-sine chord, the right channel a little lower and without the top partial so the
// two channels are not copies. `level` scales the whole thing sample by sample.
struct Chord
{
    double rate;
    double phase[4] = { 0.0, 0.0, 0.0, 0.0 };
    explicit Chord (double sampleRate) : rate (sampleRate) {}

    void next (float level, float& left, float& right)
    {
        static constexpr double freq[4] = { 110.0, 440.0, 1200.0, 3300.0 };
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

    // Peak and RMS over [from + ms0, from + ms1), both channels, in dB.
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
};

using Setter = std::function<void (TapeMachineDSP&)>;

// Runs `seconds` of programme through `dsp` in blocks of `block` samples. `level (n)` is the
// programme level at sample n; `atBlockStart (n)` runs before the block that starts at n.
// With one channel the right output is a copy of the left, so the readings above still work.
Render render (TapeMachineDSP& dsp, double rate, int block, int channels, double seconds,
               const std::function<float (size_t)>& level,
               const std::function<void (size_t)>& atBlockStart)
{
    const size_t total = static_cast<size_t> (rate * seconds);
    Render out;
    out.rate = rate;
    out.left.resize (total);
    out.right.resize (total);
    std::vector<float> inL (static_cast<size_t> (block)), inR (static_cast<size_t> (block));
    Chord chord (rate);
    for (size_t pos = 0; pos < total; pos += static_cast<size_t> (block))
    {
        const int n = static_cast<int> (std::min (static_cast<size_t> (block), total - pos));
        atBlockStart (pos);
        for (int i = 0; i < n; ++i)
            chord.next (level (pos + static_cast<size_t> (i)), inL[static_cast<size_t> (i)],
                        inR[static_cast<size_t> (i)]);
        const float* ins[2] = { inL.data(), inR.data() };
        float* outs[2] = { out.left.data() + pos, out.right.data() + pos };
        dsp.processBlock (ins, outs, channels, n);
        if (channels == 1)
            std::copy (out.left.begin() + static_cast<std::ptrdiff_t> (pos),
                       out.left.begin() + static_cast<std::ptrdiff_t> (pos) + n,
                       out.right.begin() + static_cast<std::ptrdiff_t> (pos));
    }
    return out;
}

// First sample from `from` on where the two renders differ in either channel, by bits.
// Returns the size when there is none.
size_t firstDifference (const Render& a, const Render& b, size_t from)
{
    for (size_t i = from; i < a.left.size(); ++i)
        if (std::memcmp (&a.left[i], &b.left[i], sizeof (float)) != 0
            || std::memcmp (&a.right[i], &b.right[i], sizeof (float)) != 0)
            return i;
    return a.left.size();
}

void holdSameBits (const std::string& what, const Render& linked, const Render& plain, size_t from)
{
    const size_t at = firstDifference (linked, plain, from);
    if (at == linked.left.size())
    {
        if (printValues) std::printf ("  ok %s: same bits as the plain instance from sample %zu\n", what.c_str(), from);
        return;
    }
    char detail[160];
    std::snprintf (detail, sizeof (detail), "differs from the plain instance at sample %zu (%.9g vs %.9g), compared from %zu",
                   at, static_cast<double> (linked.left[at]), static_cast<double> (plain.left[at]), from);
    fail (what, detail);
}

std::string label (const char* name, double rate, int block)
{
    char text[120];
    std::snprintf (text, sizeof (text), "%s, %.0f Hz, block %d", name, rate, block);
    return text;
}

// The event lands on the first block boundary at or after one second.
size_t eventSample (double rate, int block)
{
    const size_t second = static_cast<size_t> (rate), b = static_cast<size_t> (block);
    return (second + b - 1) / b * b;
}

// Programme with everything a level matcher would react to: a quiet passage, a loud one,
// silence, and short bursts out of silence.
float steppedLevel (size_t n, double rate)
{
    const double t = static_cast<double> (n) / rate;
    if (t < 0.4) return 0.25f;                         // -12 dBFS
    if (t < 0.8) return 0.02f;                         // -34 dBFS
    if (t < 1.2) return 0.9f;                          //  -1 dBFS
    if (t < 1.4) return 0.0f;
    return std::fmod (t, 0.25) < 0.03 ? 0.7f : 0.0f;   // 30 ms bursts
}

// No transition: a linked instance against the plain one. The linked one carries a stored
// Output of +5 dB, which the link must ignore.
void checkFixedInverse (double rate, int block, int channels, int machine, float inputDb)
{
    char name[96];
    std::snprintf (name, sizeof (name), "fixed inverse (%d ch, machine %d, input %+.0f dB)", channels, machine,
                   static_cast<double> (inputDb));
    const std::string what = label (name, rate, block);

    TapeMachineDSP linked, plain;
    for (TapeMachineDSP* d : { &linked, &plain })
    {
        d->setTapeMachine (machine);
        d->setInputGainDb (inputDb);
    }
    linked.setAutoComp (true);
    linked.setOutputGainDb (5.0f);
    plain.setAutoComp (false);
    plain.setOutputGainDb (-inputDb);
    linked.prepare (rate, block);
    plain.prepare (rate, block);

    const auto level = [rate] (size_t n) { return steppedLevel (n, rate); };
    const auto nothing = [] (size_t) {};
    const Render a = render (linked, rate, block, channels, 2.0, level, nothing);
    const Render b = render (plain, rate, block, channels, 2.0, level, nothing);

    hold (what, "plain render peak, dBFS (it must not be silent)", b.peak (0, 0.0, 2000.0), -20.0, true);
    holdSameBits (what, a, b, 0);
}

// --- settings -----------------------------------------------------------------------------
// Two settings about as far apart as the factory presets get: a hot drum-bus one with a
// large low shelf and top lift in the reproduce EQ, and a quiet clean one. Going from the
// first to the second is the largest burst the presets produce.
void hotBus (TapeMachineDSP& d)
{
    d.setTapeMachine (0); d.setTapeSpeed (1); d.setTapeType (1); d.setCalibration (1);
    d.setAutoCal (false); d.setBias (62.0f);
    d.setReproHf (8.7f); d.setReproSubBell (17.5f);
    d.setProgHmfTrim (-14.0f); d.setProgHfTrim (-14.0f);
}
void cleanDeck (TapeMachineDSP& d)
{
    d.setTapeMachine (0); d.setTapeSpeed (2); d.setTapeType (2); d.setCalibration (0);
    d.setAutoCal (true); d.setBias (50.0f);
    d.setReproHf (-0.6f); d.setReproSubBell (0.0f);
    d.setProgHmfTrim (0.0f); d.setProgHfTrim (0.0f);
}
void swissDefault (TapeMachineDSP& d) { d.setTapeMachine (0); }
void americanDefault (TapeMachineDSP& d) { d.setTapeMachine (1); }

struct Transition
{
    const char* name;
    Setter before; float inputBefore;
    Setter after;  float inputAfter;
    float level;                // chord level, linear
    double minPlainBurstDb;     // the control: the plain instance must burst at least this much
    float levelLater = 0.0f;    // if set, the chord level from 100 ms after the change
};

// Runs the transition on a linked and a plain instance and returns both renders.
void runTransition (const Transition& t, double rate, int block, Render& linkedOut, Render& plainOut)
{
    TapeMachineDSP linked, plain;
    for (TapeMachineDSP* d : { &linked, &plain })
    {
        t.before (*d);
        d->setInputGainDb (t.inputBefore);
    }
    linked.setAutoComp (true);
    plain.setAutoComp (false);
    plain.setOutputGainDb (-t.inputBefore);
    linked.prepare (rate, block);
    plain.prepare (rate, block);

    const size_t switchAt = eventSample (rate, block);
    const float levelNow = t.level, levelLater = t.levelLater;
    const size_t laterAt = switchAt + static_cast<size_t> (0.1 * rate);
    const auto level = [levelNow, levelLater, laterAt] (size_t n) {
        return levelLater > 0.0f && n >= laterAt ? levelLater : levelNow;
    };
    const auto change = [&t, switchAt] (TapeMachineDSP& d, bool isPlain) {
        return [&t, &d, isPlain, switchAt] (size_t pos) {
            if (pos != switchAt) return;
            t.after (d);
            d.setInputGainDb (t.inputAfter);
            if (isPlain) d.setOutputGainDb (-t.inputAfter);
        };
    };
    linkedOut = render (linked, rate, block, 2, 2.5, level, change (linked, false));
    plainOut = render (plain, rate, block, 2, 2.5, level, change (plain, true));
}

// A transition that bursts.
void checkBurst (const Transition& t, double rate, int block)
{
    const std::string what = label (t.name, rate, block);
    Render a, b;
    runTransition (t, rate, block, a, b);
    const size_t at = eventSample (rate, block);
    const size_t quarter = a.at (250.0);

    // 1. Control, then the bound: nothing in the first half second is louder than both what
    //    played before and what plays once settled.
    const double plainSteady = std::max (b.peak (at - quarter, 0.0, 250.0), b.peak (at, 1250.0, 1500.0));
    hold (what, "plain burst over its steady peak, dB (control)", b.peak (at, 0.0, 500.0) - plainSteady,
          t.minPlainBurstDb, true);
    const double allowed = std::max (a.peak (at - quarter, 0.0, 250.0), a.peak (at, 1250.0, 1500.0));
    hold (what, "linked peak over the louder of before and after, dB", a.peak (at, 0.0, 500.0) - allowed, 0.25);

    // 2. The programme is not taken away. Per 50 ms slot, the linked level against the lower
    //    of the plain level in that slot and the level before the change. While the plain
    //    instance is bursting the guard is working on a peak and the level under it goes
    //    down with it; once it is not, there is nothing left to hold back.
    const double before = a.rms (at - quarter, 0.0, 250.0);
    double worstInBurst = 0.0, worstOutside = 0.0;
    for (int ms = 0; ms < 600; ms += 50)
    {
        const double under = a.rms (at, ms, ms + 50) - std::min (b.rms (at, ms, ms + 50), before);
        const bool bursting = b.peak (at, ms, ms + 50) > plainSteady + 0.5;
        double& worst = bursting ? worstInBurst : worstOutside;
        worst = std::min (worst, under);
    }
    hold (what, "linked level under the allowed level while the plain instance bursts, dB", worstInBurst, -8.0, true);
    hold (what, "linked level under the allowed level once it does not, dB", worstOutside, -3.0, true);

    // 3. The guard must be gone a second after the change.
    holdSameBits (what + ", one second on", a, b, at + static_cast<size_t> (rate));
}

// A gain step large enough to arm the guard that does not burst: the linked render must
// stay with the plain one all the way, in 5 ms slots. That includes programme that gets
// louder while the window is open, which is not a burst.
void checkQuietStep (const Transition& t, double rate, int block)
{
    const std::string what = label (t.name, rate, block);
    Render a, b;
    runTransition (t, rate, block, a, b);
    const size_t at = eventSample (rate, block);
    const double plainSteady = std::max (b.peak (at - a.at (250.0), 0.0, 250.0), b.peak (at, 1250.0, 1500.0));
    hold (what, "plain peak over its steady peak, dB (it must NOT burst)", b.peak (at, 0.0, 500.0) - plainSteady, 0.5);
    double worst = 0.0;
    for (int ms = 0; ms < 600; ms += 5)
        worst = std::min (worst, a.rms (at, ms, ms + 5) - b.rms (at, ms, ms + 5));
    hold (what, "linked level under the plain one in any 5 ms slot, dB", worst, -1.0, true);
    holdSameBits (what + ", one second on", a, b, at + static_cast<size_t> (rate));
}

// Two changes 300 ms apart that both burst: the settings, then Input from +12 to -12 dB.
// When the second arrives the window of the first has closed. If the guard had learned the
// first burst as "what was playing", the second would be held to that and get through.
void checkSecondChange (double rate, int block)
{
    const std::string what = label ("hot bus to clean deck, then a gain step 300 ms later", rate, block);
    TapeMachineDSP linked, plain;
    for (TapeMachineDSP* d : { &linked, &plain })
    {
        hotBus (*d);
        d->setInputGainDb (12.0f);
    }
    linked.setAutoComp (true);
    plain.setAutoComp (false);
    plain.setOutputGainDb (-12.0f);
    linked.prepare (rate, block);
    plain.prepare (rate, block);

    const size_t first = eventSample (rate, block);
    const size_t b = static_cast<size_t> (block);
    const size_t second = first + (static_cast<size_t> (0.3 * rate) + b - 1) / b * b;
    const auto level = [] (size_t) { return 0.25f; };
    const auto events = [first, second] (TapeMachineDSP& d, bool isPlain) {
        return [&d, isPlain, first, second] (size_t pos) {
            if (pos == first)  cleanDeck (d);
            if (pos == second) { d.setInputGainDb (-12.0f); if (isPlain) d.setOutputGainDb (12.0f); }
        };
    };
    const Render a = render (linked, rate, block, 2, 3.0, level, events (linked, false));
    const Render p = render (plain, rate, block, 2, 3.0, level, events (plain, true));

    const size_t quarter = a.at (250.0);
    const double plainSteady = std::max (p.peak (first - quarter, 0.0, 250.0), p.peak (second, 1250.0, 1500.0));
    hold (what, "plain burst after the second change over its steady peak, dB (control)",
          p.peak (second, 0.0, 500.0) - plainSteady, 1.0, true);
    const double allowed = std::max (a.peak (first - quarter, 0.0, 250.0), a.peak (second, 1250.0, 1500.0));
    hold (what, "linked peak after the second change over the louder of before and after, dB",
          a.peak (second, 0.0, 500.0) - allowed, 0.25);
    holdSameBits (what + ", one second on", a, p, second + static_cast<size_t> (rate));
}

// A scripted run on a linked and a plain instance: `setup (dsp, isPlain)` before prepare,
// `events (dsp, isPlain, pos)` before every block, `level (n)` the programme. Readings are
// taken from `from` (a block boundary) on.
struct Script
{
    const char* name;
    double seconds;
    std::function<void (TapeMachineDSP&, bool isPlain)> setup;
    std::function<void (TapeMachineDSP&, bool isPlain, size_t pos)> events;
    std::function<float (size_t n)> level;
};

void runScript (const Script& sc, double rate, int block, Render& linkedOut, Render& plainOut)
{
    TapeMachineDSP linked, plain;
    sc.setup (linked, false);
    sc.setup (plain, true);
    linked.prepare (rate, block);
    plain.prepare (rate, block);
    const auto events = [&sc] (TapeMachineDSP& d, bool isPlain) {
        return [&sc, &d, isPlain] (size_t pos) { sc.events (d, isPlain, pos); };
    };
    linkedOut = render (linked, rate, block, 2, sc.seconds, sc.level, events (linked, false));
    plainOut = render (plain, rate, block, 2, sc.seconds, sc.level, events (plain, true));
}

// Lowest linked-minus-plain level over 5 ms slots in [from, from + ms).
double worstUnderPlain (const Render& a, const Render& b, size_t from, int ms)
{
    double worst = 0.0;
    for (int t = 0; t < ms; t += 5)
        worst = std::min (worst, a.rms (from, t, t + 5) - b.rms (from, t, t + 5));
    return worst;
}

// The hot bus setting at Input +6 dB, linked (the plain twin carries Output -6 dB).
void hotBusLinked (TapeMachineDSP& d, bool isPlain)
{
    hotBus (d);
    d.setInputGainDb (6.0f);
    d.setOutputGainDb (-6.0f);
    d.setAutoComp (! isPlain);
}

// Turning the link on, and coming back from bypass or Thru, on steady programme: the guard
// is armed (see the two cases after this one for why) and has nothing to hold back. The
// plain instance can peak a few tenths of a dB over its steady level there, which the guard
// may trim; no more than that.
void checkStaysClose (const char* name, double rate, int block,
                      const std::function<void (TapeMachineDSP&, bool isPlain, int stage)>& stage)
{
    const std::string what = label (name, rate, block);
    const size_t first = eventSample (rate, block), second = 2 * first;
    const Script sc {
        name, 3.5,
        [&stage] (TapeMachineDSP& d, bool isPlain) { hotBusLinked (d, isPlain); stage (d, isPlain, 0); },
        [&stage, first, second] (TapeMachineDSP& d, bool isPlain, size_t pos) {
            if (pos == first)  stage (d, isPlain, 1);
            if (pos == second) stage (d, isPlain, 2);
        },
        [] (size_t) { return 0.25f; } };
    Render a, b;
    runScript (sc, rate, block, a, b);
    hold (what, "plain render peak after the event, dBFS (it must not be silent)", b.peak (second, 0.0, 500.0), -30.0, true);
    // What the plain instance itself overshoots by is what the guard may take off, and a
    // quarter dB for the level it works from.
    const double plainOver = std::max (0.0, b.peak (second, 0.0, 250.0) - b.peak (second, 1000.0, 1250.0));
    hold (what, "plain peak after the event over its settled peak, dB (no burst)", plainOver, 1.0);
    hold (what, "linked level under the plain one in any 5 ms slot, less the plain overshoot, dB",
          worstUnderPlain (a, b, second, 600) + plainOver, -0.25, true);
    hold (what, "linked peak over the plain peak, dB", a.peak (second, 0.0, 600.0) - b.peak (second, 0.0, 600.0), 0.0);
    holdSameBits (what + ", one second on", a, b, second + static_cast<size_t> (rate));
}

// Bypass (or Thru) keeps the processing state of the moment it was switched on. If the
// programme is much quieter when it is switched off again, that state comes out on top of
// it: tens of dB over the programme in the plain instance. The guard holds it to the input.
void checkStaleStateOnTheWayBack (bool thru, double rate, int block)
{
    const std::string what = label (thru ? "back from Thru into quieter programme" : "back from bypass into quieter programme",
                                    rate, block);
    const size_t first = eventSample (rate, block), second = 2 * first;
    const size_t quietFrom = first + static_cast<size_t> (0.3 * rate);
    const Script sc {
        "stale state", 3.5, hotBusLinked,
        [thru, first, second] (TapeMachineDSP& d, bool, size_t pos) {
            if (pos == first)  { if (thru) d.setSignalPath (3); else d.setBypass (true); }
            if (pos == second) { if (thru) d.setSignalPath (0); else d.setBypass (false); }
        },
        [quietFrom] (size_t n) { return n < quietFrom ? 0.7f : 0.007f; } };      // -3 dBFS, then -43 dBFS
    Render a, b;
    runScript (sc, rate, block, a, b);
    const double settled = b.peak (second, 1000.0, 1250.0);
    hold (what, "plain peak after the event over its settled peak, dB (control)", b.peak (second, 0.0, 250.0) - settled, 15.0, true);
    hold (what, "linked peak after the event over the settled peak, dB", a.peak (second, 0.0, 250.0) - settled, 3.0);
    holdSameBits (what + ", one second on", a, b, second + static_cast<size_t> (rate));
}

// A preset loaded from an unlinked state: its parameters reach the core one by one, the
// link switch among them, and a host may put a block boundary anywhere in between. Here the
// settings and Input land in one block and the link in the next.
void checkPresetFromUnlinked (double rate, int block)
{
    const std::string what = label ("preset from an unlinked state, over two blocks", rate, block);
    const size_t first = eventSample (rate, block), next = first + static_cast<size_t> (block);
    const Script sc {
        "from unlinked", 2.5,
        [] (TapeMachineDSP& d, bool) { hotBus (d); d.setInputGainDb (10.9f); d.setOutputGainDb (-10.9f); d.setAutoComp (false); },
        [first, next] (TapeMachineDSP& d, bool isPlain, size_t pos) {
            if (pos == first) { cleanDeck (d); d.setInputGainDb (-9.1f); if (isPlain) d.setOutputGainDb (9.1f); }
            if (pos == next && ! isPlain) d.setAutoComp (true);
        },
        [] (size_t) { return 0.25f; } };
    Render a, b;
    runScript (sc, rate, block, a, b);
    const size_t quarter = a.at (250.0);
    const double plainSteady = std::max (b.peak (first - quarter, 0.0, 250.0), b.peak (first, 1250.0, 1500.0));
    // The first block is unlinked in both and bursts in both; the guard can only act from
    // the block in which the link arrives.
    hold (what, "plain burst from the second block on over its steady peak, dB (control)",
          b.peak (next, 0.0, 500.0) - plainSteady, 6.0, true);
    const double allowed = std::max (a.peak (first - quarter, 0.0, 250.0), a.peak (first, 1250.0, 1500.0));
    hold (what, "linked peak from the second block on over the louder of before and after, dB",
          a.peak (next, 0.0, 500.0) - allowed, 0.25);
    holdSameBits (what + ", one second on", a, b, next + static_cast<size_t> (rate));
}

// A quiet bed with two loud hits. Input goes up 4 dB just before the first hit, which then
// falls inside the guard's window, and back 300 ms later, just before the second. Neither
// change bursts. If the guard took the first hit for the input level and the bed for the
// output level, the second hit would be held far down.
void checkSecondChangeAfterAHit (double rate, int block)
{
    const std::string what = label ("two gain steps around loud hits on a quiet bed", rate, block);
    const size_t first = eventSample (rate, block);
    const size_t b300 = (static_cast<size_t> (0.3 * rate) + static_cast<size_t> (block) - 1)
                        / static_cast<size_t> (block) * static_cast<size_t> (block);
    const size_t second = first + b300;
    const size_t hit1 = first + static_cast<size_t> (0.05 * rate), hit2 = second + static_cast<size_t> (0.05 * rate);
    const size_t hitLength = static_cast<size_t> (0.08 * rate);
    const Script sc {
        "hits", 3.0,
        [] (TapeMachineDSP& d, bool isPlain) { swissDefault (d); d.setInputGainDb (0.0f); d.setOutputGainDb (0.0f); d.setAutoComp (! isPlain); },
        [first, second] (TapeMachineDSP& d, bool isPlain, size_t pos) {
            if (pos == first)  { d.setInputGainDb (4.0f); if (isPlain) d.setOutputGainDb (-4.0f); }
            if (pos == second) { d.setInputGainDb (0.0f); if (isPlain) d.setOutputGainDb (0.0f); }
        },
        [hit1, hit2, hitLength] (size_t n) {
            const bool inHit = (n >= hit1 && n < hit1 + hitLength) || (n >= hit2 && n < hit2 + hitLength);
            return inHit ? 0.5f : 0.025f;                                   // -6 dBFS hits on a -32 dBFS bed
        } };
    Render a, p;
    runScript (sc, rate, block, a, p);
    hold (what, "plain peak in the second hit, dBFS (it must be there)", p.peak (hit2, 0.0, 80.0), -12.0, true);
    hold (what, "linked level under the plain one in any 5 ms slot of either hit, dB",
          std::min (worstUnderPlain (a, p, hit1, 80), worstUnderPlain (a, p, hit2, 80)), -1.0, true);
    holdSameBits (what + ", one second on", a, p, second + static_cast<size_t> (rate));
}

// One runaway input sample (1e30), then 700 ms later a gain step that bursts. The levels
// the guard works from are clamped at +36 dBFS so that such a sample is forgotten in a
// fraction of a second; unclamped it would sit in the input level for seconds and the
// ceiling it gives would let anything through.
void checkBurstAfterARunawaySample (double rate, int block)
{
    const std::string what = label ("gain step +12 to -12 dB, 700 ms after a 1e30 sample", rate, block);
    const size_t second = eventSample (rate, block);
    const size_t b700 = static_cast<size_t> (0.7 * rate) / static_cast<size_t> (block) * static_cast<size_t> (block);
    const size_t spikeAt = second - b700;
    const Script sc {
        "spike", 2.5,
        [] (TapeMachineDSP& d, bool isPlain) { swissDefault (d); d.setInputGainDb (12.0f); d.setOutputGainDb (-12.0f); d.setAutoComp (! isPlain); },
        [second] (TapeMachineDSP& d, bool isPlain, size_t pos) {
            if (pos == second) { d.setInputGainDb (-12.0f); if (isPlain) d.setOutputGainDb (12.0f); }
        },
        [spikeAt] (size_t n) { return n == spikeAt ? 1.0e30f : 0.25f; } };
    Render a, p;
    runScript (sc, rate, block, a, p);
    const size_t quarter = a.at (250.0);
    const double plainSteady = std::max (p.peak (second - quarter, 0.0, 250.0), p.peak (second, 1250.0, 1500.0));
    hold (what, "plain burst over its steady peak, dB (control)", p.peak (second, 0.0, 500.0) - plainSteady, 1.0, true);
    const double allowed = std::max (a.peak (second - quarter, 0.0, 250.0), a.peak (second, 1250.0, 1500.0));
    hold (what, "linked peak over the louder of before and after, dB", a.peak (second, 0.0, 500.0) - allowed, 0.25);
    holdSameBits (what + ", one second on", a, p, second + static_cast<size_t> (rate));
}

// A gain step two blocks after the programme starts from nothing: the output has barely
// come out of the latency, so there is no level yet to hold anything to.
void checkChangeAtProgrammeStart (double rate, int block)
{
    const std::string what = label ("gain step in the first milliseconds of programme", rate, block);
    const size_t at = 2 * static_cast<size_t> (block);
    const Script sc {
        "start", 1.5,
        [] (TapeMachineDSP& d, bool isPlain) { swissDefault (d); d.setInputGainDb (0.0f); d.setOutputGainDb (0.0f); d.setAutoComp (! isPlain); },
        [at] (TapeMachineDSP& d, bool isPlain, size_t pos) {
            if (pos == at) { d.setInputGainDb (6.0f); if (isPlain) d.setOutputGainDb (-6.0f); }
        },
        [] (size_t) { return 0.25f; } };
    Render a, p;
    runScript (sc, rate, block, a, p);
    hold (what, "plain render peak, dBFS (it must not be silent)", p.peak (at, 0.0, 500.0), -30.0, true);
    hold (what, "linked level under the plain one in any 5 ms slot, dB", worstUnderPlain (a, p, at, 600), -1.0, true);
}
} // namespace

int main (int argc, char** argv)
{
    printValues = argc > 1 && std::strcmp (argv[1], "--print") == 0;

    checkFixedInverse (44100.0, 37, 2, 0, 9.0f);
    checkFixedInverse (48000.0, 512, 2, 1, -6.0f);
    checkFixedInverse (96000.0, 64, 2, 0, 0.0f);
    checkFixedInverse (48000.0, 64, 1, 1, 9.0f);

    // Bursting transitions. The guard is armed by a topology change and, separately, by an
    // Input jump over 3 dB, so each has a case where it is the only one of the two.
    const Transition gainStep     { "gain step +12 to -12 dB", swissDefault, 12.0f, swissDefault, -12.0f, 0.25f, 1.0 };
    const Transition presetSized  { "hot bus to clean deck", hotBus, 10.9f, cleanDeck, -9.1f, 0.25f, 20.0 };
    const Transition topologyOnly { "hot bus to clean deck, Input unchanged", hotBus, 6.0f, cleanDeck, 6.0f, 0.25f, 6.0 };
    // Loud source into a setting that compresses it: what was playing sits well under the
    // input, and the burst must be held to that, not to the input.
    const Transition compressed   { "hot bus to clean deck, loud source", hotBus, 12.0f, cleanDeck, 12.0f, 0.7f, 6.0 };
    // The guard works per sample, so the host block size must not matter: small blocks are
    // where a block-based guard let the burst through.
    for (const int block : { 37, 64, 512, 1024 })
    {
        checkBurst (gainStep, 48000.0, block);
        checkBurst (presetSized, 48000.0, block);
    }
    checkBurst (gainStep, 44100.0, 64);
    checkBurst (presetSized, 96000.0, 512);
    checkBurst (topologyOnly, 48000.0, 64);
    checkBurst (compressed, 48000.0, 64);
    checkSecondChange (48000.0, 64);

    // Armed, nothing to do.
    checkQuietStep ({ "gain step 0 to +4 dB", swissDefault, 0.0f, swissDefault, 4.0f, 0.25f, 0.0 }, 48000.0, 64);
    checkQuietStep ({ "gain step 0 to +4 dB, American", americanDefault, 0.0f, americanDefault, 4.0f, 0.25f, 0.0 }, 48000.0, 512);

    checkQuietStep ({ "gain step 0 to +4 dB, then the programme four times louder", swissDefault, 0.0f, swissDefault, 4.0f,
                      0.1f, 0.0, 0.4f }, 48000.0, 64);

    // Armed, nothing to do, on steady programme. Stage 0 is before prepare, 1 and 2 are one
    // and two seconds in; the readings start at stage 2.
    checkStaysClose ("Gain Link switched on", 48000.0, 64, [] (TapeMachineDSP& d, bool isPlain, int stage) {
        if (stage == 0) d.setAutoComp (false);
        if (stage == 2 && ! isPlain) d.setAutoComp (true);
    });
    checkStaysClose ("back from bypass", 48000.0, 64, [] (TapeMachineDSP& d, bool, int stage) {
        if (stage == 1) d.setBypass (true);
        if (stage == 2) d.setBypass (false);
    });
    checkStaysClose ("back from Thru", 48000.0, 512, [] (TapeMachineDSP& d, bool, int stage) {
        if (stage == 1) d.setSignalPath (3);
        if (stage == 2) d.setSignalPath (0);
    });

    // And why they are armed, with the other cases review broke.
    checkStaleStateOnTheWayBack (false, 48000.0, 64);
    checkStaleStateOnTheWayBack (true, 48000.0, 512);
    checkPresetFromUnlinked (48000.0, 64);
    checkSecondChangeAfterAHit (48000.0, 64);
    checkBurstAfterARunawaySample (48000.0, 64);
    checkChangeAtProgrammeStart (48000.0, 32);
    checkChangeAtProgrammeStart (48000.0, 64);

    if (failures == 0)
        std::printf ("GainLinkTest: all checks passed\n");
    return failures == 0 ? 0 : 1;
}
