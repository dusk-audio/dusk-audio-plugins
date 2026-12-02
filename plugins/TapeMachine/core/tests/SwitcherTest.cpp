// SwitcherTest: TapeMachineSwitcher, the two paths and the morph between them.
//
// What it holds, in the order of the checks:
//   - Nothing switched: the switcher is one TapeMachineDSP, bit for bit, whatever else is set
//     (knobs every block, tape type, EQ standard, signal path, head width).
//   - A switch (the machine, the speed or the calibration; with Gain Link on, a drop of Input
//     beyond 6 dB):
//       before the fade the output is the old path's, to the bit, the block of the wait included;
//       during it, the old path and a path started afresh on the new settings at the fade's
//       first block, mixed at equal gains along a raised cosine;
//       after it, that new path alone, to the bit.
//     On a chord the level never falls under the quieter nor rises over the louder of the two
//     settings by more than a fraction of a dB, and nothing clicks. No sample in a fade is
//     other than a finite number.
//   - A preset that arrives over two to five blocks is one fade, to the whole preset, also
//     when a later part does nothing but change the sign of two settings.
//   - A second switch during a fade, of the deck or a drop of Input, waits for its end and is
//     the next fade, and the incoming path takes nothing of it. reset() during a fade ends it.
//   - What a drop of Input is counted from: the Input a kept path took (a switch taken back is
//     no second fade), not one it did not take (a linked path kept through a rise that is taken
//     back starts no fade), and, when the drop is itself the switch waited for, the Input before
//     it (unlinked to linked with Input 20 dB down is one fade).
//   - Bypass and the Thru path are a fade, held sample by sample to the rule: the paths'
//     output to the input delayed, over 45 ms, and back onto a path started afresh on what is
//     asked for. The delay of the input is the path's own while the paths have a fifth of
//     the output or more, and moves to the latency under that. To the bit wherever the paths or the
//     delayed input are alone in the output, and within 1e-6 of the mix elsewhere. Switched
//     the other way before it is through, the fade turns round where it stands. Asked for in
//     a fade between two paths, it takes that fade's output with it, and a switch of the deck
//     that arrives on the way starts no fade. The latency reported is the paths' after every
//     block, passed through or not. The first block after prepare() and after reset() starts
//     on what is asked for. With the input delayed as the switcher delays it, no tone from
//     100 Hz to 16 kHz is more than 120 degrees from a path's output, on each deck at every speed.
//   - Input, Output and the link are never held back from a path that is unlinked, so a
//     preset whose level settings arrive blocks apart is off for as long as a single path
//     would be, not for the length of a wait and a fade: held against a single path fed the
//     same parts. A path that is linked is kept as it is.
//   - The deck switched on every block: through six other settings in turn, fades follow one
//     another and the programme stays; to another speed and back, nothing happens until it
//     stays.
//   - Input and output in the same memory, mono, a block larger than prepared for.
//   - The meters do not fall at the handover.
//   - Nothing is allocated in processBlock, fades included.
//
//   SwitcherTest            prints failures and a summary
//   SwitcherTest --print    every reading
#include "TapeMachineSwitcher.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <new>
#include <limits>
#include <random>
#include <string>
#include <vector>
#if defined (_WIN32)
 #include <malloc.h>
#endif

namespace
{
std::atomic<long> allocations { 0 };
}
void* operator new (std::size_t size)
{
    allocations.fetch_add (1, std::memory_order_relaxed);
    if (void* p = std::malloc (size == 0 ? 1 : size)) return p;
    throw std::bad_alloc();
}
void* operator new[] (std::size_t size) { return operator new (size); }
void operator delete (void* p) noexcept { std::free (p); }
void operator delete[] (void* p) noexcept { std::free (p); }
void operator delete (void* p, std::size_t) noexcept { std::free (p); }
void operator delete[] (void* p, std::size_t) noexcept { std::free (p); }
// The over-aligned forms count as well. (An allocation that went to malloc directly would not be seen.)
// The Windows C runtime has no aligned_alloc: its own pair there, each freed by its own.
namespace
{
void* allocateAligned (std::size_t alignment, std::size_t bytes) noexcept
{
   #if defined (_WIN32)
    return _aligned_malloc (bytes, alignment);
   #else
    return std::aligned_alloc (alignment, bytes);
   #endif
}
void freeAligned (void* p) noexcept
{
   #if defined (_WIN32)
    _aligned_free (p);
   #else
    std::free (p);
   #endif
}
}
void* operator new (std::size_t size, std::align_val_t alignment)
{
    allocations.fetch_add (1, std::memory_order_relaxed);
    const std::size_t a = static_cast<std::size_t> (alignment);
    if (void* p = allocateAligned (a, (std::max<std::size_t> (size, 1) + a - 1) / a * a)) return p;
    throw std::bad_alloc();
}
void* operator new[] (std::size_t size, std::align_val_t alignment) { return operator new (size, alignment); }
void operator delete (void* p, std::align_val_t) noexcept { freeAligned (p); }
void operator delete[] (void* p, std::align_val_t) noexcept { freeAligned (p); }
void operator delete (void* p, std::size_t, std::align_val_t) noexcept { freeAligned (p); }
void operator delete[] (void* p, std::size_t, std::align_val_t) noexcept { freeAligned (p); }

namespace
{
using duskaudio::TapeMachineDSP;
using duskaudio::TapeMachineSettings;
using duskaudio::TapeMachineSwitcher;
using Setting = std::function<void (TapeMachineSettings&)>;

int failures = 0;
bool printAll = false;

void hold (const std::string& what, bool ok, const std::string& reading)
{
    if (! ok) ++failures;
    if (! ok || printAll) std::printf ("%s %s: %s\n", ok ? "  ok" : "FAIL", what.c_str(), reading.c_str());
}
void holdAtMost (const std::string& what, const char* reading, double value, double bound)
{
    char text[200];
    std::snprintf (text, sizeof (text), "%s = %.3g (at most %.3g)", reading, value, bound);
    hold (what, value <= bound, text);
}
void holdAtLeast (const std::string& what, const char* reading, double value, double bound)
{
    char text[200];
    std::snprintf (text, sizeof (text), "%s = %.3g (at least %.3g)", reading, value, bound);
    hold (what, value >= bound, text);
}

const double kRate = 48000.0;

// The programme by sample position: a four-sine chord, the right channel lower and without
// the top partial.
void programme (std::size_t pos, float& left, float& right)
{
    static constexpr double freqs[4] = { 110.0, 440.0, 1200.0, 3300.0 };
    const double t = static_cast<double> (pos) / kRate;
    double all = 0.0, noTop = 0.0;
    for (int k = 0; k < 4; ++k)
    {
        const double v = std::sin (6.283185307179586 * freqs[k] * t);
        all += v;
        if (k < 3) noTop += v;
    }
    left  = static_cast<float> (0.25 * all / 4.0);
    right = static_cast<float> (0.20 * noTop / 3.0);
}

struct Render
{
    std::vector<float> left, right;
    explicit Render (std::size_t n = 0) : left (n), right (n) {}
};

// Runs blocks [first, last) of the programme through `engine`; `events (blockIndex)` before
// each block. The output lands at the blocks' own positions in `out`.
template <class Engine>
void run (Engine& engine, Render& out, int block, std::size_t first, std::size_t last,
          const std::function<void (std::size_t)>& events = {}, int channels = 2)
{
    const std::size_t n = static_cast<std::size_t> (block);
    std::vector<float> inL (n), inR (n);
    for (std::size_t b = first; b < last; ++b)
    {
        if (events) events (b);
        for (std::size_t i = 0; i < n; ++i) programme (b * n + i, inL[i], inR[i]);
        const float* ins[2] = { inL.data(), inR.data() };
        float* outs[2] = { out.left.data() + b * n, out.right.data() + b * n };
        engine.processBlock (ins, outs, channels, block);
    }
}

std::size_t differing (const Render& a, const Render& b, std::size_t from, std::size_t to, bool rightToo = true)
{
    std::size_t n = 0;
    for (std::size_t i = from; i < to; ++i)
        n += std::memcmp (&a.left[i], &b.left[i], sizeof (float)) != 0
             || (rightToo && std::memcmp (&a.right[i], &b.right[i], sizeof (float)) != 0);
    return n;
}
double toDb (double x) { return 20.0 * std::log10 (std::max (x, 1.0e-12)); }
double rmsDb (const Render& r, std::size_t from, std::size_t to)
{
    double acc = 0.0;
    for (std::size_t i = from; i < to; ++i) acc += static_cast<double> (r.left[i]) * r.left[i] + static_cast<double> (r.right[i]) * r.right[i];
    return toDb (std::sqrt (acc / static_cast<double> (std::max<std::size_t> (2 * (to - from), 1))));
}
double peakDb (const Render& r, std::size_t from, std::size_t to)
{
    float p = 0.0f;
    for (std::size_t i = from; i < to; ++i) p = std::max (p, std::max (std::abs (r.left[i]), std::abs (r.right[i])));
    return toDb (p);
}
double jumpDb (const Render& r, std::size_t from, std::size_t to)
{
    float j = 0.0f;
    for (std::size_t i = std::max<std::size_t> (from, 1); i < to; ++i) j = std::max (j, std::abs (r.left[i] - r.left[i - 1]));
    return toDb (j);
}

// --- settings -----------------------------------------------------------------------------
void swissDeck (TapeMachineSettings& d)
{
    d.setTapeMachine (0); d.setTapeSpeed (1); d.setTapeType (0); d.setCalibration (1);
    d.setInputGainDb (3.0f); d.setWow (0.0f); d.setFlutter (0.0f);
}
void americanDeck (TapeMachineSettings& d)
{
    d.setTapeMachine (1); d.setTapeSpeed (1); d.setTapeType (0); d.setCalibration (1);
    d.setInputGainDb (3.0f); d.setWow (0.0f); d.setFlutter (0.0f); d.setWowFlutterEnabled (false);
}
// A preset-sized change in three parts, the way tmApplyPreset orders them: the deck, then
// Input and bias, then the filters and the reproduce EQ.
void presetDeck (TapeMachineSettings& d)   { d.setTapeMachine (1); d.setTapeSpeed (2); d.setTapeType (1); d.setCalibration (3); d.setHeadWidth (2); }
void presetLevel (TapeMachineSettings& d)  { d.setInputGainDb (-4.0f); d.setAutoCal (false); d.setBias (42.0f); }
void presetTone (TapeMachineSettings& d)   { d.setHighpassHz (40.0f); d.setLowpassHz (14000.0f); d.setReproLf (2.0f); d.setReproHf (-3.0f); d.setReproSubBell (6.0f); }

// Two settings whose Input and Output are 20 dB apart and cancel, linked and unlinked.
void hotUnlinked (TapeMachineSettings& d)   { swissDeck (d); d.setAutoComp (false); d.setInputGainDb (10.9f); d.setOutputGainDb (-10.9f); }
void quietUnlinked (TapeMachineSettings& d) { swissDeck (d); d.setAutoComp (false); d.setInputGainDb (-9.1f); d.setOutputGainDb (9.1f); }
void hotLinked (TapeMachineSettings& d)     { swissDeck (d); d.setInputGainDb (10.9f); d.setOutputGainDb (-10.9f); }
void quietLinked (TapeMachineSettings& d)   { swissDeck (d); d.setInputGainDb (-9.1f); d.setOutputGainDb (9.1f); }

const std::size_t kSwitchBlockAt = 750;     // the block a switch arrives in, at block 64: 1 s

// --- nothing switched ---------------------------------------------------------------------
void checkOnePath (const char* name, const Setting& setup, const std::function<void (TapeMachineSettings&, std::size_t)>& events, int block = 64, int channels = 2)
{
    const std::size_t blocks = static_cast<std::size_t> (kRate * 1.5) / static_cast<std::size_t> (block);
    TapeMachineSwitcher switcher;
    TapeMachineDSP single;
    setup (switcher); setup (single);
    switcher.prepare (kRate, block);
    single.prepare (kRate, block);
    Render ofSwitcher (blocks * static_cast<std::size_t> (block)), ofSingle (ofSwitcher.left.size());
    run (switcher, ofSwitcher, block, 0, blocks, [&] (std::size_t b) { events (switcher, b); }, channels);
    run (single, ofSingle, block, 0, blocks, [&] (std::size_t b) { events (single, b); }, channels);
    hold (name, peakDb (ofSingle, 0, ofSingle.left.size()) > -60.0, "the single path's render is not silent");
    hold (name, differing (ofSwitcher, ofSingle, 0, ofSingle.left.size(), channels == 2) == 0,
          std::to_string (differing (ofSwitcher, ofSingle, 0, ofSingle.left.size(), channels == 2)) + " samples differ from one TapeMachineDSP (must be 0)");
    hold (name, switcher.fadesStarted() == 0, std::to_string (switcher.fadesStarted()) + " fades started (must be 0)");
    hold (name, switcher.latencySamples() == single.latencySamples() && single.latencySamples() > 0, "the reported latency is the single path's");
}

// --- a switch -----------------------------------------------------------------------------
// `parts[k]` is set in block kSwitchBlockAt + k. The fade is expected to start `wait` blocks
// after the first part, on everything set by then.
struct Switched
{
    Render ofSwitcher, ofOld, ofNew, ofNewFromTheStart;
    std::size_t fadeFirst = 0, fadeEnd = 0;     // samples
    int fades = 0;
};
Switched checkSwitch (const char* name, const Setting& before, const std::vector<Setting>& parts, int wait, int block = 64, bool readings = false)
{
    const std::size_t n = static_cast<std::size_t> (block);
    const std::size_t at = kSwitchBlockAt * 64 / n;
    const std::size_t blocks = at + static_cast<std::size_t> (kRate * 1.0) / n;
    const std::size_t total = blocks * n;
    const std::size_t fadeBlock = at + static_cast<std::size_t> (wait);
    const std::size_t fadeLen = static_cast<std::size_t> (TapeMachineSwitcher::kFadeSec * static_cast<float> (kRate));
    const std::string what = std::string (name) + ", block " + std::to_string (block);

    Switched s;
    s.ofSwitcher = Render (total); s.ofOld = Render (total); s.ofNew = Render (total); s.ofNewFromTheStart = Render (total);
    s.fadeFirst = fadeBlock * n; s.fadeEnd = s.fadeFirst + fadeLen;

    const auto partsUpTo = [&] (TapeMachineSettings& d, std::size_t count) { for (std::size_t k = 0; k < std::min (count, parts.size()); ++k) parts[k] (d); };

    TapeMachineSwitcher switcher;
    before (switcher);
    switcher.prepare (kRate, block);
    run (switcher, s.ofSwitcher, block, 0, blocks, [&] (std::size_t b) { if (b >= at && b - at < parts.size()) parts[b - at] (switcher); });
    s.fades = switcher.fadesStarted();

    TapeMachineDSP old;
    before (old);
    old.prepare (kRate, block);
    run (old, s.ofOld, block, 0, blocks);

    // The new path as the switcher starts it: everything set up to the fade's first block,
    // prepared there, and from then on whatever is set later.
    TapeMachineDSP fresh;
    before (fresh);
    partsUpTo (fresh, static_cast<std::size_t> (wait) + 1);
    fresh.prepare (kRate, block);
    run (fresh, s.ofNew, block, fadeBlock, blocks, [&] (std::size_t b) { if (b > fadeBlock && b - at < parts.size()) parts[b - at] (fresh); });

    TapeMachineDSP twin;
    before (twin);
    partsUpTo (twin, parts.size());
    twin.prepare (kRate, block);
    run (twin, s.ofNewFromTheStart, block, 0, blocks);

    hold (what, s.fades == 1, std::to_string (s.fades) + " fades started (must be 1)");
    hold (what, differing (s.ofSwitcher, s.ofOld, 0, s.fadeFirst) == 0,
          std::to_string (differing (s.ofSwitcher, s.ofOld, 0, s.fadeFirst)) + " samples before the fade differ from the old path (must be 0)");
    hold (what, differing (s.ofSwitcher, s.ofNew, s.fadeEnd, total) == 0,
          std::to_string (differing (s.ofSwitcher, s.ofNew, s.fadeEnd, total)) + " samples after the fade differ from a path started afresh at its first block (must be 0)");
    double worst = 0.0, moved = 0.0;
    std::size_t notNumbers = 0;     // a distance that is not a number would not show in `worst`
    for (std::size_t i = s.fadeFirst; i < s.fadeEnd; ++i)
    {
        const float t = static_cast<float> (i - s.fadeFirst) / static_cast<float> (fadeLen);
        const float g = 0.5f - 0.5f * std::cos (3.14159265358979f * t);
        const double offLeft  = std::abs (static_cast<double> (s.ofSwitcher.left[i]) - (s.ofOld.left[i] + g * (s.ofNew.left[i] - s.ofOld.left[i])));
        const double offRight = std::abs (static_cast<double> (s.ofSwitcher.right[i]) - (s.ofOld.right[i] + g * (s.ofNew.right[i] - s.ofOld.right[i])));
        notNumbers += ! std::isfinite (offLeft) || ! std::isfinite (offRight);
        worst = std::max (worst, std::max (offLeft, offRight));
        moved = std::max (moved, std::abs (static_cast<double> (s.ofNew.left[i]) - s.ofOld.left[i]));
    }
    hold (what, notNumbers == 0, std::to_string (notNumbers) + " samples in the fade are not finite, in the switcher or in a path (must be 0)");
    holdAtMost (what, "largest distance, in the fade, from the two paths mixed at equal gains along a raised cosine", worst, 1.0e-6);
    holdAtLeast (what, "largest distance between the two paths in the fade (they must differ, or the mix holds nothing)", moved, 1.0e-3);

    if (readings)
    {
        // Against the two settings held from the start: `ofOld` and `ofNewFromTheStart`.
        const std::size_t latency = 62, zero = s.fadeFirst + latency, ms = static_cast<std::size_t> (kRate / 1000.0);
        double dip = 0.0, bump = 0.0;
        for (std::size_t m = 0; m < 300; ++m)
        {
            const std::size_t a = zero + m * ms, b = a + 5 * ms;
            const double now = rmsDb (s.ofSwitcher, a, b), o = rmsDb (s.ofOld, a, b), nw = rmsDb (s.ofNewFromTheStart, a, b);
            dip = std::min (dip, now - std::min (o, nw));
            bump = std::max (bump, now - std::max (o, nw));
        }
        holdAtLeast (what, "lowest 5 ms under the quieter of the two settings, dB", dip, -0.5);
        holdAtMost (what, "highest 5 ms over the louder of the two settings, dB", bump, 0.2);
        holdAtMost (what, "peak in the 200 ms after the fade's start over the louder of before and settled, dB",
                    peakDb (s.ofSwitcher, zero, zero + 200 * ms) - std::max (peakDb (s.ofSwitcher, zero - 250 * ms, zero), peakDb (s.ofSwitcher, zero + 750 * ms, zero + 900 * ms)), 0.2);
        holdAtMost (what, "largest sample jump in the 200 ms after the fade's start over the largest before and settled, dB",
                    jumpDb (s.ofSwitcher, zero, zero + 200 * ms) - std::max (jumpDb (s.ofSwitcher, zero - 250 * ms, zero), jumpDb (s.ofSwitcher, zero + 750 * ms, zero + 900 * ms)), 0.5);
    }
    return s;
}

// --- a second switch during a fade ---------------------------------------------------------
// Ten blocks into a fade to another calibration: the machine, the speed and the reproduce EQ,
// together. The incoming path takes none of it, the reproduce EQ included.
void checkSecondSwitch()
{
    const int block = 64;
    const std::size_t n = 64, at = kSwitchBlockAt, second = at + 10, blocks = at + 750, total = blocks * n;
    const std::size_t fadeLen = static_cast<std::size_t> (TapeMachineSwitcher::kFadeSec * static_cast<float> (kRate));
    const std::size_t firstFade = (at + 1) * n, firstEnd = firstFade + fadeLen;
    const char* what = "a second switch ten blocks into a fade";

    TapeMachineSwitcher switcher;
    swissDeck (switcher);
    switcher.prepare (kRate, block);
    Render out (total), ofFirst (total), ofSecond (total);
    int fadesAtFirstEnd = -1;
    run (switcher, out, block, 0, blocks, [&] (std::size_t b) {
        if (b == at) switcher.setCalibration (3);
        if (b == second) { switcher.setTapeMachine (1); switcher.setTapeSpeed (2); switcher.setReproHf (4.0f); }
        if (b * n >= firstEnd && fadesAtFirstEnd < 0) fadesAtFirstEnd = switcher.fadesStarted();
    });
    TapeMachineDSP first;       // the first fade's incoming path, as it was started
    swissDeck (first); first.setCalibration (3);
    first.prepare (kRate, block);
    run (first, ofFirst, block, at + 1, blocks);
    // The second fade starts in the block after the first one's end, one block of waiting later.
    const std::size_t firstEndBlock = (firstEnd + n - 1) / n;
    const std::size_t secondFadeBlock = firstEndBlock + 1;
    TapeMachineDSP last;
    swissDeck (last); last.setCalibration (3); last.setTapeMachine (1); last.setTapeSpeed (2); last.setReproHf (4.0f);
    last.prepare (kRate, block);
    run (last, ofSecond, block, secondFadeBlock, blocks);

    hold (what, fadesAtFirstEnd == 1, std::to_string (fadesAtFirstEnd) + " fades started by the end of the first (must be 1)");
    hold (what, switcher.fadesStarted() == 2, std::to_string (switcher.fadesStarted()) + " fades started in all (must be 2)");
    hold (what, differing (out, ofFirst, firstEnd, secondFadeBlock * n) == 0,
          std::to_string (differing (out, ofFirst, firstEnd, secondFadeBlock * n)) + " samples between the fades differ from the first fade's path as it was started (must be 0)");
    hold (what, differing (out, ofSecond, secondFadeBlock * n + fadeLen, total) == 0,
          std::to_string (differing (out, ofSecond, secondFadeBlock * n + fadeLen, total)) + " samples after the second fade differ from a path started afresh there (must be 0)");
}

// A knob moved during a fade, with no second switch: the incoming path takes it, and the
// levels it is compared with from then on are the ones it was given. Input goes down by 4 dB
// ten blocks into a fade and by another 4 dB fifteen blocks later, still in it: two knob
// moves, one fade (8 dB from where the fade started would be a switch).
void checkKnobsInAFade()
{
    const int block = 64;
    const std::size_t n = 64, at = kSwitchBlockAt, blocks = at + 750, total = blocks * n;
    const std::size_t fadeLen = static_cast<std::size_t> (TapeMachineSwitcher::kFadeSec * static_cast<float> (kRate));
    const char* what = "Input down by 4 dB twice in a fade";
    const auto events = [&] (TapeMachineSettings& d, std::size_t b) {
        if (b == at + 10) { d.setInputGainDb (-1.0f); d.setReproHf (4.0f); }
        if (b == at + 25) d.setInputGainDb (-5.0f);
    };
    TapeMachineSwitcher switcher;
    swissDeck (switcher);
    switcher.prepare (kRate, block);
    Render out (total), ofNew (total);
    run (switcher, out, block, 0, blocks, [&] (std::size_t b) { if (b == at) switcher.setCalibration (3); events (switcher, b); });
    TapeMachineDSP fresh;
    swissDeck (fresh); fresh.setCalibration (3);
    fresh.prepare (kRate, block);
    run (fresh, ofNew, block, at + 1, blocks, [&] (std::size_t b) { events (fresh, b); });
    hold (what, switcher.fadesStarted() == 1, std::to_string (switcher.fadesStarted()) + " fades started (must be 1)");
    hold (what, differing (out, ofNew, (at + 1) * n + fadeLen, total) == 0,
          std::to_string (differing (out, ofNew, (at + 1) * n + fadeLen, total)) + " samples after the fade differ from the incoming path given the same knob moves (must be 0)");
}

// A level given to the incoming path while a second switch is asked for is the level that
// path is on from then. Unlinked, ten blocks into a fade: another speed, and Input 20 dB
// lower. A block later the speed is taken back and Gain Link turned on. Nothing is left to
// switch then: the incoming path has that Input already, and the link goes to it as any
// setting does. (Counted from the Input the fade started on, it would be a drop of 20 dB
// with the link on, and a second fade.)
void checkSwitchTakenBack()
{
    const int block = 64;
    const std::size_t n = 64, at = kSwitchBlockAt, second = at + 10, blocks = at + 750, total = blocks * n;
    const std::size_t fadeLen = static_cast<std::size_t> (TapeMachineSwitcher::kFadeSec * static_cast<float> (kRate));
    const char* what = "unlinked, a second switch with Input 20 dB down in a fade, taken back a block later with the link on";
    TapeMachineSwitcher switcher;
    hotUnlinked (switcher);
    switcher.prepare (kRate, block);
    Render out (total), ofNew (total);
    run (switcher, out, block, 0, blocks, [&] (std::size_t b) {
        if (b == at) switcher.setCalibration (3);
        if (b == second) { switcher.setTapeSpeed (2); switcher.setInputGainDb (-9.1f); }
        if (b == second + 1) { switcher.setTapeSpeed (1); switcher.setAutoComp (true); }
    });
    TapeMachineDSP fresh;       // the fade's incoming path: Input in the one block, the link in the next
    hotUnlinked (fresh); fresh.setCalibration (3);
    fresh.prepare (kRate, block);
    run (fresh, ofNew, block, at + 1, blocks, [&] (std::size_t b) {
        if (b == second) fresh.setInputGainDb (-9.1f);
        if (b == second + 1) fresh.setAutoComp (true);
    });
    hold (what, switcher.fadesStarted() == 1, std::to_string (switcher.fadesStarted()) + " fades started (must be 1)");
    hold (what, differing (out, ofNew, (at + 1) * n + fadeLen, total) == 0,
          std::to_string (differing (out, ofNew, (at + 1) * n + fadeLen, total)) + " samples after the fade differ from the incoming path given that Input and then the link (must be 0)");
}

// --- what later drops of Input are counted from -----------------------------------------------
// From an unlinked setting to the link on with Input 20 dB lower, nothing else changed, in one
// block: the drop is the switch. The kept path takes the Input with the link (its own clean
// start) and the switch is still there to wait for: one fade, to a path started afresh on the
// new settings at the fade's first block. (Counted from the Input the kept path took, there
// would be no switch left, and no fade.)
void checkUnlinkedToLinkedDrop()
{
    const int block = 64;
    const std::size_t n = 64, at = kSwitchBlockAt, blocks = at + 750, total = blocks * n;
    const std::size_t fadeLen = static_cast<std::size_t> (TapeMachineSwitcher::kFadeSec * static_cast<float> (kRate));
    const char* what = "unlinked to the link on with Input 20 dB down, in one block";
    TapeMachineSwitcher switcher;
    hotUnlinked (switcher);
    switcher.prepare (kRate, block);
    Render out (total), ofNew (total);
    run (switcher, out, block, 0, blocks, [&] (std::size_t b) { if (b == at) { switcher.setAutoComp (true); switcher.setInputGainDb (-9.1f); } });
    TapeMachineDSP fresh;       // the fade's incoming path, started a block after the change
    hotUnlinked (fresh); fresh.setAutoComp (true); fresh.setInputGainDb (-9.1f);
    fresh.prepare (kRate, block);
    run (fresh, ofNew, block, at + 1, blocks);
    hold (what, switcher.fadesStarted() == 1, std::to_string (switcher.fadesStarted()) + " fades started (must be 1)");
    hold (what, differing (out, ofNew, (at + 1) * n + fadeLen, total) == 0,
          std::to_string (differing (out, ofNew, (at + 1) * n + fadeLen, total)) + " samples after the fade differ from a path started afresh at its first block (must be 0)");
}

// A linked path kept for a switch takes no Input, so a new Input asked for meanwhile is not
// what it is on. Linked, another speed and Input 10 dB higher in one block, both taken back in
// the next: nothing is left to switch, no fade, and the output is that of a path that was
// never touched. (Counted from the Input that was asked for, the way back would be a drop of
// 10 dB with the link on, and a fade.)
void checkLinkedRiseTakenBack()
{
    const int block = 64;
    const std::size_t n = 64, at = kSwitchBlockAt, blocks = at + 750, total = blocks * n;
    const char* what = "linked, another speed with Input 10 dB up, both taken back a block later";
    TapeMachineSwitcher switcher;
    swissDeck (switcher);
    switcher.prepare (kRate, block);
    Render out (total), ofSingle (total);
    run (switcher, out, block, 0, blocks, [&] (std::size_t b) {
        if (b == at) { switcher.setTapeSpeed (2); switcher.setInputGainDb (13.0f); }
        if (b == at + 1) { switcher.setTapeSpeed (1); switcher.setInputGainDb (3.0f); }
    });
    TapeMachineDSP single;
    swissDeck (single);
    single.prepare (kRate, block);
    run (single, ofSingle, block, 0, blocks);
    hold (what, switcher.fadesStarted() == 0, std::to_string (switcher.fadesStarted()) + " fades started (must be 0)");
    hold (what, differing (out, ofSingle, 0, total) == 0,
          std::to_string (differing (out, ofSingle, 0, total)) + " samples differ from a path that was never touched (must be 0)");
}


// --- the passthrough ----------------------------------------------------------------------
// One TapeMachineDSP's output over blocks [first, last) into `wet`: set up, prepared, and
// given `events` before each block.
void pathInto (Render& wet, int block, std::size_t first, std::size_t last, const Setting& setup,
               const std::function<void (TapeMachineSettings&, std::size_t)>& events = {}, int channels = 2)
{
    TapeMachineDSP path;
    setup (path);
    path.prepare (kRate, block);
    run (path, wet, block, first, last, [&] (std::size_t b) { if (events) events (path, b); }, channels);
}

// A run of the switcher through bypass and Thru, held sample by sample to the rule, which is
// worked out here on its own: one position for the paths' share of the output (0 to 45 ms),
// each sample taking it one step towards what is asked for, along a raised cosine; the rest
// of the output is the input delayed by the path's delay while that share is 0.2 or more,
// and by the latency plus share / 0.2 of what the path's delay has over it under that, read
// between two samples.
// `wet` is what the paths put out wherever they are in the mix; the caller makes it from
// paths of its own. Where the paths or the delayed input are alone it must be there to the bit.
struct ThroughCase
{
    std::string name;
    Setting setup;
    std::function<void (TapeMachineSettings&, std::size_t)> events;
    std::size_t blocks = 0;
    int block = 64;
    int prepared = 0;           // the block size prepared for, when smaller than `block`
    int channels = 2;
    bool inPlace = false;       // the host hands over the same memory for input and output
    int fades = 0;              // fades between paths expected
    bool mixed = true;          // whether a fade through the passthrough is expected at all
    Setting newestAtStart = {}; // the settings of the newest path when the fade begins, if not those asked for then
    std::size_t resetAt = 0;    // reset() is called before this block's events (0: never)
};
void checkThrough (const ThroughCase& c, const Render& wet)
{
    const std::size_t n = static_cast<std::size_t> (c.block);
    const int wetLen = static_cast<int> (TapeMachineSwitcher::kThroughFadeSec * static_cast<float> (kRate));
    const auto gain = [] (int pos, int len) { return pos <= 0 ? 0.0 : pos >= len ? 1.0 : 0.5 - 0.5 * std::cos (3.141592653589793 * pos / len); };
    TapeMachineSwitcher switcher;
    TapeMachineSettings shadow;         // the same events, to know what is asked for
    c.setup (switcher); c.setup (shadow);
    switcher.prepare (kRate, c.prepared > 0 ? c.prepared : c.block);
    int latency = 0;
    {
        TapeMachineDSP path;
        swissDeck (path);
        path.prepare (kRate, c.block);
        latency = path.latencySamples();
    }
    // After reset() nothing of the input before it is left.
    std::size_t inputFrom = 0;
    const auto dryAt = [] (std::size_t pos, int ch) { float l, r; programme (pos, l, r); return ch == 0 ? l : r; };
    const auto lateAt = [&] (std::size_t pos, std::size_t by, int ch) { return pos >= inputFrom + by ? dryAt (pos - by, ch) : 0.0f; };
    // What the path's delay has over the latency, for the settings of the newest path when the fade began.
    int excess = 0;
    bool wasMixing = false;

    std::vector<float> bufL (n), bufR (n), outL (n), outR (n);
    int wetPos = 0;
    std::size_t notWet = 0, notLate = 0, inAMix = 0, latencyOff = 0, notFinite = 0, pureWet = 0, pureLate = 0, fadingThrough = 0;
    double worst = 0.0;
    for (std::size_t b = 0; b < c.blocks; ++b)
    {
        const bool isReset = c.resetAt > 0 && b == c.resetAt;
        if (isReset) switcher.reset();
        if (c.events) { c.events (switcher, b); c.events (shadow, b); }
        const bool through = shadow.isPassthrough();
        // The first block, and the first after reset(), starts on what is asked for.
        if (b == 0 || isReset) { wetPos = through ? 0 : wetLen; wasMixing = false; }
        if (isReset) inputFrom = b * n;
        const auto isMixing = [&] { return wetPos != (through ? 0 : wetLen); };
        if (isMixing() && ! wasMixing)
        {
            TapeMachineSettings kept;
            if (c.newestAtStart) c.newestAtStart (kept);
            excess = switcher.pathDelaySamples (c.newestAtStart ? kept : shadow) - latency;
        }
        const bool passedThrough = through && wetPos == 0;      // for the whole of this block
        for (std::size_t i = 0; i < n; ++i) programme (b * n + i, bufL[i], bufR[i]);
        const float* ins[2] = { bufL.data(), bufR.data() };
        float* outs[2] = { c.inPlace ? bufL.data() : outL.data(), c.inPlace ? bufR.data() : outR.data() };
        switcher.processBlock (ins, outs, c.channels, c.block);
        for (std::size_t i = 0; i < n; ++i)
        {
            const std::size_t pos = b * n + i;
            const double w = gain (wetPos, wetLen);
            const double more = excess * std::min (1.0, w / static_cast<double> (TapeMachineSwitcher::kSlideBelow));
            const std::size_t whole = static_cast<std::size_t> (more), by = static_cast<std::size_t> (latency) + whole;
            const double part = more - static_cast<double> (whole);
            for (int ch = 0; ch < c.channels; ++ch)
            {
                const float got = outs[ch][i], late = lateAt (pos, static_cast<std::size_t> (latency), ch);
                const float ofPaths = ch == 0 ? wet.left[pos] : wet.right[pos];
                notFinite += ! std::isfinite (got);
                if (w >= 1.0)      { ++pureWet;  notWet  += std::memcmp (&got, &ofPaths, sizeof (float)) != 0; }
                else if (w <= 0.0) { ++pureLate; notLate += std::memcmp (&got, &late, sizeof (float)) != 0; }
                else
                {
                    ++inAMix;
                    const double side = static_cast<double> (lateAt (pos, by, ch)) + part * (static_cast<double> (lateAt (pos, by + 1, ch)) - lateAt (pos, by, ch));
                    worst = std::max (worst, std::abs (static_cast<double> (got) - (side + w * (static_cast<double> (ofPaths) - side))));
                }
            }
            if (through) { if (wetPos > 0) --wetPos; }
            else         { if (wetPos < wetLen) ++wetPos; }
        }
        wasMixing = isMixing();     // as the block leaves it: a fade that ended in it is over
        // The latency is the paths', passed through or not.
        latencyOff += switcher.latencySamples() != latency;
        // Passed through for a whole block, no two paths are being faded any more.
        fadingThrough += passedThrough && switcher.isFading();
    }
    hold (c.name, latency > 0 && peakDb (wet, 0, wet.left.size()) > -60.0, "the paths have a latency and their render is not silent");
    hold (c.name, notFinite == 0, std::to_string (notFinite) + " samples that are not finite numbers (must be 0)");
    hold (c.name, notWet == 0, std::to_string (notWet) + " of " + std::to_string (pureWet) + " samples of the paths alone differ from them (must be 0)");
    hold (c.name, notLate == 0, std::to_string (notLate) + " of " + std::to_string (pureLate) + " samples of the delayed input alone differ from it (must be 0)");
    holdAtMost (c.name, "largest difference from the mix the rule gives, linear", worst, 1.0e-6);
    hold (c.name, (inAMix > 0) == c.mixed, std::to_string (inAMix) + " samples in a mix (" + (c.mixed ? "must be more than 0)" : "must be 0)"));
    hold (c.name, latencyOff == 0, std::to_string (latencyOff) + " blocks after which the latency reported is not the paths' (must be 0)");
    hold (c.name, switcher.fadesStarted() == c.fades, std::to_string (switcher.fadesStarted()) + " fades between paths (must be " + std::to_string (c.fades) + ")");
    hold (c.name, fadingThrough == 0, std::to_string (fadingThrough) + " blocks passed through with a fade between two paths still running (must be 0)");
    hold (c.name, ! switcher.isFadingThrough() && ! switcher.isFading(), "nothing is fading at the end");
}

void checkThroughOnAndOff()
{
    // The length of the fade: the 45 ms the reference decks take for power and bypass.
    hold ("the length of the fade through the passthrough", TapeMachineSwitcher::kThroughFadeSec == 0.045f && TapeMachineSwitcher::kSlideBelow == 0.2f,
          "45 ms, and the delay moves while the paths' gain is under 0.2");
    const auto bypassOn  = [] (std::size_t at) { return [at] (TapeMachineSettings& d, std::size_t b) { if (b == at) d.setBypass (true); }; };
    const auto bypassed  = [] (TapeMachineSettings& d) { swissDeck (d); d.setBypass (true); };
    // On: the running path to the delayed input. In stereo and mono, with host
    // blocks of 64, 37 and 512, with the same memory for input and output, and with a host
    // block larger than the one prepared for.
    struct Shape { int block, prepared, channels; bool inPlace; };
    for (const Shape& sh : { Shape { 64, 0, 2, false }, Shape { 37, 0, 2, false }, Shape { 512, 0, 2, false }, Shape { 64, 0, 1, false },
                             Shape { 64, 0, 2, true }, Shape { 1024, 256, 2, false }, Shape { 1024, 256, 2, true } })
    {
        const int pathBlock = sh.prepared > 0 ? sh.prepared : sh.block;
        const std::size_t n = static_cast<std::size_t> (sh.block), per = n / static_cast<std::size_t> (pathBlock);
        const std::size_t at = 24000 / n, blocks = at + 24000 / n;
        const std::string shape = ", block " + std::to_string (sh.block) + (sh.prepared > 0 ? " prepared for " + std::to_string (sh.prepared) : "")
                                  + (sh.channels == 1 ? ", mono" : "") + (sh.inPlace ? ", input and output in the same memory" : "");
        {
            Render wet (blocks * n);
            pathInto (wet, pathBlock, 0, blocks * per, swissDeck, {}, sh.channels);
            checkThrough ({ "bypass on" + shape, swissDeck, bypassOn (at), blocks, sh.block, sh.prepared, sh.channels, sh.inPlace }, wet);
        }
        {   // Off: the delayed input to a path started afresh when the way back begins.
            Render wet (blocks * n);
            pathInto (wet, pathBlock, at * per, blocks * per, swissDeck, {}, sh.channels);
            checkThrough ({ "bypass off" + shape, bypassed, [at] (TapeMachineSettings& d, std::size_t b) { if (b == at) d.setBypass (false); },
                            blocks, sh.block, sh.prepared, sh.channels, sh.inPlace }, wet);
        }
    }
    const int block = 64;
    const std::size_t n = 64, at = kSwitchBlockAt, blocks = at + 400;
    {   // The Thru path, asked for on the Input path: the path goes on as it was, on the Input path.
        const Setting onInput = [] (TapeMachineSettings& d) { americanDeck (d); d.setSignalPath (2); };
        Render wet (blocks * n);
        pathInto (wet, block, 0, blocks, onInput);
        checkThrough ({ "the Thru path on, from the Input path", onInput, [] (TapeMachineSettings& d, std::size_t b) { if (b == at) d.setSignalPath (3); },
                        blocks, block, 0, 2, false, 0, true, onInput }, wet);
        Render back (blocks * n);
        pathInto (back, block, at, blocks, onInput);
        checkThrough ({ "the Thru path off, to the Input path", [] (TapeMachineSettings& d) { americanDeck (d); d.setSignalPath (3); },
                        [] (TapeMachineSettings& d, std::size_t b) { if (b == at) d.setSignalPath (2); }, blocks }, back);
    }
    {   // Off together with a switch of the deck (a preset loaded on the Thru path sets the path
        // and the deck together), and with the deck switched while passed through: the path that
        // comes in is started on all of it, and there is no fade between paths.
        const Setting newDeck = [] (TapeMachineSettings& d) { swissDeck (d); d.setTapeMachine (1); d.setTapeSpeed (2); d.setCalibration (3); };
        Render wet (blocks * n);
        pathInto (wet, block, at, blocks, newDeck);
        checkThrough ({ "the Thru path off together with the machine, the speed and the calibration",
                        [] (TapeMachineSettings& d) { swissDeck (d); d.setSignalPath (3); },
                        [] (TapeMachineSettings& d, std::size_t b) { if (b == at) { d.setSignalPath (0); d.setTapeMachine (1); d.setTapeSpeed (2); d.setCalibration (3); } },
                        blocks }, wet);
        Render both (blocks * n);
        pathInto (both, block, 0, blocks, swissDeck);
        pathInto (both, block, at + 200, blocks, newDeck);
        checkThrough ({ "bypass on, the deck switched while passed through, bypass off", swissDeck,
                        [] (TapeMachineSettings& d, std::size_t b) {
                            if (b == at) d.setBypass (true);
                            if (b == at + 100) { d.setTapeMachine (1); d.setTapeSpeed (2); d.setCalibration (3); }
                            if (b == at + 200) d.setBypass (false);
                        }, blocks }, both);
    }
    {   // Into the passthrough together with a switch of the deck: no fade between paths is
        // started for it, the path goes out as it was.
        Render wet (blocks * n);
        pathInto (wet, block, 0, blocks, swissDeck);
        checkThrough ({ "bypass on together with the calibration", swissDeck,
                        [] (TapeMachineSettings& d, std::size_t b) { if (b == at) { d.setBypass (true); d.setCalibration (3); } }, blocks }, wet);
        // With the American deck at 3.75 IPS, the one deck and speed with a delay of its own:
        // the delayed input stays in step with the path that is going out, the Swiss one.
        checkThrough ({ "bypass on together with the machine and the speed", swissDeck,
                        [] (TapeMachineSettings& d, std::size_t b) { if (b == at) { d.setBypass (true); d.setTapeMachine (1); d.setTapeSpeed (3); } },
                        blocks, 64, 0, 2, false, 0, true, swissDeck }, wet);
    }
    {   // With the lowpass engaged the delayed input is later by the filter's own delay, and
        // with the lowpass moved in the block that asks for bypass, by that of the new
        // setting: a path that is going out takes everything but a switch of the deck.
        const Setting dull = [] (TapeMachineSettings& d) { americanDeck (d); d.setLowpassHz (8000.0f); };
        Render wet (blocks * n);
        pathInto (wet, block, 0, blocks, dull);
        checkThrough ({ "bypass on, the American deck with the lowpass at 8 kHz", dull,
                        [] (TapeMachineSettings& d, std::size_t b) { if (b == kSwitchBlockAt) d.setBypass (true); }, blocks }, wet);
        const auto duller = [] (TapeMachineSettings& d, std::size_t b) { if (b == kSwitchBlockAt) d.setLowpassHz (5000.0f); };
        Render moved (blocks * n);
        pathInto (moved, block, 0, blocks, dull, duller);
        checkThrough ({ "bypass on together with the lowpass from 8 to 5 kHz", dull,
                        [duller] (TapeMachineSettings& d, std::size_t b) { duller (d, b); if (b == kSwitchBlockAt) d.setBypass (true); }, blocks }, moved);
    }
    {   // Gain Link off, and both levels moved in the block that asks for bypass together with
        // a switch of the deck: the path that goes out is kept from the switch but not from
        // the levels, as an unlinked path never is.
        const Setting unlinked = [] (TapeMachineSettings& d) { swissDeck (d); d.setAutoComp (false); d.setInputGainDb (3.0f); d.setOutputGainDb (-3.0f); };
        const auto levels = [] (TapeMachineSettings& d, std::size_t b) { if (b == kSwitchBlockAt) { d.setInputGainDb (-1.0f); d.setOutputGainDb (1.0f); } };
        Render wet (blocks * n);
        pathInto (wet, block, 0, blocks, unlinked, levels);
        checkThrough ({ "Gain Link off: bypass on together with the calibration and both levels", unlinked,
                        [levels] (TapeMachineSettings& d, std::size_t b) { levels (d, b); if (b == kSwitchBlockAt) { d.setBypass (true); d.setCalibration (3); } },
                        blocks }, wet);
    }
    // Bypass off together with the calibration, and the Thru path off together with the
    // machine and the speed, at host blocks of 64 and 512.
    for (const int size : { 64, 512 })
        for (const bool thru : { false, true })
        {
            const std::size_t m = static_cast<std::size_t> (size), from = 24000 / m, count = from + 24000 / m;
            const Setting through = [thru] (TapeMachineSettings& d) { swissDeck (d); if (thru) d.setSignalPath (3); else d.setBypass (true); };
            const Setting after = [thru] (TapeMachineSettings& d) {
                swissDeck (d);
                if (thru) { d.setTapeMachine (1); d.setTapeSpeed (2); } else d.setCalibration (3);
            };
            Render wet (count * m);
            pathInto (wet, size, from, count, after);
            checkThrough ({ std::string (thru ? "the Thru path off together with the machine and the speed" : "bypass off together with the calibration")
                            + ", block " + std::to_string (size), through,
                            [thru, from] (TapeMachineSettings& d, std::size_t b) {
                                if (b != from) return;
                                if (thru) { d.setSignalPath (0); d.setTapeMachine (1); d.setTapeSpeed (2); } else { d.setBypass (false); d.setCalibration (3); }
                            }, count, size }, wet);
        }
}

// Asked for in a fade between two paths (plugins issue 394: it used to reach the incoming path
// at once, and the rest of the fade was the delayed outgoing path against the input, a comb):
// the fade goes on, and its output is what goes to the delayed input. Held against a second
// switcher that is given the switch of the deck alone. A second switch of the deck that
// arrives with the passthrough changes nothing in that.
void checkThroughInAFade (bool withSecondSwitch)
{
    const int block = 64;
    const std::size_t n = 64, at = kSwitchBlockAt, on = at + 10, blocks = at + 400;
    Render wet (blocks * n);
    {
        TapeMachineSwitcher twin;
        swissDeck (twin);
        twin.prepare (kRate, block);
        run (twin, wet, block, 0, blocks, [&] (std::size_t b) { if (b == at) twin.setCalibration (3); });
    }
    checkThrough ({ std::string ("bypass on ten blocks into a fade") + (withSecondSwitch ? ", with a second switch of the deck" : ""), swissDeck,
                    [=] (TapeMachineSettings& d, std::size_t b) {
                        if (b == at) d.setCalibration (3);
                        if (b == on) { d.setBypass (true); if (withSecondSwitch) d.setTapeSpeed (2); }
                    }, blocks, block, 0, 2, false, 1 }, wet);
}

// Bypass on ten blocks into a fade and off again five blocks later, together with another
// speed: the fade between the two paths went on underneath, the speed is a second switch that
// waits for its end, and what comes back is what a switcher does that was never bypassed.
void checkThroughAndBackInAFade()
{
    const int block = 64;
    const std::size_t n = 64, at = kSwitchBlockAt, blocks = at + 400;
    Render wet (blocks * n);
    {
        TapeMachineSwitcher twin;
        swissDeck (twin);
        twin.prepare (kRate, block);
        run (twin, wet, block, 0, blocks, [&] (std::size_t b) { if (b == at) twin.setCalibration (3); if (b == at + 15) twin.setTapeSpeed (2); });
    }
    checkThrough ({ "bypass on ten blocks into a fade, off five blocks later together with the speed", swissDeck,
                    [] (TapeMachineSettings& d, std::size_t b) {
                        if (b == kSwitchBlockAt) d.setCalibration (3);
                        if (b == kSwitchBlockAt + 10) d.setBypass (true);
                        if (b == kSwitchBlockAt + 15) { d.setBypass (false); d.setTapeSpeed (2); }
                    }, blocks, block, 0, 2, false, 2 }, wet);
}

// The delay of the input that is in step with a path is taken when a fade begins and kept for
// that fade. At host blocks of 512: back from bypass on the Swiss deck (its delay), the deck
// switched to the American one at 3.75 IPS in the next block (the fade between the two paths
// starts while the way back is still running, and the delay stays the Swiss one), the way
// back over inside a block, and bypass on again in the block after that: a new fade, with
// the delay of the American deck at that speed.
// Held against a switcher prepared in the block the way back begins and given the same deck.
void checkThroughDelayIsTakenPerFade()
{
    const int block = 512;
    const std::size_t n = 512, at = 40, blocks = at + 60;
    Render wet (blocks * n);
    {
        TapeMachineSwitcher twin;
        swissDeck (twin);
        twin.prepare (kRate, block);
        run (twin, wet, block, at, blocks, [&] (std::size_t b) { if (b == at + 1) { twin.setTapeMachine (1); twin.setTapeSpeed (3); } });
    }
    checkThrough ({ "back from bypass, the deck switched a block later, bypass on again four blocks after that",
                    [] (TapeMachineSettings& d) { swissDeck (d); d.setBypass (true); },
                    [=] (TapeMachineSettings& d, std::size_t b) {
                        if (b == at) d.setBypass (false);
                        if (b == at + 1) { d.setTapeMachine (1); d.setTapeSpeed (3); }
                        if (b == at + 5) d.setBypass (true);
                    }, blocks, block, 0, 2, false, 1 }, wet);
}

// Switched the other way before the fade is through: it turns round where it stands.
void checkThroughTurnsRound()
{
    const int block = 64;
    const std::size_t n = 64, at = kSwitchBlockAt, blocks = at + 400;
    const auto bypassed = [] (TapeMachineSettings& d) { swissDeck (d); d.setBypass (true); };
    const auto toggled = [] (bool first, std::size_t later) {
        return [=] (TapeMachineSettings& d, std::size_t b) { if (b == at) d.setBypass (first); if (b == at + later) d.setBypass (! first); };
    };
    {   // On, and off again in the fade: the path was never anything but processing.
        Render wet (blocks * n);
        pathInto (wet, block, 0, blocks, swissDeck);
        checkThrough ({ "bypass on, off again ten blocks later (in the fade)", swissDeck, toggled (true, 10), blocks }, wet);
    }
    // The fade is 33.75 of these blocks. Off again in the block after the one it ends in, or a
    // block later: the way back is onto a path started afresh in that block. The same with the
    // blocks worked through in pieces of 16, one of which begins where the fade ends: where the
    // host's blocks fall does not decide whether the path is started afresh.
    for (const std::size_t later : { std::size_t { 34 }, std::size_t { 35 } })
        for (const int prepared : { 0, 16 })
        {
            const int pathBlock = prepared > 0 ? prepared : block;
            const std::size_t per = n / static_cast<std::size_t> (pathBlock);
            Render wet (blocks * n);
            pathInto (wet, pathBlock, 0, blocks * per, swissDeck);
            pathInto (wet, pathBlock, (at + later) * per, blocks * per, swissDeck);
            checkThrough ({ "bypass on, off again " + std::to_string (later) + " blocks later (the fade over)"
                                + (prepared > 0 ? ", prepared for 16" : ""),
                            swissDeck, toggled (true, later), blocks, block, prepared }, wet);
        }
    {   // Off, and on again, early in the fade and well into it.
        Render wet (blocks * n);
        pathInto (wet, block, at, blocks, swissDeck);
        checkThrough ({ "bypass off, on again two blocks later", bypassed, toggled (false, 2), blocks }, wet);
        checkThrough ({ "bypass off, on again ten blocks later", bypassed, toggled (false, 10), blocks }, wet);
    }
}

// The delay of the input that is in step with a path is the path's. A fade between the two
// takes a tone down, at its middle, to the cosine of half the phase between them, so the
// measure is that phase, tone by tone from 100 Hz to 16 kHz, with the input delayed as the
// switcher delays it for those settings:
//   - on each deck, at every speed and at three sample rates, with the lowpass open, no tone
//     is more than 120 degrees from the path's output (none is taken down by more than 6 dB),
//     and the delay is 5 samples more than the latency at 48 kHz, 6 on the American deck at
//     3.75 IPS;
//   - with the lowpass at 16, 12, 8, 5 and 3 kHz, on both decks and at the three rates, no
//     tone that the path lets through (within 6 dB of the input) is more than 130 degrees
//     from it; and with the delay of the open lowpass in place of its own, some tone is
//     further out;
//   - on the Input path, which leaves the tape out, the same within 125 degrees with the
//     lowpass open and 150 with it engaged (the American deck at 44.1 and 48 kHz, 3 to 5 kHz):
//     the delay is 4 samples more than the latency at 48 kHz, on both decks and at every speed;
//   - the delay grows as the filter's Q falls, and stays inside the delay line whatever the
//     lowpass is set to.
// (The factory presets move the phase with settings this does not follow; they are measured
// with the tools repository's tm2_path_phase.)
void checkPathDelay()
{
    const double twoPi = 6.283185307179586;
    // The largest phase, in degrees, between the path on `setup` and the input delayed by
    // `used` samples, over 24 tones from 100 Hz to 16 kHz (with `passbandOnly`, over those of
    // them that come out within 6 dB of the input); `at` is the tone it is at.
    const auto largestPhase = [twoPi] (double rate, const Setting& setup, int used, bool passbandOnly, double& at, int& reported) {
        const int block = 64, tones = 24;
        const std::size_t settle = static_cast<std::size_t> (0.15 * rate) / 64 * 64, total = settle + static_cast<std::size_t> (0.1 * rate) / 64 * 64;
        double worst = 0.0;
        for (int k = 0; k < tones; ++k)
        {
            const double f = 100.0 * std::pow (160.0, static_cast<double> (k) / (tones - 1));
            TapeMachineDSP path;
            setup (path);
            path.setWow (0.0f); path.setFlutter (0.0f); path.setNoiseAmount (0.0f);
            path.prepare (rate, block);
            reported = path.latencySamples();
            std::vector<float> in (64), out (64), right (64);
            double re = 0.0, im = 0.0;
            for (std::size_t pos = 0; pos < total; pos += 64)
            {
                for (std::size_t i = 0; i < 64; ++i) in[i] = static_cast<float> (0.125 * std::sin (twoPi * f * static_cast<double> (pos + i) / rate));
                const float* ins[2] = { in.data(), in.data() };
                float* outs[2] = { out.data(), right.data() };
                path.processBlock (ins, outs, 2, block);
                if (pos < settle) continue;
                for (std::size_t i = 0; i < 64; ++i)
                {
                    const double t = twoPi * f * static_cast<double> (pos + i) / rate;
                    re += out[i] * std::sin (t);
                    im += out[i] * std::cos (t);
                }
            }
            if (! std::isfinite (re) || ! std::isfinite (im)) { at = f; return std::numeric_limits<double>::infinity(); }
            const double level = 2.0 * std::sqrt (re * re + im * im) / static_cast<double> (total - settle);
            if (passbandOnly && level < 0.125 * 0.5) continue;
            const double error = std::abs (std::remainder (std::atan2 (im, re) + twoPi * f * used / rate, twoPi)) * 360.0 / twoPi;
            if (error > worst) { worst = error; at = f; }
        }
        return worst;
    };
    for (const double rate : { 44100.0, 48000.0, 96000.0 })
    {
        TapeMachineSwitcher switcher;
        switcher.prepare (rate, 64);
        for (const int signalPath : { 0, 2 })                  // Repro, Input
        for (const int machine : { 0, 1 })
            for (const int speed : { 0, 1, 2, 3 })
                for (const float lowpass : { 20000.0f, 16000.0f, 12000.0f, 8000.0f, 5000.0f, 3000.0f })
                {
                    const bool open = lowpass >= TapeMachineSwitcher::kLowpassOpenHz;
                    const bool input = signalPath == 2;
                    if (! open && speed != 1) continue;         // the lowpass at 15 IPS
                    const Setting setup = [=] (TapeMachineSettings& d) {
                        d.setTapeMachine (machine); d.setTapeSpeed (speed); d.setCalibration (1); d.setLowpassHz (lowpass); d.setSignalPath (signalPath);
                    };
                    TapeMachineSettings settings;
                    setup (settings);
                    const int used = switcher.pathDelaySamples (settings);
                    double at = 0.0; int reported = 0;
                    const double worst = largestPhase (rate, setup, used, ! open, at, reported);
                    char what[160], reading[160];
                    std::snprintf (what, sizeof (what), "the path's delay, %s%s deck, speed %d, %.0f Hz%s", input ? "Input path, " : "",
                                   machine == 0 ? "Swiss" : "American", speed, rate,
                                   open ? "" : (", lowpass at " + std::to_string (static_cast<int> (lowpass)) + " Hz").c_str());
                    std::snprintf (reading, sizeof (reading), "largest phase between the path and the delayed input from 100 Hz to 16 kHz%s (at %.0f Hz), degrees",
                                   open ? "" : ", tones the path lets through", at);
                    hold (what, reported > 0 && used > reported, "the delay used, " + std::to_string (used) + " samples, is more than the reported latency of " + std::to_string (reported));
                    holdAtMost (what, reading, worst, input ? (open ? 125.0 : 150.0) : (open ? 120.0 : 130.0));
                    if (rate == 48000.0 && open)
                    {
                        const int more = input ? 4 : machine == 1 && speed == 3 ? 6 : 5;
                        hold (what, used == reported + more,
                              "at 48 kHz the delay used is " + std::to_string (used - reported) + " samples more than the latency (must be " + std::to_string (more) + ")");
                    }
                    if (! open && rate == 48000.0)
                    {
                        // The filter's own delay is what closes it: without, some tone is nearer to a null.
                        TapeMachineSettings openOnes;
                        setup (openOnes);
                        openOnes.setLowpassHz (20000.0f);
                        double atOpen = 0.0;
                        const double without = largestPhase (rate, setup, switcher.pathDelaySamples (openOnes), true, atOpen, reported);
                        hold (what, used > switcher.pathDelaySamples (openOnes) && without > worst,
                              "the delay is longer than with the lowpass open, and with that one the largest phase is " + std::to_string (static_cast<int> (without)) + " degrees (must be more)");
                    }
                }
        // Whatever the lowpass is set to, the delay stays inside the delay line.
        const auto samplesWith = [&switcher] (float hz, float q) { TapeMachineSettings d; d.setLowpassHz (hz); d.setLpQ (q); return switcher.pathDelaySamples (d); };
        char what[96];
        std::snprintf (what, sizeof (what), "the path's delay with the lowpass, %.0f Hz", rate);
        const int open = samplesWith (20000.0f, 0.5f);
        const int most = switcher.latencySamples() + static_cast<int> (std::ceil (TapeMachineSwitcher::kPathDelayMostSec * rate));
        bool inside = true;
        for (const float hz : { 1.0f, 0.0f, -1.0f, 1.0e-30f, std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity(), -std::numeric_limits<float>::infinity() })
            inside = inside && samplesWith (hz, 0.5f) >= open && samplesWith (hz, 0.5f) <= most;
        hold (what, inside, "with the lowpass at 1 Hz, 0, negative, tiny, not a number or infinite the delay is between that of the open filter and the most the line holds");
    }
    // The filter's delay is 1 / (Q x 2 pi x f), on top of that of the open filter, and never
    // more than the delay line is sized for.
    const double openSec = TapeMachineSwitcher::pathDelaySec (TapeMachineSettings());
    bool byQ = true;
    for (const float q : { 0.5f, 0.707f, 0.89f, 2.5f })
    {
        TapeMachineSettings d;
        d.setLowpassHz (8000.0f); d.setLpQ (q);
        byQ = byQ && std::abs (TapeMachineSwitcher::pathDelaySec (d) - openSec - 1.0 / (static_cast<double> (q) * twoPi * 8000.0)) < 1.0e-9;
    }
    TapeMachineSettings lowest;
    lowest.setLowpassHz (1.0f);
    hold ("the path's delay with the lowpass", openSec == TapeMachineSwitcher::kPathDelaySec && byQ,
          "the open filter adds nothing, and at 8 kHz the filter adds 1 / (Q x 2 pi x 8000) seconds at a Q of 0.5, 0.707, 0.89 and 2.5");
    hold ("the path's delay with the lowpass", TapeMachineSwitcher::pathDelaySec (lowest) == TapeMachineSwitcher::kPathDelayMostSec,
          "with the lowpass at 1 Hz the delay is the most the line is sized for");
}

// The first block after prepare() and after reset() starts on what is asked for.
void checkThroughFirstBlock()
{
    const int block = 64;
    const std::size_t n = 64, blocks = 400;
    {   // Bypass asked for between prepare() and the first block: the input from the first sample.
        Render wet (blocks * n);
        pathInto (wet, block, 0, blocks, swissDeck);
        checkThrough ({ "bypass asked for before the first block", swissDeck,
                        [] (TapeMachineSettings& d, std::size_t b) { if (b == 0) d.setBypass (true); }, blocks, block, 0, 2, false, 0, false }, wet);
    }
    {   // Prepared in bypass, and bypass off before the first block: a path from the first sample.
        const Setting bypassed = [] (TapeMachineSettings& d) { swissDeck (d); d.setBypass (true); };
        const auto off = [] (TapeMachineSettings& d, std::size_t b) { if (b == 0) d.setBypass (false); };
        Render wet (blocks * n);
        pathInto (wet, block, 0, blocks, bypassed, off);
        checkThrough ({ "prepared in bypass, bypass off before the first block", bypassed, off, blocks, block, 0, 2, false, 0, false }, wet);
    }
    {   // Prepared in bypass, and bypass off together with a switch of the deck before the first
        // block: no path is heard on bypass. The output is that of a switcher prepared without
        // bypass and given the same switch: its fade, from the first block on.
        const Setting bypassed = [] (TapeMachineSettings& d) { swissDeck (d); d.setBypass (true); };
        Render wet (blocks * n);
        {
            TapeMachineSwitcher twin;
            swissDeck (twin);
            twin.prepare (kRate, block);
            run (twin, wet, block, 0, blocks, [&] (std::size_t b) { if (b == 0) twin.setCalibration (3); });
        }
        checkThrough ({ "prepared in bypass, bypass off together with the calibration before the first block", bypassed,
                        [] (TapeMachineSettings& d, std::size_t b) { if (b == 0) { d.setBypass (false); d.setCalibration (3); } },
                        blocks, block, 0, 2, false, 1, false }, wet);
    }
    {   // The same after reset() in bypass: held against a switcher that was never bypassed,
        // reset in the same block and given the same switch.
        const std::size_t on = 50, resetAt = 200;
        Render wet (blocks * n);
        {
            TapeMachineSwitcher twin;
            swissDeck (twin);
            twin.prepare (kRate, block);
            run (twin, wet, block, 0, blocks, [&] (std::size_t b) { if (b == resetAt) { twin.reset(); twin.setCalibration (3); } });
        }
        ThroughCase c { "reset() in bypass, bypass off together with the calibration before the next block", swissDeck,
                        [=] (TapeMachineSettings& d, std::size_t b) {
                            if (b == on) d.setBypass (true);
                            if (b == resetAt) { d.setBypass (false); d.setCalibration (3); }
                        }, blocks, block, 0, 2, false, 1 };
        c.resetAt = resetAt;
        checkThrough (c, wet);
    }
    {   // reset() while passed through, and bypass off in the block after it on the other
        // machine: nothing of the input before reset() is in the delayed input, and the delay
        // is that of the machine that comes in.
        const std::size_t at = 100, resetAt = at + 5, off = at + 6;
        Render wet (blocks * n);
        pathInto (wet, block, 0, blocks, swissDeck);
        pathInto (wet, block, off, blocks, [] (TapeMachineSettings& d) { swissDeck (d); d.setTapeMachine (1); d.setTapeSpeed (3); });
        ThroughCase c { "reset() while passed through, bypass off on the American deck at 3.75 IPS in the block after", swissDeck,
                        [=] (TapeMachineSettings& d, std::size_t b) {
                            if (b == at) d.setBypass (true);
                            if (b == off) { d.setBypass (false); d.setTapeMachine (1); d.setTapeSpeed (3); }
                        }, blocks };
        c.resetAt = resetAt;
        checkThrough (c, wet);
    }
    {   // The latency is the paths' before the first block as well, whatever is asked for.
        TapeMachineSwitcher switcher;
        swissDeck (switcher);
        switcher.prepare (kRate, block);
        const int path = switcher.latencySamples();
        switcher.setBypass (true);
        const int bypassed = switcher.latencySamples();
        switcher.setBypass (false);
        switcher.setSignalPath (3);
        const int thru = switcher.latencySamples();
        switcher.reset();
        const int afterReset = switcher.latencySamples();
        hold ("the latency reported before the first block", path > 0 && bypassed == path && thru == path && afterReset == path,
              std::to_string (path) + " samples as prepared, " + std::to_string (bypassed) + " with bypass asked for, " + std::to_string (thru)
              + " on the Thru path, " + std::to_string (afterReset) + " after reset() (all must be the first)");
    }
    {   // reset() five blocks into the way to bypass: the delayed input from the next sample
        // on, with nothing in it of the input before reset().
        const std::size_t at = 100;
        Render wet (blocks * n);
        pathInto (wet, block, 0, blocks, swissDeck);
        ThroughCase c { "reset() five blocks into the way to bypass", swissDeck,
                        [=] (TapeMachineSettings& d, std::size_t b) { if (b == at) d.setBypass (true); }, blocks };
        c.resetAt = at + 5;
        checkThrough (c, wet);
    }
}

// After a preset that used up the waits, a switch that arrives during its fade waits one
// block after the fade's end, like any other: the count starts over with each fade.
void checkWaitsStartOver()
{
    const int block = 64;
    const std::size_t n = 64, at = kSwitchBlockAt, second = at + 3 + 10, blocks = at + 750, total = blocks * n;
    const std::size_t fadeLen = static_cast<std::size_t> (TapeMachineSwitcher::kFadeSec * static_cast<float> (kRate));
    const std::size_t firstEnd = (at + 3) * n + fadeLen, secondFadeBlock = (firstEnd + n - 1) / n + 1;
    const char* what = "a switch during the fade of a preset that came over four blocks";
    TapeMachineSwitcher switcher;
    swissDeck (switcher);
    switcher.prepare (kRate, block);
    Render out (total), ofLast (total);
    run (switcher, out, block, 0, blocks, [&] (std::size_t b) {
        if (b == at) presetDeck (switcher);
        if (b == at + 1) presetLevel (switcher);
        if (b == at + 2) presetTone (switcher);
        if (b == at + 3) switcher.setReproLmf (1.0f);
        if (b == second) switcher.setTapeSpeed (0);
    });
    TapeMachineDSP last;
    swissDeck (last); presetDeck (last); presetLevel (last); presetTone (last); last.setReproLmf (1.0f); last.setTapeSpeed (0);
    last.prepare (kRate, block);
    run (last, ofLast, block, secondFadeBlock, blocks);
    hold (what, switcher.fadesStarted() == 2, std::to_string (switcher.fadesStarted()) + " fades started (must be 2)");
    hold (what, differing (out, ofLast, secondFadeBlock * n + fadeLen, total) == 0,
          std::to_string (differing (out, ofLast, secondFadeBlock * n + fadeLen, total)) + " samples after the second fade differ from a path started afresh one block after the first fade's end (must be 0)");
}

// --- Gain Link off --------------------------------------------------------------------------
// Two settings whose Input and Output are 20 dB apart and cancel: unlinked, a path with the
// Input of the one and the Output of the other is 20 dB off. A preset's parts are set blocks
// apart, and the switcher is read against one TapeMachineDSP given the same parts at the same
// blocks. The single path is off for as long as the parts are apart; the switcher must not be
// off by more, or for longer.
// Where it is, within the bounds below: when a later part switches the deck, a single path
// ends what is left of a mismatch at once, by its clean start, and a kept path here over the
// gain smoother's time. That costs up to 4.3 dB of peak for a tenth of a millisecond (three
// switches of the deck with the levels spread between them, 16-sample blocks; 2.2 dB in the
// two-part deliveries), and from a hot setting to a quiet one the level stays low for some
// milliseconds longer: up to 7.5 dB under the single path's lowest 10 ms. The bounds are
// there to catch what keeping a path on half a pair costs: 15 to 18 dB for 16 to 57 ms.
// Known to go further, and not among the deliveries here: a switch of the deck with Input
// 20 dB down, and Input back one to four blocks later (hot, block 16 or 64) reads up to
// 9.9 dB under the single path's lowest 10 ms. The single path snaps that second Input
// inside the settling window its own clean start for the deck opened; the kept path, which
// is not given the deck, takes it through its gain smoother, and the output is the kept
// path's for most of that time. Removing it needs a change to the path, not to the switcher.
struct Delivery
{
    const char* name;
    Setting before;
    std::vector<std::pair<std::size_t, Setting>> parts;     // blocks after the first part, and what is set there
};
struct Levels { double burst = 0.0, overMs = 0.0, hole = 0.0, shortHole = 0.0; int fades = 0; };

// Peak over the louder of before and settled; time more than 3 dB over that; lowest 10 ms
// under the quieter of before and settled, and the lowest 2 ms (a cut of 2 ms hardly shows
// in 10).
template <class Engine>
Levels deliver (const Delivery& d, int block)
{
    const std::size_t n = static_cast<std::size_t> (block), at = static_cast<std::size_t> (0.5 * kRate) / n, blocks = at + static_cast<std::size_t> (1.3 * kRate) / n;
    Engine engine;
    d.before (engine);
    engine.prepare (kRate, block);
    Render out (blocks * n);
    run (engine, out, block, 0, blocks, [&] (std::size_t b) { for (const auto& part : d.parts) if (b == at + part.first) part.second (engine); });
    const std::size_t z = at * n, ms = static_cast<std::size_t> (kRate / 1000.0);
    const double loud = std::max (peakDb (out, z - 250 * ms, z), peakDb (out, z + 1000 * ms, z + 1250 * ms));
    const double quiet = std::min (rmsDb (out, z - 250 * ms, z), rmsDb (out, z + 1000 * ms, z + 1250 * ms));
    const float limit = static_cast<float> (std::pow (10.0, (loud + 3.0) / 20.0));
    Levels l;
    l.burst = peakDb (out, z, z + 750 * ms) - loud;
    std::size_t over = 0;
    for (std::size_t i = z; i < z + 750 * ms; ++i) over += std::max (std::abs (out.left[i]), std::abs (out.right[i])) > limit;
    l.overMs = 1000.0 * static_cast<double> (over) / kRate;
    for (std::size_t a = z; a + 10 * ms <= z + 750 * ms; a += ms) l.hole = std::min (l.hole, rmsDb (out, a, a + 10 * ms) - quiet);
    for (std::size_t a = z; a + 2 * ms <= z + 750 * ms; a += ms / 4) l.shortHole = std::min (l.shortHole, rmsDb (out, a, a + 2 * ms) - quiet);
    return l;
}
int fadesOf (const Delivery& d, int block)
{
    const std::size_t n = static_cast<std::size_t> (block), at = static_cast<std::size_t> (0.5 * kRate) / n, blocks = at + static_cast<std::size_t> (1.3 * kRate) / n;
    TapeMachineSwitcher switcher;
    d.before (switcher);
    switcher.prepare (kRate, block);
    Render out (blocks * n);
    run (switcher, out, block, 0, blocks, [&] (std::size_t b) { for (const auto& part : d.parts) if (b == at + part.first) part.second (switcher); });
    return switcher.fadesStarted();
}

void checkUnlinked()
{
    const Setting calibration = [] (TapeMachineSettings& d) { d.setCalibration (3); };
    const auto input  = [] (float db) { return Setting ([db] (TapeMachineSettings& d) { d.setInputGainDb (db); }); };
    const auto output = [] (float db) { return Setting ([db] (TapeMachineSettings& d) { d.setOutputGainDb (db); }); };
    const auto both   = [] (Setting a, Setting b) { return Setting ([a, b] (TapeMachineSettings& d) { a (d); b (d); }); };
    const Setting linkOff = [] (TapeMachineSettings& d) { d.setAutoComp (false); };
    const Setting linkOn  = [] (TapeMachineSettings& d) { d.setAutoComp (true); };
    const Setting speed   = [] (TapeMachineSettings& d) { d.setTapeSpeed (2); };
    const Setting machine = [] (TapeMachineSettings& d) { d.setTapeMachine (1); };
    const Setting secondPreset = [] (TapeMachineSettings& d) { d.setTapeSpeed (2); d.setInputGainDb (-9.1f); d.setOutputGainDb (9.1f); };
    std::vector<Delivery> deliveries;
    for (const std::size_t gap : { std::size_t { 1 }, std::size_t { 2 }, std::size_t { 3 } })
    {
        deliveries.push_back ({ "Input, then calibration and Output", quietUnlinked, { { 0, input (10.9f) }, { gap, both (calibration, output (-10.9f)) } } });
        deliveries.push_back ({ "Output, then calibration and Input", hotUnlinked, { { 0, output (9.1f) }, { gap, both (calibration, input (-9.1f)) } } });
        deliveries.push_back ({ "Input, then Output, the deck unchanged", quietUnlinked, { { 0, input (10.9f) }, { gap, output (-10.9f) } } });
        deliveries.push_back ({ "calibration, then Input, then Output", quietUnlinked, { { 0, calibration }, { gap, input (10.9f) }, { 2 * gap, output (-10.9f) } } });
        deliveries.push_back ({ "hot to quiet: Input, then calibration and Output", hotUnlinked, { { 0, input (-9.1f) }, { gap, both (calibration, output (9.1f)) } } });
    }
    // The fade starts on half a pair, and the other half arrives while it runs: both paths
    // must take it, the incoming one also while a second switch is asked for.
    deliveries.push_back ({ "calibration and Input, then Output in the fade", quietUnlinked, { { 0, both (calibration, input (10.9f)) }, { 4, output (-10.9f) } } });
    deliveries.push_back ({ "calibration and Input, then the speed, then Output, all in one fade", quietUnlinked,
                            { { 0, both (calibration, input (10.9f)) }, { 3, [] (TapeMachineSettings& d) { d.setTapeSpeed (2); } }, { 5, output (-10.9f) } } });
    deliveries.push_back ({ "linked hot to unlinked quiet: Output, link off, Input", hotLinked, { { 0, output (9.1f) }, { 1, linkOff }, { 2, input (-9.1f) } } });
    deliveries.push_back ({ "linked quiet to unlinked hot: Input, link off, Output", quietLinked, { { 0, input (10.9f) }, { 1, linkOff }, { 2, output (-10.9f) } } });
    // To a linked preset, in the order a preset's values come in (deck, Input, Output, link),
    // split between them: the kept path must not stay unlinked on the new Input.
    deliveries.push_back ({ "unlinked quiet to linked hot: calibration and Input, then Output and link on", quietUnlinked,
                            { { 0, both (calibration, input (10.9f)) }, { 1, both (output (-10.9f), linkOn) } } });
    // The same with the stored Output a linked preset really has: a trim near zero, not the
    // inverse of its Input. Unlinked on that pair the path would be 11 dB loud.
    deliveries.push_back ({ "unlinked quiet to linked hot with a stored Output of 0 dB: calibration and Input, then Output and link on", quietUnlinked,
                            { { 0, both (calibration, input (10.9f)) }, { 1, both (output (0.0f), linkOn) } } });
    deliveries.push_back ({ "unlinked quiet to linked hot: calibration, Input and Output, then link on", quietUnlinked,
                            { { 0, both (calibration, both (input (10.9f), output (-10.9f))) }, { 1, linkOn } } });
    deliveries.push_back ({ "unlinked hot to linked quiet: calibration and Input, then Output and link on", hotUnlinked,
                            { { 0, both (calibration, input (-9.1f)) }, { 1, both (output (9.1f), linkOn) } } });
    deliveries.push_back ({ "unlinked quiet: calibration; in its fade speed and Input, then Output and link on", quietUnlinked,
                            { { 0, calibration }, { 10, both (speed, input (10.9f)) }, { 11, both (output (-10.9f), linkOn) } } });
    deliveries.push_back ({ "unlinked hot: calibration; in its fade speed and Input, then Output and link on", hotUnlinked,
                            { { 0, calibration }, { 10, both (speed, input (-9.1f)) }, { 11, both (output (9.1f), linkOn) } } });
    // An unlinked setting whose Input and Output do not cancel, and nothing but the
    // calibration switched: the kept path stays unlinked on its own Output. (Made linked by
    // mistake it would play 12 dB louder, or 6 dB quieter, while it waits and fades out.)
    for (const float out : { -12.0f, -6.0f, 6.0f })
    {
        static char names[3][64];
        const int k = out < -9.0f ? 0 : out < 0.0f ? 1 : 2;
        std::snprintf (names[k], sizeof (names[k]), "unlinked Input 0 and Output %+.0f dB: the calibration alone", static_cast<double> (out));
        deliveries.push_back ({ names[k], [out] (TapeMachineSettings& d) { swissDeck (d); d.setAutoComp (false); d.setInputGainDb (0.0f); d.setOutputGainDb (out); },
                                { { 0, calibration } } });
    }
    // A whole preset in one block, from an unlinked setting to a linked one whose Input is
    // more than 6 dB lower. The morph does not avoid the cut here: the kept path takes the
    // new Input with the link, and the drop is its own clean start, the cut of 2 ms that a
    // single path makes; the fade to the new path follows. (Leaving the kept path alone would
    // avoid the cut, and would put the path back on half a pair when the same preset comes
    // in two parts.) Held as what it is: the lowest 2 ms is the single path's. Without the
    // cut it would be about 9 to 13 dB higher.
    deliveries.push_back ({ "unlinked hot to linked quiet, the whole preset in one block", hotUnlinked,
                            { { 0, both (calibration, both (input (-9.1f), linkOn)) } } });
    // Three switches of the deck with the levels spread between them.
    deliveries.push_back ({ "hot to quiet: calibration, Output, speed, Input, machine, five blocks apart", hotUnlinked,
                            { { 0, calibration }, { 5, output (9.1f) }, { 10, speed }, { 15, input (-9.1f) }, { 20, machine } } });
    deliveries.push_back ({ "a second preset 10 blocks into a fade", hotUnlinked, { { 0, calibration }, { 10, secondPreset } } });
    deliveries.push_back ({ "a second preset 30 blocks into a fade", hotUnlinked, { { 0, calibration }, { 30, secondPreset } } });

    double worstBurst = -100.0;
    for (const Delivery& d : deliveries)
        for (const int block : { 16, 64, 512 })
        {
            const Levels single = deliver<TapeMachineDSP> (d, block), switcher = deliver<TapeMachineSwitcher> (d, block);
            std::string gaps;
            for (const auto& part : d.parts) gaps += (gaps.empty() ? "" : "/") + std::to_string (part.first);
            const std::string what = std::string ("levels in parts: ") + d.name + " (blocks " + gaps + "), block " + std::to_string (block);
            // A peak that stays under the louder of before and settled is no burst, whichever
            // of the two engines comes closer to it.
            const double excess = std::max (switcher.burst, 0.0) - std::max (single.burst, 0.0);
            // 3 dB, and 5 dB for the one delivery with three switches of the deck, which reads
            // 4.3 dB at 16-sample blocks for a tenth of a millisecond (see the comment above).
            const bool threeSwitches = std::string (d.name).find ("five blocks apart") != std::string::npos;
            holdAtMost (what, "peak over the louder of before and settled, beyond a single path's, dB", excess, threeSwitches ? 5.0 : 3.0);
            holdAtMost (what, "time more than 3 dB over, beyond a single path's, ms", switcher.overMs - single.overMs, 5.0);
            holdAtLeast (what, "lowest 10 ms under the quieter of before and settled, against a single path's, dB", switcher.hole - single.hole, -9.0);
            worstBurst = std::max (worstBurst, excess);
            if (std::string (d.name).find ("the whole preset in one block") != std::string::npos)
                holdAtMost (what, "lowest 2 ms, distance from a single path's (the same cut), dB", std::abs (switcher.shortHole - single.shortHole), 2.0);
            if (std::string (d.name).find ("the calibration alone") != std::string::npos)
                holdAtLeast (what, "lowest 10 ms against a single path's (a morph, so not lower), dB", switcher.hole - single.hole, -0.5);
        }
    // The comparisons hold something: the single path is itself far off in some of them, and
    // the switcher is not simply the single path.
    holdAtLeast ("Gain Link off, all deliveries", "largest burst the switcher shows over a single path's, dB (it differs somewhere)", worstBurst, 0.5);
    hold ("Gain Link off, a second preset 10 blocks into a fade", fadesOf (deliveries[deliveries.size() - 2], 64) == 2, "two fades");
    // Becoming linked with a stored Output that is not the inverse of Input: the kept path
    // must take the link with the levels, or it plays Input +10.9 with Output 0 while it fades
    // out (0.4 dB with the link, 9 dB without). In absolute terms, after the first 10 ms, in
    // which Input is ahead of the rest on any engine.
    for (const Delivery& d : deliveries)
        if (std::string (d.name).find ("stored Output of 0 dB") != std::string::npos)
            for (const int block : { 16, 64 })
            {
                const std::size_t n = static_cast<std::size_t> (block), at = static_cast<std::size_t> (0.5 * kRate) / n, blocks = at + static_cast<std::size_t> (1.3 * kRate) / n;
                TapeMachineSwitcher switcher;
                d.before (switcher);
                switcher.prepare (kRate, block);
                Render out (blocks * n);
                run (switcher, out, block, 0, blocks, [&] (std::size_t b) { for (const auto& part : d.parts) if (b == at + part.first) part.second (switcher); });
                const std::size_t z = at * n, ms = static_cast<std::size_t> (kRate / 1000.0);
                holdAtMost (std::string ("Gain Link off, ") + d.name + ", block " + std::to_string (block),
                            "highest 10 ms from 10 ms after the first part on, over the settled level, dB",
                            [&] { double hi = -200.0; for (std::size_t a = z + 10 * ms; a + 10 * ms <= z + 200 * ms; a += ms) hi = std::max (hi, rmsDb (out, a, a + 10 * ms)); return hi; }()
                                - rmsDb (out, z + 1000 * ms, z + 1250 * ms), 3.0);
            }
    // A second preset during a fade, in absolute terms: nothing over the louder of the two.
    holdAtMost ("Gain Link off, a second preset 10 blocks into a fade", "peak over the louder of before and settled, dB", deliver<TapeMachineSwitcher> (deliveries[deliveries.size() - 2], 64).burst, 0.5);
    holdAtMost ("Gain Link off, a second preset 30 blocks into a fade", "peak over the louder of before and settled, dB", deliver<TapeMachineSwitcher> (deliveries.back(), 64).burst, 0.5);
}

// A drop of Input beyond 6 dB during a fade is a second switch as well: the incoming path
// keeps the Input it was started on, and the drop is the next fade.
void checkInputDropInAFade()
{
    const int block = 64;
    const std::size_t n = 64, at = kSwitchBlockAt, second = at + 10, blocks = at + 750, total = blocks * n;
    const std::size_t fadeLen = static_cast<std::size_t> (TapeMachineSwitcher::kFadeSec * static_cast<float> (kRate));
    const std::size_t firstEnd = (at + 1) * n + fadeLen, secondFadeBlock = (firstEnd + n - 1) / n + 1;
    const char* what = "a drop of Input by 9 dB ten blocks into a fade";
    TapeMachineSwitcher switcher;
    swissDeck (switcher);
    switcher.prepare (kRate, block);
    Render out (total), ofFirst (total), ofSecond (total);
    run (switcher, out, block, 0, blocks, [&] (std::size_t b) {
        if (b == at) switcher.setCalibration (3);
        if (b == second) switcher.setInputGainDb (-6.0f);
    });
    TapeMachineDSP first;      // the first fade's path: it never sees the drop
    swissDeck (first); first.setCalibration (3);
    first.prepare (kRate, block);
    run (first, ofFirst, block, at + 1, blocks);
    TapeMachineDSP last;
    swissDeck (last); last.setCalibration (3); last.setInputGainDb (-6.0f);
    last.prepare (kRate, block);
    run (last, ofSecond, block, secondFadeBlock, blocks);
    hold (what, switcher.fadesStarted() == 2, std::to_string (switcher.fadesStarted()) + " fades started (must be 2)");
    hold (what, differing (out, ofFirst, firstEnd, secondFadeBlock * n) == 0,
          std::to_string (differing (out, ofFirst, firstEnd, secondFadeBlock * n)) + " samples between the fades differ from the first fade's path, which kept its Input (must be 0)");
    hold (what, differing (out, ofSecond, secondFadeBlock * n + fadeLen, total) == 0,
          std::to_string (differing (out, ofSecond, secondFadeBlock * n + fadeLen, total)) + " samples after the second fade differ from a path started afresh there (must be 0)");
}

// reset() in the middle of a fade ends it: from there on the output is the path that was
// running, given the settings that are asked for and reset.
void checkResetInAFade()
{
    const int block = 64;
    const std::size_t n = 64, at = kSwitchBlockAt, resetAt = at + 10, blocks = at + 300, total = blocks * n;
    const char* what = "reset() ten blocks into a fade";
    TapeMachineSwitcher switcher;
    swissDeck (switcher);
    switcher.prepare (kRate, block);
    Render out (total), ofSingle (total);
    bool fadingBefore = false, fadingAfter = true;
    run (switcher, out, block, 0, blocks, [&] (std::size_t b) {
        if (b == at) switcher.setCalibration (3);
        if (b == resetAt) { fadingBefore = switcher.isFading(); switcher.reset(); fadingAfter = switcher.isFading(); }
    });
    TapeMachineDSP single;      // the path that was running: old settings until the reset
    swissDeck (single);
    single.prepare (kRate, block);
    run (single, ofSingle, block, 0, blocks, [&] (std::size_t b) { if (b == resetAt) { single.setCalibration (3); single.reset(); } });
    hold (what, fadingBefore && ! fadingAfter, "a fade was running before reset() and none after");
    hold (what, switcher.fadesStarted() == 1, std::to_string (switcher.fadesStarted()) + " fades started in all (must be 1: nothing is left to switch to)");
    hold (what, differing (out, ofSingle, resetAt * n, total) == 0,
          std::to_string (differing (out, ofSingle, resetAt * n, total)) + " samples after reset() differ from the running path given the new settings and reset (must be 0)");
}

// reset() in the block after a switch arrived, before its fade has started: there is no fade
// then, since the running path is given the settings that are asked for.
void checkResetInTheWait()
{
    const int block = 64;
    const std::size_t n = 64, at = kSwitchBlockAt, resetAt = at + 1, blocks = at + 300, total = blocks * n;
    const char* what = "reset() in the wait";
    TapeMachineSwitcher switcher;
    swissDeck (switcher);
    switcher.prepare (kRate, block);
    Render out (total), ofSingle (total);
    run (switcher, out, block, 0, blocks, [&] (std::size_t b) {
        if (b == at) switcher.setCalibration (3);
        if (b == resetAt) switcher.reset();
    });
    TapeMachineDSP single;
    swissDeck (single);
    single.prepare (kRate, block);
    run (single, ofSingle, block, 0, blocks, [&] (std::size_t b) { if (b == resetAt) { single.setCalibration (3); single.reset(); } });
    hold (what, switcher.fadesStarted() == 0, std::to_string (switcher.fadesStarted()) + " fades started (must be 0)");
    hold (what, differing (out, ofSingle, 0, total) == 0,
          std::to_string (differing (out, ofSingle, 0, total)) + " samples differ from the running path given the new settings and reset there (must be 0)");
}

// --- the deck switched on every block -------------------------------------------------------
// `awayAndBack`: between another speed and the running one, so that every second block asks
// for what is running, and no block finds the settings as the one before left them.
// Otherwise through six combinations of speed and calibration in turn, none of them the
// running one at the start: whichever a fade lands on comes round again only five blocks
// later, long after the wait for the next fade is over.
void checkEveryBlock (bool awayAndBack)
{
    const int block = 64;
    const std::size_t n = 64, at = kSwitchBlockAt, blocks = at + 750;
    const char* what = awayAndBack ? "the speed switched to 30 IPS and back to 15 on alternate blocks for half a second"
                                   : "speed and calibration switched through six settings, one per block, for half a second";
    static constexpr int cycle[6][2] = { { 0, 0 }, { 2, 2 }, { 0, 3 }, { 2, 0 }, { 0, 2 }, { 2, 3 } };
    TapeMachineSwitcher switcher;
    swissDeck (switcher);
    switcher.prepare (kRate, block);
    Render out (blocks * n);
    int fadesDuring = 0;
    run (switcher, out, block, 0, blocks, [&] (std::size_t b) {
        if (b >= at && b < at + 375)
        {
            if (awayAndBack) switcher.setTapeSpeed (b % 2 == 0 ? 2 : 1);
            else { switcher.setTapeSpeed (cycle[b % 6][0]); switcher.setCalibration (cycle[b % 6][1]); }
        }
        if (b == at + 374) fadesDuring = switcher.fadesStarted();
    });
    bool finite = true;
    for (const float v : out.left) finite = finite && std::isfinite (v);
    hold (what, finite, "the output is finite");
    if (awayAndBack)
        hold (what, fadesDuring == 0 && switcher.fadesStarted() == 1,
              std::to_string (fadesDuring) + " fades while it went back and forth (must be 0), " + std::to_string (switcher.fadesStarted()) + " once it stayed (must be 1)");
    else
        hold (what, fadesDuring >= 4 && fadesDuring <= 12, std::to_string (fadesDuring) + " fades started (one after another: 4 to 12 in half a second)");
    holdAtLeast (what, "level of that half second against the half second before, dB", rmsDb (out, at * n, (at + 375) * n) - rmsDb (out, (at - 375) * n, at * n), -1.5);
    double lowest = 0.0;
    const std::size_t ms = static_cast<std::size_t> (kRate / 1000.0);
    for (std::size_t m = 0; m < 500; m += 5)
        lowest = std::min (lowest, rmsDb (out, at * n + m * ms, at * n + (m + 5) * ms) - rmsDb (out, (at - 375) * n, at * n));
    holdAtLeast (what, "lowest 5 ms of it against the level before, dB", lowest, -3.0);
}

// --- same memory, mono, a large block --------------------------------------------------------
void checkBuffers()
{
    const int block = 64;
    const std::size_t n = 64, at = kSwitchBlockAt, blocks = at + 400, total = blocks * n;
    // In place: the output is written where the input is read.
    {
        TapeMachineSwitcher apart, inPlace;
        swissDeck (apart); swissDeck (inPlace);
        apart.prepare (kRate, block); inPlace.prepare (kRate, block);
        Render ofApart (total), ofInPlace (total);
        run (apart, ofApart, block, 0, blocks, [&] (std::size_t b) { if (b == at) apart.setTapeMachine (1); });
        for (std::size_t b = 0; b < blocks; ++b)
        {
            if (b == at) inPlace.setTapeMachine (1);
            for (std::size_t i = 0; i < n; ++i) programme (b * n + i, ofInPlace.left[b * n + i], ofInPlace.right[b * n + i]);
            const float* ins[2] = { ofInPlace.left.data() + b * n, ofInPlace.right.data() + b * n };
            float* outs[2] = { ofInPlace.left.data() + b * n, ofInPlace.right.data() + b * n };
            inPlace.processBlock (ins, outs, 2, block);
        }
        hold ("input and output in the same memory, through a switch", apart.fadesStarted() == 1 && differing (ofApart, ofInPlace, 0, total) == 0,
              std::to_string (differing (ofApart, ofInPlace, 0, total)) + " samples differ from the run with separate buffers (must be 0)");
    }
    // Mono through a switch: the left channel of the stereo run of the same left input.
    {
        const char* what = "mono through a switch";
        TapeMachineSwitcher mono;
        swissDeck (mono);
        mono.prepare (kRate, block);
        Render out (total);
        run (mono, out, block, 0, blocks, [&] (std::size_t b) { if (b == at) mono.setCalibration (3); }, 1);
        bool finite = true;
        for (const float v : out.left) finite = finite && std::isfinite (v);
        hold (what, finite && mono.fadesStarted() == 1, "finite, one fade");
        holdAtLeast (what, "level after the switch against before, dB", rmsDb (Render (out), (at + 200) * n, (at + 400) * n) - rmsDb (out, (at - 200) * n, at * n), -3.0);
    }
    // A block four times the prepared size, with the switch at a multiple of four: the same,
    // to the bit, as the prepared size four times. (The large block is worked through in
    // pieces of the prepared size, so the wait and the fade fall where they fall there.)
    {
        const std::size_t at4 = 748, blocks4 = 1148, total4 = blocks4 * n;
        TapeMachineSwitcher small, large;
        swissDeck (small); swissDeck (large);
        small.prepare (kRate, block); large.prepare (kRate, block);
        Render ofSmall (total4), ofLarge (total4);
        run (small, ofSmall, block, 0, blocks4, [&] (std::size_t b) { if (b == at4) small.setTapeSpeed (2); });
        run (large, ofLarge, 4 * block, 0, blocks4 / 4, [&] (std::size_t b) { if (b == at4 / 4) large.setTapeSpeed (2); });
        hold ("a block four times the prepared size, through a switch", large.fadesStarted() == 1 && peakDb (ofLarge, 0, total4) > -60.0, "one fade, not silent");
        hold ("a block four times the prepared size, through a switch", differing (ofSmall, ofLarge, 0, total4) == 0,
              std::to_string (differing (ofSmall, ofLarge, 0, total4)) + " samples differ from the run at the prepared size (must be 0)");
    }
    // A block that is not a multiple of the prepared size (200 against 64): three pieces of
    // 64 and one of 8. With nothing switched that is one path fed the same pieces.
    {
        const std::size_t callSize = 200, calls = 360;
        TapeMachineSwitcher switcher;
        TapeMachineDSP single;
        swissDeck (switcher); swissDeck (single);
        switcher.prepare (kRate, block); single.prepare (kRate, block);
        Render ofSwitcher (calls * callSize), ofSingle (calls * callSize);
        std::vector<float> inL (callSize), inR (callSize);
        for (std::size_t c = 0; c < calls; ++c)
        {
            if (c == 100) { switcher.setReproHf (3.0f); single.setReproHf (3.0f); }
            for (std::size_t i = 0; i < callSize; ++i) programme (c * callSize + i, inL[i], inR[i]);
            const float* ins[2] = { inL.data(), inR.data() };
            float* outs[2] = { ofSwitcher.left.data() + c * callSize, ofSwitcher.right.data() + c * callSize };
            switcher.processBlock (ins, outs, 2, static_cast<int> (callSize));
            for (std::size_t done = 0; done < callSize; done += 64)
            {
                const int piece = static_cast<int> (std::min<std::size_t> (64, callSize - done));
                const float* pieceIn[2] = { inL.data() + done, inR.data() + done };
                float* pieceOut[2] = { ofSingle.left.data() + c * callSize + done, ofSingle.right.data() + c * callSize + done };
                single.processBlock (pieceIn, pieceOut, 2, piece);
            }
        }
        hold ("a block of 200 against 64 prepared", peakDb (ofSingle, 0, calls * callSize) > -60.0 && differing (ofSwitcher, ofSingle, 0, calls * callSize) == 0,
              std::to_string (differing (ofSwitcher, ofSingle, 0, calls * callSize)) + " samples differ from one path fed pieces of 64, 64, 64 and 8 (must be 0)");
    }
}

// --- the meters at the handover ---------------------------------------------------------------
void checkMeters()
{
    const int block = 64;
    const std::size_t n = 64, at = kSwitchBlockAt, blocks = at + 200;
    const std::size_t fadeBlocks = static_cast<std::size_t> (TapeMachineSwitcher::kFadeSec * static_cast<float> (kRate)) / n + 2;
    TapeMachineSwitcher switcher;
    swissDeck (switcher);
    switcher.prepare (kRate, block);
    Render out (blocks * n);
    float before = 0.0f, lowest = 1.0e9f, lowestIn = 1.0e9f, beforeIn = 0.0f;
    std::vector<float> inL (n), inR (n);
    for (std::size_t b = 0; b < blocks; ++b)
    {
        if (b == at) switcher.setCalibration (3);
        for (std::size_t i = 0; i < n; ++i) programme (b * n + i, inL[i], inR[i]);
        const float* ins[2] = { inL.data(), inR.data() };
        float* outs[2] = { out.left.data() + b * n, out.right.data() + b * n };
        switcher.processBlock (ins, outs, 2, block);
        if (b == at - 1) { before = switcher.getVuL(); beforeIn = switcher.getInVuL(); }
        if (b >= at && b < at + fadeBlocks + 20) { lowest = std::min (lowest, switcher.getVuL()); lowestIn = std::min (lowestIn, switcher.getInVuL()); }
    }
    holdAtLeast ("the meters through a switch", "lowest output VU reading from the switch to 20 blocks after the fade, against the reading before, dB", toDb (lowest) - toDb (before), -1.0);
    holdAtLeast ("the meters through a switch", "lowest input VU reading over the same time, against the reading before, dB", toDb (lowestIn) - toDb (beforeIn), -1.0);
    hold ("the meters through a switch", before > 1.0e-3f, "the reading before is not zero");

    // And on the way back from bypass, where the path that comes in is a new one: the output
    // peak meter (the VU meters rest while the input is passed through).
    TapeMachineSwitcher back;
    swissDeck (back);
    back.setBypass (true);
    back.prepare (kRate, block);
    before = 0.0f; lowest = 1.0e9f;
    for (std::size_t b = 0; b < blocks; ++b)
    {
        if (b == at) back.setBypass (false);
        for (std::size_t i = 0; i < n; ++i) programme (b * n + i, inL[i], inR[i]);
        const float* ins[2] = { inL.data(), inR.data() };
        float* outs[2] = { out.left.data() + b * n, out.right.data() + b * n };
        back.processBlock (ins, outs, 2, block);
        if (b == at - 1) before = back.getOutPeakL();
        if (b >= at && b < at + 60) lowest = std::min (lowest, back.getOutPeakL());
    }
    holdAtLeast ("the meters on the way back from bypass", "lowest output peak reading in the 60 blocks from the switch, against the reading before, dB", toDb (lowest) - toDb (before), -1.0);
    hold ("the meters on the way back from bypass", before > 1.0e-3f, "the reading before is not zero");

    // In bypass the running path passes the input on and does not process it: the input peak
    // meter reads the input as it comes in, not the input after an Input gain of -12 dB.
    TapeMachineSwitcher idle;
    swissDeck (idle);
    idle.setInputGainDb (-12.0f);
    idle.prepare (kRate, block);
    float peakIn = 0.0f;
    for (std::size_t b = 0; b < 400; ++b)
    {
        if (b == 100) idle.setBypass (true);
        for (std::size_t i = 0; i < n; ++i) { programme (b * n + i, inL[i], inR[i]); if (b >= 350) peakIn = std::max (peakIn, std::abs (inL[i])); }
        const float* ins[2] = { inL.data(), inR.data() };
        float* outs[2] = { out.left.data() + b * n, out.right.data() + b * n };
        idle.processBlock (ins, outs, 2, block);
    }
    holdAtLeast ("the meters in bypass", "input peak reading against the peak of the input itself, dB", toDb (idle.getInPeakL()) - toDb (peakIn), -1.0);
    holdAtMost ("the meters in bypass", "input peak reading against the peak of the input itself, dB", toDb (idle.getInPeakL()) - toDb (peakIn), 1.0);
}

// --- no allocation -----------------------------------------------------------------------------
void checkNoAllocation()
{
    const int block = 64;
    const std::size_t n = 64, at = kSwitchBlockAt, blocks = at + 400;
    TapeMachineSwitcher switcher;
    swissDeck (switcher);
    switcher.prepare (kRate, block);
    std::vector<float> inL (n), inR (n), outL (n), outR (n);
    const long before = allocations.load (std::memory_order_relaxed);
    for (std::size_t b = 0; b < blocks; ++b)
    {
        if (b == at) { switcher.setTapeMachine (1); switcher.setInputGainDb (-6.0f); }
        if (b == at + 100) switcher.setBypass (true);
        if (b == at + 150) switcher.setBypass (false);
        if (b == at + 200) switcher.setTapeSpeed (2);
        for (std::size_t i = 0; i < n; ++i) programme (b * n + i, inL[i], inR[i]);
        const float* ins[2] = { inL.data(), inR.data() };
        float* outs[2] = { outL.data(), outR.data() };
        switcher.processBlock (ins, outs, 2, block);
    }
    const long allocated = allocations.load (std::memory_order_relaxed) - before;
    hold ("processing through two switches and a bypass", allocated == 0 && switcher.fadesStarted() == 2,
          std::to_string (allocated) + " allocations (must be 0), " + std::to_string (switcher.fadesStarted()) + " fades (must be 2)");
}
} // namespace

int main (int argc, char** argv)
{
    printAll = argc > 1 && std::string (argv[1]) == "--print";

    const auto nothing = [] (TapeMachineSettings&, std::size_t) {};
    checkOnePath ("steady, Swiss", swissDeck, nothing);
    checkOnePath ("steady, American, block 512", americanDeck, nothing, 512);
    checkOnePath ("steady, mono", swissDeck, nothing, 64, 1);
    checkOnePath ("knobs on every block", swissDeck, [] (TapeMachineSettings& d, std::size_t b) {
        const float t = static_cast<float> (b % 200) / 200.0f;
        d.setInputGainDb (3.0f + 4.0f * t); d.setBias (40.0f + 20.0f * t); d.setHighpassHz (20.0f + 100.0f * t);
        d.setLowpassHz (20000.0f - 8000.0f * t); d.setReproHf (6.0f * t - 3.0f); d.setNoiseAmount (20.0f * t); d.setAutoCal (b % 400 < 200);
    });
    checkOnePath ("tape type, EQ standard, signal path and head width switched", americanDeck, [] (TapeMachineSettings& d, std::size_t b) {
        if (b == 300) d.setTapeType (3);
        if (b == 500) d.setEqStandard (1);
        if (b == 700) d.setSignalPath (2);
        if (b == 900) d.setHeadWidth (2);
    });
    // Three steps of 4 dB down are three knob moves, though they add up to 12 dB: what counts
    // is the drop from where the running path is, not from where it started. Up is never a switch.
    checkOnePath ("Input down by 4 dB three times, then up by 21 dB", swissDeck, [] (TapeMachineSettings& d, std::size_t b) {
        if (b == 300) d.setInputGainDb (-1.0f);
        if (b == 500) d.setInputGainDb (-5.0f);
        if (b == 700) d.setInputGainDb (-9.0f);
        if (b == 900) d.setInputGainDb (12.0f);
    });
    // Unlinked, the levels are knobs whatever their size: a drop of Input is not a switch.
    checkOnePath ("Gain Link off: Input down by 9 dB, Output up by 9, Input up by 12", [] (TapeMachineSettings& d) { swissDeck (d); d.setAutoComp (false); },
                  [] (TapeMachineSettings& d, std::size_t b) {
        if (b == 300) d.setInputGainDb (-6.0f);
        if (b == 500) d.setOutputGainDb (9.0f);
        if (b == 700) d.setInputGainDb (6.0f);
    });
    checkOnePath ("Input down by exactly 6 dB", swissDeck, [] (TapeMachineSettings& d, std::size_t b) {
        if (b == 500) d.setInputGainDb (-3.0f);
    });
    checkOnePath ("the Swiss deck switched from 15 to 3.75 IPS (the same speed there)", swissDeck, [] (TapeMachineSettings& d, std::size_t b) {
        if (b == 500) d.setTapeSpeed (3);
    });

    const Setting toAmerican = [] (TapeMachineSettings& d) { d.setTapeMachine (1); };
    const Setting toThirty   = [] (TapeMachineSettings& d) { d.setTapeSpeed (2); };
    const Setting toPlusNine = [] (TapeMachineSettings& d) { d.setCalibration (3); };
    const Setting inputDown  = [] (TapeMachineSettings& d) { d.setInputGainDb (-6.0f); };
    checkSwitch ("calibration +6 to +9", swissDeck, { toPlusNine }, 1, 64, true);
    checkSwitch ("speed 15 to 30 IPS", swissDeck, { toThirty }, 1, 64, true);
    checkSwitch ("Swiss to American", swissDeck, { toAmerican }, 1, 64, true);
    checkSwitch ("Input down by 9 dB", swissDeck, { inputDown }, 1, 64, true);
    checkSwitch ("calibration +6 to +9", americanDeck, { toPlusNine }, 1, 512, true);
    checkSwitch ("speed 15 to 30 IPS", americanDeck, { toThirty }, 1, 2048, true);
    checkSwitch ("a preset in one block", swissDeck, { [] (TapeMachineSettings& d) { presetDeck (d); presetLevel (d); presetTone (d); } }, 1);
    checkSwitch ("a preset over two blocks", swissDeck, { presetDeck, [] (TapeMachineSettings& d) { presetLevel (d); presetTone (d); } }, 2);
    checkSwitch ("a preset over three blocks", swissDeck, { presetDeck, presetLevel, presetTone }, 3);
    checkSwitch ("a preset over two blocks", swissDeck, { presetDeck, [] (TapeMachineSettings& d) { presetLevel (d); presetTone (d); } }, 2, 512);
    // Four parts: the fade starts in the block of the fourth, on all four. A fifth comes
    // after its start, and the incoming path takes it then.
    checkSwitch ("a preset over four blocks", swissDeck, { presetDeck, presetLevel, [] (TapeMachineSettings& d) { d.setHighpassHz (40.0f); },
                                                           [] (TapeMachineSettings& d) { d.setReproHf (-3.0f); } }, 3);
    checkSwitch ("a preset over five blocks", swissDeck, { presetDeck, presetLevel, [] (TapeMachineSettings& d) { d.setHighpassHz (40.0f); },
                                                           [] (TapeMachineSettings& d) { d.setReproHf (-3.0f); },
                                                           [] (TapeMachineSettings& d) { d.setReproLf (2.0f); } }, 3);
    // A path that is linked is kept as it is through the wait and the fade: the levels of the
    // new setting are not for it.
    checkSwitch ("linked to unlinked, with the calibration", hotLinked,
                 { [] (TapeMachineSettings& d) { d.setCalibration (3); d.setAutoComp (false); d.setInputGainDb (-9.1f); d.setOutputGainDb (9.1f); } }, 1);
    // The second part changes the sign of two settings and nothing else: it is a part like any
    // other, the fade waits for the block after it and starts on it.
    checkSwitch ("a preset over two blocks, the second two changes of sign",
                 [] (TapeMachineSettings& d) { swissDeck (d); d.setReproLf (3.0f); d.setReproLmf (2.0f); },
                 { toThirty, [] (TapeMachineSettings& d) { d.setReproLf (-3.0f); d.setReproLmf (-2.0f); } }, 2);
    checkSecondSwitch();
    checkKnobsInAFade();
    checkSwitchTakenBack();
    checkUnlinkedToLinkedDrop();
    checkLinkedRiseTakenBack();
    checkThroughOnAndOff();
    checkThroughInAFade (false);
    checkThroughInAFade (true);
    checkThroughAndBackInAFade();
    checkThroughDelayIsTakenPerFade();
    checkThroughTurnsRound();
    checkThroughFirstBlock();
    checkPathDelay();
    checkWaitsStartOver();
    checkUnlinked();
    checkInputDropInAFade();
    checkResetInAFade();
    checkResetInTheWait();
    checkEveryBlock (false);
    checkEveryBlock (true);
    checkBuffers();
    checkMeters();
    checkNoAllocation();

    if (failures == 0) std::printf ("SwitcherTest: all checks passed\n");
    else               std::printf ("SwitcherTest: %d check(s) FAILED\n", failures);
    return failures == 0 ? 0 : 1;
}
