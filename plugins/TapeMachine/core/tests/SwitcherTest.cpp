// SwitcherTest: TapeMachineSwitcher, the two paths and the morph between them.
//
// What it holds, in the order of the checks:
//   - Nothing switched: the switcher is one TapeMachineDSP, bit for bit, whatever else is set
//     (knobs every block, EQ standard, signal path, head width).
//   - A switch (the machine, the speed, the tape type or the calibration; with Gain Link on,
//     a drop of Input beyond 2 dB):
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
//     the output or more, and moves to the latency under that; with the lowpass open it is
//     the latency throughout (0.021 ms more on the American deck's tape at 3.75 IPS: a
//     sample at 44.1 and 48 kHz, two at 88.2 and 96 kHz, four at 176.4 and 192 kHz). To
//     the bit wherever the paths or the delayed input are alone in the output, and within
//     1e-6 of the mix elsewhere, with wow and flutter at 0 and as the plugin has them.
//     Switched the other way before it is through, the fade turns round where it stands.
//     Asked for in a fade between two paths, it takes that fade's output with it, and a
//     switch of the deck that arrives on the way starts no fade. The latency reported is the
//     paths' after every block, passed through or not. The first block after prepare() and
//     after reset() starts on what is asked for. With the input delayed as the switcher
//     delays it, no tone from 100 Hz to 16 kHz is more than 120 degrees from a path's output
//     (130 with the lowpass engaged), on each deck at every speed, on the Repro and the Input path.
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
#include "../../../shared-daf/tests/DuskTestGroups.hpp"
#include "TapeMachineSwitcher.hpp"
#include "TapeMachineParamMapping.hpp"
#include "TapeMachinePresets.hpp"

#include <algorithm>
#include <array>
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
#include <string_view>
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
bool lowTone = false;       // an 80 Hz tone in place of the chord: a fast move of gain is a click on it
double monitorToneHz = 0.0; // a -6 dBFS test tone for monitor changes (#429)
void programme (std::size_t pos, float& left, float& right)
{
    if (lowTone)
    {
        left = right = static_cast<float> (0.25 * std::sin (6.283185307179586 * 80.0 * static_cast<double> (pos) / kRate));
        return;
    }
    if (monitorToneHz > 0.0)
    {
        left = right = static_cast<float> (0.5 * std::sin (6.283185307179586 * monitorToneHz * static_cast<double> (pos) / kRate));
        return;
    }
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
std::size_t firstDifference (const Render& a, const Render& b, std::size_t from, std::size_t to, bool rightToo = true)
{
    const std::size_t end = std::min (to, std::min (a.left.size(), b.left.size()));
    for (std::size_t i = from; i < end; ++i)
        if (std::memcmp (&a.left[i], &b.left[i], sizeof (float)) != 0
            || (rightToo && std::memcmp (&a.right[i], &b.right[i], sizeof (float)) != 0))
            return i;
    return end;
}
double largestDifference (const Render& a, const Render& b, std::size_t from, std::size_t to, bool rightToo = true)
{
    double worst = 0.0;
    const std::size_t end = std::min (to, std::min (a.left.size(), b.left.size()));
    for (std::size_t i = from; i < end; ++i)
    {
        const double left = std::abs (static_cast<double> (a.left[i]) - b.left[i]);
        const double right = rightToo ? std::abs (static_cast<double> (a.right[i]) - b.right[i]) : 0.0;
        if (! std::isfinite (left) || ! std::isfinite (right))
            return std::numeric_limits<double>::quiet_NaN();
        worst = std::max ({ worst, left, right });
    }
    return worst;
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
    single.prepare (kRate, block, TapeMachineDSP::Transitions::Switcher);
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
    fresh.prepare (kRate, block, TapeMachineDSP::Transitions::Switcher);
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
        const std::size_t latency = static_cast<std::size_t> (switcher.latencySamples()), zero = s.fadeFirst + latency, ms = static_cast<std::size_t> (kRate / 1000.0);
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

// --- leaving the Input path -----------------------------------------------------------------
// Input to Repro or Sync used to reach the running path directly. The tape block's other stages
// had not run on Input, so going back to a tape path resumed them from where they stopped: the
// largest sample step in the 5 ms after the switch was 3 to 6 times the tone's own (#429).
// The monitor fades within the running path in both directions, without a deck fade.
// Both decks and destinations, starting on Input and returning after 4 and 37 blocks.
void checkLeavingInput()
{
    monitorToneHz = 1000.0;
    const int block = 64;
    const std::size_t n = 64;
    const std::size_t at = kSwitchBlockAt;          // 1 s, the block the first switch arrives in
    const std::size_t blocks = at + 750;
    const std::size_t ms = static_cast<std::size_t> (kRate / 1000.0);
    const std::size_t returns[] = { 4, 37 };        // blocks on Input before the way back

    for (const int machine : { 0, 1 })
        for (const int destination : { int { duskaudio::TapeCore::Repro }, int { duskaudio::TapeCore::Sync } })
            for (const int channels : { 2, 1 })
            {
                const auto setup = [=] (TapeMachineSwitcher& d, int startPath) {
                    d.setTapeMachine (machine); d.setTapeSpeed (1); d.setTapeType (0); d.setCalibration (1);
                    d.setSignalPath (startPath); d.setNoiseAmount (0.0f);
                };
                const std::string shape = std::string (machine == 0 ? "Swiss" : "American") + " deck, Input to "
                                        + (destination == int { duskaudio::TapeCore::Repro } ? "Repro" : "Sync")
                                        + (channels == 1 ? ", mono" : "");
                // From the start on Input.
                {
                    TapeMachineSwitcher switcher;
                    setup (switcher, duskaudio::TapeCore::Input);
                    switcher.prepare (kRate, block);
                    Render out (blocks * n);
                    run (switcher, out, block, 0, blocks, [&] (std::size_t b) {
                        if (b == at) switcher.setSignalPath (destination);
                    }, channels);
                    const std::size_t event = at * n;
                    const double step = jumpDb (out, event, event + 5 * ms)
                                      - std::max (jumpDb (out, event - 250 * ms, event), jumpDb (out, event + 100 * ms, event + 150 * ms));
                    holdAtMost ("leaving Input, " + shape, "largest sample jump in the 5 ms after the switch over the largest before and after, dB", step, 3.0);
                    hold ("leaving Input, " + shape, switcher.fadesStarted() == 0,
                          std::to_string (switcher.fadesStarted()) + " deck fades started (must be 0)");
                }
                // A round trip: Repro, Input, and back to the tape path after 4 and 37 blocks.
                for (const std::size_t backAfter : returns)
                {
                    const std::size_t back = at + backAfter;
                    TapeMachineSwitcher switcher;
                    setup (switcher, duskaudio::TapeCore::Repro);
                    switcher.prepare (kRate, block);
                    Render out (blocks * n);
                    run (switcher, out, block, 0, blocks, [&] (std::size_t b) {
                        if (b == at) switcher.setSignalPath (duskaudio::TapeCore::Input);
                        if (b == back) switcher.setSignalPath (destination);
                    }, channels);
                    // The same bound applies to the way into Input.
                    const std::size_t into = at * n;
                    const double inStep = jumpDb (out, into, into + 5 * ms)
                                        - std::max (jumpDb (out, into - 250 * ms, into), jumpDb (out, into + 100 * ms, into + 150 * ms));
                    holdAtMost ("into Input, " + shape, "largest sample jump in the 5 ms after the switch over the largest before and after, dB", inStep, 3.0);
                    const std::size_t event = back * n;
                    const double step = jumpDb (out, event, event + 5 * ms)
                                      - std::max (jumpDb (out, event - 250 * ms, event), jumpDb (out, event + 100 * ms, event + 150 * ms));
                    const std::string trip = shape + ", back after " + std::to_string (backAfter) + " blocks on Input";
                    holdAtMost ("leaving Input, " + trip, "largest sample jump in the 5 ms after the switch over the largest before and after, dB", step, 3.0);
                    hold ("leaving Input, " + trip, switcher.fadesStarted() == 0,
                          std::to_string (switcher.fadesStarted()) + " deck fades started (must be 0)");
                }
            }
    monitorToneHz = 0.0;
}

// --- a path-only change does not wait -------------------------------------------------------
// A deck switch waits for the rest of its preset. An isolated Input -> Repro/Sync change is
// not one: it must start its fade in the block that receives it. Held against an uninterrupted
// Input render, so an event that is dropped rather than delayed also fails. Both block sizes,
// the 85.33 ms selection being one 4096-frame block and 64 blocks of 64 frames.
void checkPathOnlyTiming()
{
    monitorToneHz = 1000.0;
    for (const int machine : { 0, 1 })
        for (const int destination : { int { duskaudio::TapeCore::Repro }, int { duskaudio::TapeCore::Sync } })
            for (const int block : { 64, 4096 })
            {
                const std::size_t n = static_cast<std::size_t> (block);
                const std::size_t at = static_cast<std::size_t> (kRate) / n;
                const std::size_t holdBlocks = 4096 / n;
                const std::size_t blocks = at + holdBlocks + static_cast<std::size_t> (kRate) / n;
                const auto setup = [=] (TapeMachineSettings& d) {
                    if (machine == 0) swissDeck (d); else americanDeck (d);
                    d.setSignalPath (duskaudio::TapeCore::Input);
                };
                TapeMachineSwitcher switcher, uninterrupted;
                setup (switcher); setup (uninterrupted);
                switcher.prepare (kRate, block);
                uninterrupted.prepare (kRate, block);
                Render out (blocks * n), inputOnly (blocks * n);
                run (switcher, out, block, 0, blocks, [&] (std::size_t b) {
                    if (b == at) switcher.setSignalPath (destination);
                    if (b == at + holdBlocks) switcher.setSignalPath (duskaudio::TapeCore::Input);
                });
                run (uninterrupted, inputOnly, block, 0, blocks);
                const std::size_t event = at * n, eventEnd = (at + holdBlocks) * n;
                const std::size_t first = firstDifference (out, inputOnly, event, inputOnly.left.size());
                const double moved = largestDifference (out, inputOnly, event, eventEnd);
                char what[200], reading[200];
                std::snprintf (what, sizeof (what), "an 85.33 ms %s selection from Input, %s deck, block %d",
                               destination == int { duskaudio::TapeCore::Repro } ? "Repro" : "Sync",
                               machine == 0 ? "Swiss" : "American", block);
                std::snprintf (reading, sizeof (reading), "first difference %lld samples into the receiving block (must be inside its %d)",
                               static_cast<long long> (first - event), block);
                hold (what, first < event + n, reading);
                std::snprintf (reading, sizeof (reading), "largest difference from uninterrupted Input over the selection = %.3g (must be more than 1e-6)",
                               moved);
                hold (what, moved > 1.0e-6, reading);
            }
    monitorToneHz = 0.0;
}

// A held selection must reach the destination, and the whole fade must stay click-free and
// without a hole. Allow the shared output filters to settle, then compare the samples to
// a path that started on the destination. The continuously running filters have different
// history, but the settled output must agree.
void checkPathOnlyHeld()
{
    monitorToneHz = 1000.0;
    for (const int machine : { 0, 1 })
        for (const int destination : { int { duskaudio::TapeCore::Repro }, int { duskaudio::TapeCore::Sync } })
            for (const int block : { 64, 4096 })
            {
                const std::size_t n = static_cast<std::size_t> (block);
                const std::size_t at = static_cast<std::size_t> (kRate) / n;
                const std::size_t blocks = at + static_cast<std::size_t> (kRate * 1.5) / n;
                const auto setup = [=] (TapeMachineSettings& d) {
                    if (machine == 0) swissDeck (d); else americanDeck (d);
                    d.setSignalPath (duskaudio::TapeCore::Input);
                };
                const auto destinationSetup = [=] (TapeMachineSettings& d) {
                    if (machine == 0) swissDeck (d); else americanDeck (d);
                    d.setSignalPath (destination);
                };
                TapeMachineSwitcher switcher;
                setup (switcher);
                switcher.prepare (kRate, block);
                Render out (blocks * n);
                run (switcher, out, block, 0, blocks, [&] (std::size_t b) { if (b == at) switcher.setSignalPath (destination); });

                TapeMachineDSP fresh;
                destinationSetup (fresh);
                fresh.prepare (kRate, block);
                Render ofNew (blocks * n);
                run (fresh, ofNew, block, at, blocks);

                const std::size_t event = at * n;
                // Leave room for the output filters' delay after the transition.
                const std::size_t fadeEnd = event + static_cast<std::size_t> (0.060 * kRate)
                                                + static_cast<std::size_t> (switcher.latencySamples());
                const std::size_t ms = static_cast<std::size_t> (kRate / 1000.0);
                const std::string what = std::string ("a held ") + (destination == int { duskaudio::TapeCore::Repro } ? "Repro" : "Sync")
                                       + " selection from Input, " + (machine == 0 ? "Swiss" : "American")
                                       + " deck, block " + std::to_string (block);
                const std::size_t settled = fadeEnd + 500 * ms;
                holdAtMost (what, "largest difference from the destination after settling",
                            largestDifference (out, ofNew, settled, ofNew.left.size()), 1.0e-4);
                const double jump = jumpDb (out, event, fadeEnd)
                                  - std::max (jumpDb (out, event - 250 * ms, event), jumpDb (out, fadeEnd + 100 * ms, fadeEnd + 150 * ms));
                holdAtMost (what, "largest sample jump over the whole fade over the largest before and after, dB", jump, 3.0);
                const double floor = std::min (rmsDb (out, event - 250 * ms, event), rmsDb (out, fadeEnd + 100 * ms, fadeEnd + 150 * ms));
                double dip = 0.0;
                const std::size_t window = 5 * ms;
                for (std::size_t s = event; s + window <= fadeEnd; s += ms)
                    dip = std::min (dip, rmsDb (out, s, s + window) - floor);
                holdAtLeast (what, "lowest 5 ms over the whole fade under the quieter of before and after, dB", dip, -6.0);
            }
    monitorToneHz = 0.0;
}

// The first callback after prepare() or reset(): Input was the setting then, and the request
// arrives now. There is no heard old path to fade from, so the first block must be the requested
// path, not Input followed by a fade.
void checkPathOnlyFirstBlock()
{
    monitorToneHz = 1000.0;
    const int block = 64;
    const std::size_t n = 64, blocks = 400, resetAt = 100;
    for (const int machine : { 0, 1 })
        for (const int destination : { int { duskaudio::TapeCore::Repro }, int { duskaudio::TapeCore::Sync } })
        {
            const auto input = [=] (TapeMachineSettings& d) {
                if (machine == 0) swissDeck (d); else americanDeck (d);
                d.setSignalPath (duskaudio::TapeCore::Input);
            };
            const auto dest = [=] (TapeMachineSettings& d) {
                if (machine == 0) swissDeck (d); else americanDeck (d);
                d.setSignalPath (destination);
            };
            const std::string shape = std::string (machine == 0 ? "Swiss" : "American") + " deck, Input to "
                                    + (destination == int { duskaudio::TapeCore::Repro } ? "Repro" : "Sync");
            {   // prepare() with Input, Repro/Sync requested before block 0.
                TapeMachineSwitcher switcher, reference;
                input (switcher); input (reference);
                switcher.prepare (kRate, block);
                dest (reference);
                reference.prepare (kRate, block);
                Render out (blocks * n), expected (blocks * n);
                run (switcher, out, block, 0, blocks, [&] (std::size_t b) { if (b == 0) switcher.setSignalPath (destination); });
                run (reference, expected, block, 0, blocks);
                hold ("the first callback after prepare(), " + shape, differing (out, expected, 0, n) == 0,
                      std::to_string (differing (out, expected, 0, n)) + " samples of the first block differ from a path prepared on the destination (must be 0)");
            }
            {   // reset() while on Input, Repro/Sync requested before the next block.
                TapeMachineSwitcher switcher, reference;
                input (switcher); input (reference);
                switcher.prepare (kRate, block);
                reference.prepare (kRate, block);
                Render out (blocks * n), expected (blocks * n);
                run (switcher, out, block, 0, blocks, [&] (std::size_t b) {
                    if (b == resetAt) { switcher.reset(); switcher.setSignalPath (destination); }
                });
                run (reference, expected, block, 0, blocks, [&] (std::size_t b) {
                    if (b == resetAt) { reference.setSignalPath (destination); reference.reset(); }
                });
                hold ("the first callback after reset(), " + shape, differing (out, expected, resetAt * n, (resetAt + 1) * n) == 0,
                      std::to_string (differing (out, expected, resetAt * n, (resetAt + 1) * n)) + " samples of the first block differ from a path reset on the destination (must be 0)");
            }
        }
    monitorToneHz = 0.0;
}

// A reversal in the middle of the fade must stay continuous and settle on the path asked for
// again (Input). The same full-fade click and dip bounds as a held selection, and the level
// after the fade held to uninterrupted Input.
void checkPathOnlyReversal()
{
    monitorToneHz = 1000.0;
    const int block = 64;
    const std::size_t n = 64, at = kSwitchBlockAt, blocks = at + 750;
    const std::size_t event = at * n;
    const std::size_t fadeEnd = event + static_cast<std::size_t> (0.060 * kRate);
    const std::size_t ms = static_cast<std::size_t> (kRate / 1000.0);
    for (const int machine : { 0, 1 })
        for (const int destination : { int { duskaudio::TapeCore::Repro }, int { duskaudio::TapeCore::Sync } })
        {
            const auto input = [=] (TapeMachineSettings& d) {
                if (machine == 0) swissDeck (d); else americanDeck (d);
                d.setSignalPath (duskaudio::TapeCore::Input);
            };
            TapeMachineSwitcher switcher, uninterrupted;
            input (switcher); input (uninterrupted);
            switcher.prepare (kRate, block);
            uninterrupted.prepare (kRate, block);
            Render out (blocks * n), inputOnly (blocks * n);
            const std::size_t reversal = at + 15;      // 20 ms into the monitor fade
            run (switcher, out, block, 0, blocks, [&] (std::size_t b) {
                if (b == at) switcher.setSignalPath (destination);
                if (b == reversal) switcher.setSignalPath (duskaudio::TapeCore::Input);
            });
            run (uninterrupted, inputOnly, block, 0, blocks);
            const std::string what = std::string ("a reversal to Input in the middle of an Input to ")
                                   + (destination == int { duskaudio::TapeCore::Repro } ? "Repro" : "Sync")
                                   + " fade, " + (machine == 0 ? "Swiss" : "American") + " deck";
            const double jump = jumpDb (out, event, fadeEnd)
                              - std::max (jumpDb (out, event - 250 * ms, event), jumpDb (out, fadeEnd + 100 * ms, fadeEnd + 150 * ms));
            holdAtMost (what, "largest sample jump over the whole fade over the largest before and after, dB", jump, 3.0);
            const double floor = std::min (rmsDb (out, event - 250 * ms, event), rmsDb (out, fadeEnd + 100 * ms, fadeEnd + 150 * ms));
            double dip = 0.0;
            const std::size_t window = 5 * ms;
            for (std::size_t s = event; s + window <= fadeEnd; s += ms)
                dip = std::min (dip, rmsDb (out, s, s + window) - floor);
            holdAtLeast (what, "lowest 5 ms over the whole fade under the quieter of before and after, dB", dip, -6.0);
            const std::size_t settled = fadeEnd + 100 * ms;
            const double level = std::abs (rmsDb (out, settled, settled + 100 * ms) - rmsDb (inputOnly, settled, settled + 100 * ms));
            holdAtMost (what, "level 100 ms after the fade against uninterrupted Input, dB", level, 0.25);
            holdAtMost (what, "largest sample difference from uninterrupted Input 100 ms after the fade", largestDifference (out, inputOnly, settled, settled + 100 * ms), 1.0e-3);
        }
    monitorToneHz = 0.0;
}

// A deck change can start its own fade while the outgoing deck is still blending its monitor.
// The whole overlap must stay continuous and settle on the requested monitor and deck.
void checkPathOnlyDeckOverlap()
{
    monitorToneHz = 1000.0;
    const int block = 64;
    const std::size_t n = 64, at = kSwitchBlockAt, blocks = at + 750;
    const std::size_t event = at * n, ms = static_cast<std::size_t> (kRate / 1000.0);
    for (const int destination : { int { duskaudio::TapeCore::Repro }, int { duskaudio::TapeCore::Sync } })
    {
        const auto input = [] (TapeMachineSettings& d) { swissDeck (d); d.setSignalPath (duskaudio::TapeCore::Input); };
        const auto destinationSetup = [=] (TapeMachineSettings& d) {
            americanDeck (d); d.setSignalPath (destination);
        };
        TapeMachineSwitcher switcher;
        input (switcher);
        switcher.prepare (kRate, block);
        Render out (blocks * n);
        run (switcher, out, block, 0, blocks, [&] (std::size_t b) {
            if (b == at) switcher.setSignalPath (destination);
            if (b == at + 15) switcher.setTapeMachine (1);      // 20 ms into the path fade
        });
        TapeMachineDSP reference;
        destinationSetup (reference);
        reference.prepare (kRate, block);
        Render expected (blocks * n);
        run (reference, expected, block, 0, blocks);
        const std::string what = std::string ("a deck change in the middle of an Input to ")
                               + (destination == int { duskaudio::TapeCore::Repro } ? "Repro" : "Sync") + " fade";
        hold (what, switcher.fadesStarted() == 1, std::to_string (switcher.fadesStarted()) + " deck fades started (must be 1)");
        const double jump = jumpDb (out, event, event + 200 * ms)
                          - std::max (jumpDb (out, event - 250 * ms, event), jumpDb (out, event + 600 * ms, event + 700 * ms));
        holdAtMost (what, "largest sample jump in the 200 ms after the path change over the largest before and settled, dB", jump, 3.0);
        const std::size_t settled = event + 300 * ms;
        const double level = std::abs (rmsDb (out, settled, settled + 100 * ms) - rmsDb (expected, settled, settled + 100 * ms));
        holdAtMost (what, "level 300 ms after the path change against the new deck and path, dB", level, 0.25);
        holdAtMost (what, "largest sample difference from the new deck and path 300 ms after the path change",
                    largestDifference (out, expected, settled, settled + 100 * ms), 1.0e-3);
    }
    monitorToneHz = 0.0;
}

void checkMonitorReversalOnBass()
{
    monitorToneHz = 35.0;
    constexpr int block = 64;
    constexpr std::size_t at = 375, blocks = 550;
    for (const int machine : { 0, 1 })
        for (const std::size_t blocksOnTape : { 25, 34 })
        {
            const std::size_t reversal = at + blocksOnTape;
            TapeMachineSwitcher switched, held;
            for (auto* deck : { &switched, &held })
            {
                deck->setTapeMachine (machine);
                deck->setCalibration (1);
                deck->setSignalPath (duskaudio::TapeCore::Input);
                deck->prepare (kRate, block);
            }
            Render returned (blocks * block), continued (blocks * block);
            run (switched, returned, block, 0, blocks, [&] (std::size_t b) {
                if (b == at) switched.setSignalPath (duskaudio::TapeCore::Repro);
                if (b == reversal) switched.setSignalPath (duskaudio::TapeCore::Input);
            });
            run (held, continued, block, 0, blocks, [&] (std::size_t b) {
                if (b == at) held.setSignalPath (duskaudio::TapeCore::Repro);
            });
            const std::string what = std::string (machine == 0 ? "35 Hz monitor reversal, Swiss" : "35 Hz monitor reversal, American")
                                   + " after " + std::to_string (blocksOnTape) + " blocks";
            const auto start = reversal * block, end = start + 240;
            holdAtMost (what, "largest jump at reversal over the held fade, dB",
                        jumpDb (returned, start, end) - jumpDb (continued, start, end), 3.0);
            holdAtLeast (what, "largest difference from holding Repro after the reversal",
                         largestDifference (returned, continued, start, blocks * block), 1.0e-3);
        }
    monitorToneHz = 0.0;
}

void checkDeckAndMonitorOnFirstBlock()
{
    constexpr int block = 4096;
    for (const bool afterReset : { false, true })
    {
        TapeMachineSwitcher switched, reference;
        Render actual (2 * block), expected (2 * block);
        for (auto* deck : { &switched, &reference })
        {
            deck->setSignalPath (duskaudio::TapeCore::Input);
            deck->prepare (kRate, block);
        }
        const auto select = [] (TapeMachineSwitcher& d) {
            d.setTapeMachine (duskaudio::TapeCore::American);
            d.setTapeSpeed (duskaudio::TapeCore::Speed_30_IPS);
            d.setSignalPath (duskaudio::TapeCore::Repro);
        };
        if (afterReset)
        {
            run (switched, actual, block, 0, 1);
            switched.reset();
        }
        select (switched);
        select (reference);
        reference.prepare (kRate, block);
        const std::size_t first = afterReset ? 1 : 0;
        run (switched, actual, block, first, first + 1);
        run (reference, expected, block, first, first + 1);
        const char* what = afterReset ? "deck and monitor requested after reset()" : "deck and monitor requested after prepare()";
        holdAtLeast (what, "reference peak, dBFS", peakDb (expected, first * block, (first + 1) * block), -40.0);
        holdAtMost (what, "largest difference from starting on the requested deck and path",
                    largestDifference (actual, expected, first * block, (first + 1) * block), 1.0e-6);
    }
}

void checkMonitorDuringDeckFade()
{
    constexpr int block = 64;
    constexpr std::size_t at = 375, on = at + 16, off = on + 24, blocks = 550;
    TapeMachineSwitcher switched, held;
    for (auto* deck : { &switched, &held })
    {
        swissDeck (*deck);
        deck->setSignalPath (duskaudio::TapeCore::Input);
        deck->prepare (kRate, block);
    }
    Render pulse (blocks * block), inputOnly (blocks * block);
    run (switched, pulse, block, 0, blocks, [&] (std::size_t b) {
        if (b == at) switched.setTapeMachine (duskaudio::TapeCore::American);
        if (b == on) switched.setSignalPath (duskaudio::TapeCore::Sync);
        if (b == off) switched.setSignalPath (duskaudio::TapeCore::Input);
    });
    run (held, inputOnly, block, 0, blocks, [&] (std::size_t b) {
        if (b == at) held.setTapeMachine (duskaudio::TapeCore::American);
    });
    constexpr auto what = "32 ms Sync selection during a deck fade";
    holdAtMost (what, "largest difference before Sync", largestDifference (pulse, inputOnly, 0, on * block), 0.0);
    hold (what, firstDifference (pulse, inputOnly, on * block, (on + 1) * block) < (on + 1) * block,
          "changes the audio in the block that receives Sync");
    holdAtLeast (what, "largest difference while Sync is selected",
                 largestDifference (pulse, inputOnly, on * block, off * block), 1.0e-4);
    holdAtMost (what, "largest difference after returning to Input",
                largestDifference (pulse, inputOnly, (off + 100) * block, blocks * block), 1.0e-3);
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
// levels it is compared with from then on are the ones it was given. Input goes down by
// 1.5 dB ten blocks into a fade and by another 1.5 dB fifteen blocks later: two knob moves,
// one fade (3 dB from where the fade started would be a switch).
void checkKnobsInAFade()
{
    const int block = 64;
    const std::size_t n = 64, at = kSwitchBlockAt, blocks = at + 750, total = blocks * n;
    const std::size_t fadeLen = static_cast<std::size_t> (TapeMachineSwitcher::kFadeSec * static_cast<float> (kRate));
    const char* what = "Input down by 1.5 dB twice in a fade";
    const auto events = [&] (TapeMachineSettings& d, std::size_t b) {
        if (b == at + 10) { d.setInputGainDb (1.5f); d.setReproHf (4.0f); }
        if (b == at + 25) d.setInputGainDb (0.0f);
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
    fresh.prepare (kRate, block, TapeMachineDSP::Transitions::Switcher);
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
// block: the drop is the switch. The kept path takes the Input with the link, and
// the switch is still there to wait for: one fade, to a path started afresh on the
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
    {   // With the plugin's wow and flutter (Wow 7, Flutter 3; the other settings as in the
        // rows above, so calibration +6 and Input +3, not the plugin's): the line they work on
        // is in the path and counted in the latency, so the delayed input is in step with it
        // as with them at 0. (Every measurement of this fade was first taken with them at 0,
        // where a line left out of the latency did not show: 20 samples, a comb in the fade.)
        const std::size_t n = 64, at = 24000 / n, blocks = at + 24000 / n;
        for (const int machine : { 0, 1 })
        {
            const Setting defaults = [machine] (TapeMachineSettings& d) {
                d.setTapeMachine (machine); d.setTapeSpeed (1); d.setTapeType (0); d.setCalibration (1); d.setInputGainDb (3.0f);
            };
            const Setting bypassedDefaults = [defaults] (TapeMachineSettings& d) { defaults (d); d.setBypass (true); };
            const std::string deck = machine == 0 ? "Swiss" : "American";
            Render on (blocks * n), off (blocks * n);
            pathInto (on, 64, 0, blocks, defaults);
            pathInto (off, 64, at, blocks, defaults);
            checkThrough ({ "bypass on, " + deck + " deck, wow and flutter as by default", defaults,
                            [at] (TapeMachineSettings& d, std::size_t b) { if (b == at) d.setBypass (true); }, blocks }, on);
            checkThrough ({ "bypass off, " + deck + " deck, wow and flutter as by default", bypassedDefaults,
                            [at] (TapeMachineSettings& d, std::size_t b) { if (b == at) d.setBypass (false); }, blocks }, off);
        }
    }
    {   // Off in the first block after the fade on has reached its end: the passthrough was
        // committed in the block the fade ended in, and the way back is onto the idle path
        // restarted, whatever the host's blocks are (the fade ends inside a block of 64 and
        // of 37, and at a block's end with blocks of 45). (Found in review: committed only at
        // the start of a block that still asked for the passthrough, in that block the same
        // path came back, with its state.)
        const std::size_t len = static_cast<std::size_t> (std::max (1, static_cast<int> (TapeMachineSwitcher::kThroughFadeSec * static_cast<float> (kRate))));
        for (const int b : { 64, 37, 45 })
        {
            const std::size_t bn = static_cast<std::size_t> (b), on = 24000 / bn, off = on + (len + bn - 1) / bn, total = off + 24000 / bn;
            Render wet (total * bn);
            pathInto (wet, b, 0, off, swissDeck);
            pathInto (wet, b, off, total, swissDeck);
            checkThrough ({ "bypass on, and off in the first block after its fade, block " + std::to_string (b), swissDeck,
                            [on, off] (TapeMachineSettings& d, std::size_t k) { if (k == on) d.setBypass (true); if (k == off) d.setBypass (false); }, total, b }, wet);
        }
    }
    const int block = 64;
    const std::size_t n = 64, at = kSwitchBlockAt, blocks = at + 400;
    {   // The Thru path, asked for on the Input path: the path goes on as it was, on the Input
        // path, and the delay of the input is that path's.
        const Setting onInput = [] (TapeMachineSettings& d) { americanDeck (d); d.setSignalPath (2); };
        Render wet (blocks * n);
        pathInto (wet, block, 0, blocks, onInput);
        checkThrough ({ "the Thru path on, from the Input path", onInput, [at] (TapeMachineSettings& d, std::size_t b) { if (b == at) d.setSignalPath (3); },
                        blocks, block, 0, 2, false, 0, true, onInput }, wet);
        Render back (blocks * n);
        pathInto (back, block, at, blocks, onInput);
        checkThrough ({ "the Thru path off, to the Input path", [] (TapeMachineSettings& d) { americanDeck (d); d.setSignalPath (3); },
                        [at] (TapeMachineSettings& d, std::size_t b) { if (b == at) d.setSignalPath (2); }, blocks }, back);
    }
    {   // Off together with a switch of the deck (a preset loaded on the Thru path sets the path
        // and the deck together), and with the deck switched while passed through: the path that
        // comes in is started on all of it, and there is no fade between paths.
        const Setting newDeck = [] (TapeMachineSettings& d) { swissDeck (d); d.setTapeMachine (1); d.setTapeSpeed (2); d.setCalibration (3); };
        Render wet (blocks * n);
        pathInto (wet, block, at, blocks, newDeck);
        checkThrough ({ "the Thru path off together with the machine, the speed and the calibration",
                        [] (TapeMachineSettings& d) { swissDeck (d); d.setSignalPath (3); },
                        [at] (TapeMachineSettings& d, std::size_t b) { if (b == at) { d.setSignalPath (0); d.setTapeMachine (1); d.setTapeSpeed (2); d.setCalibration (3); } },
                        blocks }, wet);
        Render both (blocks * n);
        pathInto (both, block, 0, blocks, swissDeck);
        pathInto (both, block, at + 200, blocks, newDeck);
        checkThrough ({ "bypass on, the deck switched while passed through, bypass off", swissDeck,
                        [at] (TapeMachineSettings& d, std::size_t b) {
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
                        [at] (TapeMachineSettings& d, std::size_t b) { if (b == at) { d.setBypass (true); d.setCalibration (3); } }, blocks }, wet);
        // With the American deck at 3.75 IPS, the one deck and speed with a delay of its own:
        // the delayed input stays in step with the path that is going out, the Swiss one.
        checkThrough ({ "bypass on together with the machine and the speed", swissDeck,
                        [at] (TapeMachineSettings& d, std::size_t b) { if (b == at) { d.setBypass (true); d.setTapeMachine (1); d.setTapeSpeed (3); } },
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

// The monitor fade continues underneath the Bypass and Thru fades, sample by sample.
void checkThroughInAPathFade()
{
    const int block = 64;
    const std::size_t n = 64, at = kSwitchBlockAt, on = at + 10, blocks = at + 400;
    const auto input = [] (TapeMachineSettings& d) { swissDeck (d); d.setSignalPath (duskaudio::TapeCore::Input); };
    Render wet (blocks * n);
    {
        TapeMachineSwitcher twin;
        input (twin);
        twin.prepare (kRate, block);
        run (twin, wet, block, 0, blocks, [&] (std::size_t b) { if (b == at) twin.setSignalPath (duskaudio::TapeCore::Repro); });
    }
    checkThrough ({ "bypass on ten blocks into an Input to Repro path fade", input,
                    [=] (TapeMachineSettings& d, std::size_t b) {
                        if (b == at) d.setSignalPath (duskaudio::TapeCore::Repro);
                        if (b == on) d.setBypass (true);
                    }, blocks, block, 0, 2, false, 0 }, wet);
    checkThrough ({ "Thru on ten blocks into an Input to Repro path fade", input,
                    [=] (TapeMachineSettings& d, std::size_t b) {
                        if (b == at) d.setSignalPath (duskaudio::TapeCore::Repro);
                        if (b == on) d.setSignalPath (duskaudio::TapeCore::Thru);
                    }, blocks, block, 0, 2, false, 0 }, wet);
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
    const auto toggled = [at] (bool first, std::size_t later) {
        return [=] (TapeMachineSettings& d, std::size_t b) { if (b == at) d.setBypass (first); if (b == at + later) d.setBypass (! first); };
    };
    {   // On, and off again in the fade: the path was never anything but processing.
        Render wet (blocks * n);
        pathInto (wet, block, 0, blocks, swissDeck);
        checkThrough ({ "bypass on, off again ten blocks later (in the fade)", swissDeck, toggled (true, 10), blocks }, wet);
    }
    // The fade is 33.75 of these blocks. Off again in the block after the one it ends in, or
    // a block later: the passthrough was committed where the fade ended, and the way back is
    // onto a path started afresh in that block. The same with the host's blocks worked through
    // in pieces of 16, one of which begins where the fade ends: where the pieces fall does not
    // decide whether the path is started afresh.
    for (const std::size_t later : { std::size_t { 34 }, std::size_t { 35 } })
        for (const int prepared : { 0, 16 })
        {
            const int pathBlock = prepared > 0 ? prepared : block;
            const std::size_t per = n / static_cast<std::size_t> (pathBlock);
            Render wet (blocks * n);
            pathInto (wet, pathBlock, 0, blocks * per, swissDeck);
            pathInto (wet, pathBlock, (at + later) * per, blocks * per, swissDeck);
            checkThrough ({ "bypass on, off again " + std::to_string (later) + " blocks later (" + (later == 34 ? "the fade just over" : "passed through for a block") + ")"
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

constexpr int kPhaseBlock = 64;
constexpr double kPhaseAmplitude = 0.125;   // -18 dBFS
constexpr double kTwoPi = 6.283185307179586;

struct TonePhase
{
    double radians;
    double amplitude;
};

TonePhase measureTonePhase (TapeMachineDSP& path, double rate, double frequency)
{
    path.prepare (rate, kPhaseBlock);
    const std::size_t settle = static_cast<std::size_t> (0.15 * rate) / kPhaseBlock * kPhaseBlock;
    const std::size_t total = settle + static_cast<std::size_t> (0.1 * rate) / kPhaseBlock * kPhaseBlock;
    std::array<float, kPhaseBlock> in, out, right;
    const float* ins[] = { in.data(), in.data() };
    float* outs[] = { out.data(), right.data() };
    double re = 0.0, im = 0.0;
    for (std::size_t pos = 0; pos < total; pos += kPhaseBlock)
    {
        for (std::size_t i = 0; i < kPhaseBlock; ++i)
            in[i] = static_cast<float> (kPhaseAmplitude * std::sin (kTwoPi * frequency * static_cast<double> (pos + i) / rate));
        path.processBlock (ins, outs, 2, kPhaseBlock);
        if (pos < settle) continue;
        for (std::size_t i = 0; i < kPhaseBlock; ++i)
        {
            const double t = kTwoPi * frequency * static_cast<double> (pos + i) / rate;
            re += out[i] * std::sin (t);
            im += out[i] * std::cos (t);
        }
    }
    return { std::atan2 (im, re), 2.0 * std::hypot (re, im) / static_cast<double> (total - settle) };
}

double phaseErrorDegrees (TonePhase tone, double rate, double frequency, int delay)
{
    return std::abs (std::remainder (tone.radians + kTwoPi * frequency * delay / rate, kTwoPi)) * 360.0 / kTwoPi;
}

// The delay of the input that is in step with a path is the path's. A fade between the two
// takes a tone down, at its middle, to the cosine of half the phase between them, so the
// measure is that phase, tone by tone from 100 Hz to 16 kHz, with the input delayed as the
// switcher delays it for those settings, with wow and flutter at 0 and as the plugin has
// them (Wow 7, Flutter 3), on the Repro path and on the Input path, which leaves the tape out
// (and with it the speed and the wow and flutter: its line is a fixed delay):
//   - on each deck, at every speed and at three sample rates, with the lowpass open, no tone
//     is more than 120 degrees from the path's output (none is taken down by more than 6 dB),
//     and the delay is the latency, one sample more at 48 kHz on the American deck's tape at
//     3.75 IPS (not on its Input path);
//   - with the lowpass at 16, 12, 8, 5 and 3 kHz, on both decks and at the three rates, no
//     tone that the path lets through (within 6 dB of the input) is more than 130 degrees
//     from it; and on the Repro path, with the delay of the open lowpass in place of its
//     own, some tone is further out. (On the Input path the filter's delay brings the two
//     closer in nine of those ten at 48 kHz; with the lowpass at 16 kHz on the Swiss deck,
//     where it is 0.68 of a sample, the delay with it reads 104 degrees and the one without
//     93: both within the bound.)
//   - what lies beyond the latency is rounded together with the 0.104 ms the latency counts;
//   - the delay grows as the filter's Q falls, and stays inside the delay line whatever the
//     lowpass is set to.
void checkPathDelay()
{
    // The largest phase, in degrees, between the path on `setup` and the input delayed by
    // `used` samples, over 24 tones from 100 Hz to 16 kHz (with `passbandOnly`, over those of
    // them that come out within 6 dB of the input); `at` is the tone it is at.
    const auto largestPhase = [] (double rate, const Setting& setup, int used, bool passbandOnly, bool wowAndFlutter, double& at, int& reported) {
        constexpr int tones = 24;
        double worst = 0.0;
        for (int k = 0; k < tones; ++k)
        {
            const double f = 100.0 * std::pow (160.0, static_cast<double> (k) / (tones - 1));
            TapeMachineDSP path;
            setup (path);
            if (! wowAndFlutter) { path.setWow (0.0f); path.setFlutter (0.0f); }
            path.setNoiseAmount (0.0f);
            const TonePhase tone = measureTonePhase (path, rate, f);
            reported = path.latencySamples();
            // A path that puts out something other than numbers has no phase: no reading
            // is the worst reading.
            if (! std::isfinite (tone.amplitude)) { at = f; return 360.0; }
            if (passbandOnly && tone.amplitude < kPhaseAmplitude * 0.5) continue;
            // Nor has a tone the path does not put out at all (atan2 (0, 0) reads 0): under
            // -120 dB of the tone put in, where every tone must come through, it is the worst
            // reading too (found by the automated review).
            if (! passbandOnly && tone.amplitude < kPhaseAmplitude * 1.0e-6) { at = f; return 360.0; }
            const double error = phaseErrorDegrees (tone, rate, f, used);
            if (error > worst) { worst = error; at = f; }
        }
        return worst;
    };
    for (const double rate : { 44100.0, 48000.0, 96000.0 })
    {
        TapeMachineSwitcher switcher;
        switcher.prepare (rate, 64);
        for (const int signalPath : { 0, 2 })                  // Repro; Input, which leaves the tape out
        for (const int machine : { 0, 1 })
            for (const int speed : { 0, 1, 2, 3 })
                for (const float lowpass : { 20000.0f, 16000.0f, 12000.0f, 8000.0f, 5000.0f, 3000.0f })
                    for (const bool wowAndFlutter : { false, true })
                {
                    const bool open = lowpass >= TapeMachineSwitcher::kLowpassOpenHz, input = signalPath == 2;
                    if (! open && speed != 1) continue;         // the lowpass at 15 IPS
                    // The Input path leaves the tape out, and with it the wow and flutter (its line
                    // is a fixed delay: the same samples with them at 0 as by default). The speed
                    // changes what it puts out a little but not when: its phase reads the same at
                    // every speed to within 0.1 degree, and the delay that suits it best is the
                    // latency at each (independent review). Its rows: at 15 IPS and at 3.75 IPS,
                    // the speed at which the tape paths are later, as the plugin has wow and flutter.
                    if (input && (! wowAndFlutter || (speed != 1 && speed != 3))) continue;
                    const Setting setup = [=] (TapeMachineSettings& d) {
                        d.setTapeMachine (machine); d.setTapeSpeed (speed); d.setCalibration (1); d.setLowpassHz (lowpass); d.setSignalPath (signalPath);
                    };
                    TapeMachineSettings settings;
                    setup (settings);
                    const int used = switcher.pathDelaySamples (settings);
                    double at = 0.0; int reported = 0;
                    const double worst = largestPhase (rate, setup, used, ! open, wowAndFlutter, at, reported);
                    char what[192], reading[160];
                    std::snprintf (what, sizeof (what), "the path's delay, %s%s deck, speed %d, %.0f Hz%s%s", input ? "Input path, " : "",
                                   machine == 0 ? "Swiss" : "American", speed, rate,
                                   open ? "" : (", lowpass at " + std::to_string (static_cast<int> (lowpass)) + " Hz").c_str(),
                                   wowAndFlutter ? ", wow and flutter at the defaults" : ", wow and flutter at 0");
                    std::snprintf (reading, sizeof (reading), "largest phase between the path and the delayed input from 100 Hz to 16 kHz%s (at %.0f Hz), degrees",
                                   open ? "" : ", tones the path lets through", at);
                    // The latency is the path's delay with the lowpass open, one sample short of
                    // it on the American deck's tape at 3.75 IPS; the lowpass adds its own. What
                    // lies beyond the latency is added to the 0.104 ms the latency counts before
                    // it is rounded to whole samples (worked out here on its own).
                    const bool slowAmerican = ! input && machine == 1 && speed == 3;
                    const double beyond = (slowAmerican ? TapeMachineSwitcher::kSlowAmericanSec : 0.0)
                                        + (open ? 0.0 : 1.0 / (static_cast<double> (settings.lowpassQ()) * kTwoPi * static_cast<double> (lowpass)));
                    const double counted = static_cast<double> (duskaudio::TapeCore::kPathDelaySec) * rate;
                    const int expected = reported + static_cast<int> (std::lround (counted + beyond * rate) - std::lround (counted));
                    hold (what, reported > 0 && used == expected && used >= reported,
                          "the delay used, " + std::to_string (used) + " samples, against the reported latency of " + std::to_string (reported)
                          + " (must be " + std::to_string (expected) + ")");
                    holdAtMost (what, reading, worst, open ? 120.0 : 130.0);
                    if (rate == 48000.0 && open)
                    {
                        const int more = slowAmerican ? 1 : 0;
                        hold (what, used == reported + more,
                              "at 48 kHz the delay used is " + std::to_string (used - reported) + " samples more than the latency (must be " + std::to_string (more) + ")");
                    }
                    // On the Input path too (its rows run with the plugin's wow and flutter, which
                    // that path leaves out: the same samples as at 0), save the one row the owner
                    // ruled on (2026-12-01): the Swiss deck with the lowpass at 16 kHz, where the
                    // filter's delay is more than that path needs (104 degrees, 93 without it).
                    const bool ruledRow = input && machine == 0 && lowpass == 16000.0f;
                    if (! open && rate == 48000.0 && (input || ! wowAndFlutter) && ! ruledRow)
                    {
                        // The filter's own delay is what closes it: without, some tone is nearer to a null.
                        TapeMachineSettings openOnes;
                        setup (openOnes);
                        openOnes.setLowpassHz (20000.0f);
                        double atOpen = 0.0;
                        const double without = largestPhase (rate, setup, switcher.pathDelaySamples (openOnes), true, false, atOpen, reported);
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
        byQ = byQ && std::abs (TapeMachineSwitcher::pathDelaySec (d) - openSec - 1.0 / (static_cast<double> (q) * kTwoPi * 8000.0)) < 1.0e-9;
    }
    TapeMachineSettings lowest;
    lowest.setLowpassHz (1.0f);
    hold ("the path's delay with the lowpass", openSec == 0.0 && byQ,
          "the open filter adds nothing to the latency, and at 8 kHz the filter adds 1 / (Q x 2 pi x 8000) seconds at a Q of 0.5, 0.707, 0.89 and 2.5");
    // The Sync path runs the tape as the Repro path does (its phase is the Repro path's, tone
    // for tone: tools repository, tm2_path_phase with SIGNAL_PATH 1); the Input path leaves it out.
    bool bySignalPath = true;
    for (const int signalPath : { 0, 1, 2 })
    {
        TapeMachineSettings slowAmerican;
        slowAmerican.setTapeMachine (1); slowAmerican.setTapeSpeed (3); slowAmerican.setSignalPath (signalPath);
        bySignalPath = bySignalPath && TapeMachineSwitcher::pathDelaySec (slowAmerican) == (signalPath == 2 ? 0.0 : TapeMachineSwitcher::kSlowAmericanSec);
    }
    hold ("the path's delay on the American deck at 3.75 IPS", bySignalPath,
          "the American deck at 3.75 IPS adds kSlowAmericanSec to the latency on the Repro and the Sync path, which run the tape, and nothing on the Input path");
    hold ("the path's delay with the lowpass", TapeMachineSwitcher::pathDelaySec (lowest) == TapeMachineSwitcher::kPathDelayMostSec,
          "with the lowpass at 1 Hz the delay is the most the line is sized for");
    // pathDelaySec itself, not only the samples taken from it (which are kept inside the
    // line however it reads): whatever the lowpass's frequency and Q are set to. (The Q's
    // setter clamps it to 0.5 to 2.5, all but a value that is not a number.)
    bool bounded = true;
    const float notANumber = std::numeric_limits<float>::quiet_NaN(), infinite = std::numeric_limits<float>::infinity();
    for (const float hz : { 8000.0f, 1.0f, 0.0f, -1.0f, 1.0e-30f, notANumber, infinite, -infinite })
        for (const float q : { 0.707f, 0.0f, -1.0f, 1.0e-30f, notANumber, infinite })
        {
            TapeMachineSettings d;
            d.setLowpassHz (hz); d.setLpQ (q);
            const double sec = TapeMachineSwitcher::pathDelaySec (d);
            bounded = bounded && sec >= 0.0 && sec <= TapeMachineSwitcher::kPathDelayMostSec;
        }
    hold ("the path's delay with the lowpass", bounded,
          "with the lowpass's frequency or Q at 0, negative, tiny, not a number or infinite, the delay beyond the latency is between 0 and kPathDelayMostSec");
}

void checkFactoryPresetPhase()
{
    // Reduced grid spanning 100 Hz to 16 kHz, including the worst bands from
    // the 30-tone scan (#427). Read both delays from the same steady render.
    constexpr double frequencies[] = { 100, 250, 630, 1200, 2300, 2780, 3312, 3945, 4700, 5599, 10000, 16000 };
    struct Limits { double fade, reported; };
    struct Rate
    {
        double hz;
        Limits open, oldTape, analogWarmth, sunbakedCassette;
    };
    // At 44.1 kHz Old Tape's fade uses the reported delay. Analog Warmth and
    // Sunbaked Cassette add lowpass and 3.75 IPS delay. Their known phase
    // differences get preset-specific ceilings, including in the host mix.
    constexpr Rate rates[] = {
        { 44100, { 118, 118 }, { 131, 131 }, { 128, 154 }, { 170, 175 } },
        { 48000, { 128, 128 }, { 114, 147 }, { 118, 167 }, { 158, 179.5 } },
        { 96000, { 128, 128 }, { 114, 146 }, { 151, 164 }, { 158, 179.5 } },
    };
    for (const Rate& rate : rates)
    {
        TapeMachineSwitcher switcher;
        switcher.prepare (rate.hz, kPhaseBlock);
        for (int i = 0; i < kNumTmPresets; ++i)
        {
            TapeMachineDSP path;
            tmApplyPreset (i, [&path] (uint32_t id, float value) { tmApplyDspParameter (path, id, value); });
            path.setWow (0.0f);
            path.setFlutter (0.0f);
            path.setNoiseAmount (0.0f);
            const std::string_view name = kTmPresets[i].name;
            Limits limits = rate.open;
            if (name == "Old Tape") limits = rate.oldTape;
            if (name == "Analog Warmth") limits = rate.analogWarmth;
            if (name == "Sunbaked Cassette") limits = rate.sunbakedCassette;
            const std::string what = std::string (name) + " preset phase at " + std::to_string (static_cast<int> (rate.hz)) + " Hz";
            const int fadeDelay = switcher.pathDelaySamples (path);
            const int reportedDelay = switcher.latencySamples();
            Limits largest { 0.0, 0.0 };
            for (double f : frequencies)
            {
                const TonePhase tone = measureTonePhase (path, rate.hz, f);
                if (! std::isfinite (tone.amplitude) || tone.amplitude < kPhaseAmplitude * 1.0e-6)
                {
                    largest = { 360.0, 360.0 };
                    break;
                }
                largest.fade = std::max (largest.fade, phaseErrorDegrees (tone, rate.hz, f, fadeDelay));
                largest.reported = std::max (largest.reported, phaseErrorDegrees (tone, rate.hz, f, reportedDelay));
            }
            holdAtMost (what, "largest phase error vs bypass fade delay, degrees", largest.fade, limits.fade);
            holdAtMost (what, "largest phase error vs reported latency, degrees", largest.reported, limits.reported);
        }
    }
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

// --- a landing (TapeMachineDSP::landOutput) ---------------------------------------------------
// On one path, Gain Link off, against the same path given the same levels without the
// landing. Output follows Input by 4 ms (three blocks of 64), where nothing else is said.
void checkLanding()
{
    const int block = 64;
    const std::size_t n = 64, at = kSwitchBlockAt, blocks = at + 150, ms = static_cast<std::size_t> (kRate / 1000.0);
    // Where the readings below count from: the block's start and the samples the path is
    // late by (the latency reported counts 5 more at 48 kHz, for the path's filters). The
    // output gain is near the end of the path, so what it does shows about 13 samples after
    // the block's start: "2 to 4 ms on" is 3.4 to 5.4 ms after a landing begins to show.
    const std::size_t kOutAfter = [] {
        TapeMachineDSP d;
        d.prepare (kRate, 64);
        return static_cast<std::size_t> (d.latencySamples() - std::lround (static_cast<double> (duskaudio::TapeCore::kPathDelaySec) * kRate));
    }();
    struct Pair { const char* name; float input, output; std::size_t gap; };
    const auto render = [&] (const Pair& p, bool landed) {
        TapeMachineDSP d;
        quietUnlinked (d);
        d.prepare (kRate, block);
        Render out (blocks * n);
        run (d, out, block, 0, blocks, [&] (std::size_t b) {
            if (b == at && p.input != -9.1f) d.setInputGainDb (p.input);
            if (b == at + p.gap) { d.setOutputGainDb (p.output); if (landed) d.landOutput(); }
        });
        return out;
    };
    // Nothing of Input to take back: Output alone, and Output the same way as Input.
    for (const Pair& p : { Pair { "Output alone", -9.1f, -10.9f, 3 }, Pair { "Output alone, up", -9.1f, 19.1f, 3 },
                           Pair { "Input up, then Output up", 10.9f, 19.1f, 3 }, Pair { "Input down by 4 dB, then Output down", -13.1f, -0.9f, 3 } })
    {
        const Render with = render (p, true), without = render (p, false);
        hold (std::string ("landing: ") + p.name, differing (with, without, 0, blocks * n) == 0,
              std::to_string (differing (with, without, 0, blocks * n)) + " samples differ from the path that did not land (must be 0)");
    }
    // Input up by 20 dB, then Output down: what the output has heard of Input's ramp by then
    // is taken back, 6.3 dB after three blocks (the ramp has been running for 192 samples and
    // the output is 70 behind it). The path that does not land is still 3.7 dB over it two to
    // four milliseconds on. With Output down by 30 dB no more than that is taken back: the
    // other 10 dB are Output's own move and stay on its ramp.
    for (const Pair& p : { Pair { "Input up by 20 dB, then Output down by 20", 10.9f, -10.9f, 3 }, Pair { "Input up by 20 dB, then Output down by 30", 10.9f, -20.9f, 3 } })
    {
        const Render with = render (p, true), without = render (p, false);
        const std::size_t z = (at + p.gap) * n + kOutAfter;
        const std::string what = std::string ("landing: ") + p.name;
        const double under = rmsDb (without, z + 2 * ms, z + 4 * ms) - rmsDb (with, z + 2 * ms, z + 4 * ms);
        holdAtLeast (what, "level 2 to 4 ms on, the path that did not land over the one that did, dB", under, 3.2);
        holdAtMost (what, "level 2 to 4 ms on, the path that did not land over the one that did, dB", under, 3.6);
        holdAtMost (what, "level 60 to 80 ms on, distance from the path that did not land, dB",
                    std::abs (rmsDb (with, z + 60 * ms, z + 80 * ms) - rmsDb (without, z + 60 * ms, z + 80 * ms)), 0.01);
    }
    // The landing's shape. A landing changes the output gain and nothing else, so the path
    // that landed is the path that did not, times a gain: read sample by sample where the
    // wave is not near zero. That gain goes down by most of what is taken back and no
    // further (in the time the landing takes, the path that did not land has come down a
    // little on its own ramp; a landing that overshot would go lower first), and at 12 dB
    // per millisecond, a quarter of a dB from one sample to the next, however much there is
    // to take back: three and six blocks after Input, 6.3 and 12.4 dB.
    for (const std::size_t gap : { std::size_t { 3 }, std::size_t { 6 } })
    {
        const Pair p { "", 10.9f, -10.9f, gap };
        const Render with = render (p, true), without = render (p, false);
        const std::size_t from = (at + gap) * n, to = from + 6 * ms;
        float floorOfWave = 0.0f;
        for (std::size_t i = from; i < to; ++i) floorOfWave = std::max (floorOfWave, std::abs (without.left[i]));
        floorOfWave *= 0.25f;
        double deepest = 0.0, steepest = 0.0, last = 0.0;
        bool lastUsable = false;
        for (std::size_t i = from; i < to; ++i)
        {
            const bool usable = std::abs (without.left[i]) > floorOfWave;
            const double gainDb = usable ? toDb (std::abs (static_cast<double> (with.left[i]) / without.left[i])) : 0.0;
            if (usable) deepest = std::min (deepest, gainDb);
            if (usable && lastUsable) steepest = std::max (steepest, std::abs (gainDb - last));
            last = gainDb; lastUsable = usable;
        }
        const std::string what = "landing: Input up by 20 dB, then Output down by 20, " + std::to_string (gap) + " blocks apart";
        const double takenBack = gap == 3 ? 6.3 : 12.4;
        holdAtMost (what, "the gain of the landing at its lowest, as a part of what is taken back", deepest / takenBack, -0.8);
        holdAtLeast (what, "the gain of the landing at its lowest, as a part of what is taken back", deepest / takenBack, -0.97);
        holdAtMost (what, "largest change of that gain from one sample to the next, dB", steepest, 0.3);
        holdAtLeast (what, "largest change of that gain from one sample to the next, dB", steepest, 0.2);
    }
    // What is taken back is what the output has heard of Input since Output was last asked
    // to move, as far back as the last level Input stood at for 0.1 s. Input up by 10 dB,
    // then up by another 10 and Output down by 20 three blocks later. With the first move
    // 40 ms before the second it is part of the same run: the first 10 dB and 3.2 of the
    // second are taken back (13.2 dB, the path was that loud). With the first 0.2 s before,
    // the level it brought stood, and is a setting: the 3.2 dB of the second are taken back,
    // and the other 10 are left to the output gain's ramp, as a single path's are.
    // And through a reset(): Input up by 20 dB, reset() a block later, Output two blocks
    // after that. reset() empties the path and leaves the gains on their ramps, so the path
    // is as loud as without it, and as much is taken back (6.3 dB).
    {
        struct Gap { const char* name; std::size_t first; bool resetToo; double least, most; };
        for (const Gap& g : { Gap { "landing: Input up by 10 dB twice, 40 ms apart, then Output down by 20", 30, false, 6.7, 7.5 },
                              Gap { "landing: Input up by 10 dB twice, 0.2 s apart, then Output down by 20", 150, false, 1.5, 1.9 },
                              Gap { "landing: Input up by 20 dB, reset() a block later, then Output down", 0, true, 3.2, 3.6 } })
        {
            const auto twoMoves = [&] (bool landed) {
                TapeMachineDSP d;
                quietUnlinked (d);
                d.prepare (kRate, block);
                Render out (blocks * n);
                run (d, out, block, 0, blocks, [&] (std::size_t b) {
                    if (! g.resetToo && b == at - g.first) d.setInputGainDb (0.9f);
                    if (b == at) d.setInputGainDb (10.9f);
                    if (g.resetToo && b == at + 1) d.reset();
                    if (b == at + 3) { d.setOutputGainDb (-10.9f); if (landed) d.landOutput(); }
                });
                return out;
            };
            const std::size_t z = (at + 3) * n + kOutAfter;
            const Render with = twoMoves (true), without = twoMoves (false);
            const double under = rmsDb (without, z + 2 * ms, z + 4 * ms) - rmsDb (with, z + 2 * ms, z + 4 * ms);
            holdAtLeast (g.name, "level 2 to 4 ms on, the path that did not land over the one that did, dB", under, g.least);
            holdAtMost (g.name, "level 2 to 4 ms on, the path that did not land over the one that did, dB", under, g.most);
        }
    }
    // The first block after prepare() is no move of Output: Output is where it was asked to be,
    // and an Input move in that block is one Output has yet to answer for, as anywhere else.
    // Input up by 20 dB in the first block, Output down by 20 three blocks later: as much is
    // taken back as anywhere else (6.3 dB, held as for reset() above). (Found by the automated
    // review: with Output at anything but 0, the first block read Output as moved, and the rise
    // as answered for, and nothing was taken back.)
    {
        const auto fromPrepare = [&] (bool landed) {
            TapeMachineDSP d;
            quietUnlinked (d);
            d.prepare (kRate, block);
            Render out (blocks * n);
            run (d, out, block, 0, blocks, [&] (std::size_t b) {
                if (b == 0) d.setInputGainDb (10.9f);
                if (b == 3) { d.setOutputGainDb (-10.9f); if (landed) d.landOutput(); }
            });
            return out;
        };
        const std::size_t z = 3 * n + kOutAfter;
        const Render with = fromPrepare (true), without = fromPrepare (false);
        const double under = rmsDb (without, z + 2 * ms, z + 4 * ms) - rmsDb (with, z + 2 * ms, z + 4 * ms);
        const char* what = "landing: Input up by 20 dB in the first block after prepare(), Output down by 20 three blocks later";
        holdAtLeast (what, "level 2 to 4 ms on, the path that did not land over the one that did, dB", under, 3.2);
        holdAtMost (what, "level 2 to 4 ms on, the path that did not land over the one that did, dB", under, 3.6);
    }
    // Output's move is set against the whole of the Input that is asked for then, what is
    // still on its way to the output included. Input up by 20 dB, Output down by 20 two
    // blocks later (on its own ramp), and, all settled, Output down by another 10: that
    // one has nothing of Input to take back. (Counted from what the output had HEARD when
    // Output first moved, the 16.7 dB it heard later would be taken back here.)
    // And a landing in every block, more than the switcher gives a path (it lands one only where
    // Output or the link is asked), takes back and never adds.
    // With Output still, or moved in the same block as Input, there is nothing to take, and
    // the path is the path that never landed, to the bit: Input down by 4.4 dB and a block
    // of 16 later up by 21.7; Input and Output both up by 12 dB in one block; Input up by
    // 20 dB with the link on, and the link off two blocks later.
    {
        struct Case { const char* name; int block; std::function<void (TapeMachineDSP&, std::size_t)> events; bool linked; };
        const std::size_t first = 3000;
        const std::vector<Case> cases {
            { "Input down, then up, Output still", 16,
              [=] (TapeMachineDSP& d, std::size_t b) { if (b == first) d.setInputGainDb (-13.5f); if (b == first + 1) d.setInputGainDb (8.2f); }, false },
            { "Input and Output up in one block", 64,
              [=] (TapeMachineDSP& d, std::size_t b) { if (b == first / 4) { d.setInputGainDb (2.9f); d.setOutputGainDb (21.1f); } }, false },
            { "Input up with the link on, then the link off", 64,
              [=] (TapeMachineDSP& d, std::size_t b) { if (b == first / 4) d.setInputGainDb (10.9f); if (b == first / 4 + 2) d.setAutoComp (false); }, true },
            // A rise of Input that Output has answered for and the output has yet to hear,
            // and Input then asked lower: the rest of the rise is not there to take back.
            // (Found in review: it was, and the landing added 3 to 6 dB in the first three.)
            { "Input up by 10 dB, Output down by 1 a block later, Input down by 4 two blocks after that", 16,
              [=] (TapeMachineDSP& d, std::size_t b) { if (b == first) d.setInputGainDb (0.9f); if (b == first + 1) d.setOutputGainDb (8.1f); if (b == first + 3) d.setInputGainDb (-3.1f); }, false },
            { "Input up by 10 dB with the link on, the link off a block later, Input down by 4 two blocks after that", 16,
              [=] (TapeMachineDSP& d, std::size_t b) { if (b == first) d.setInputGainDb (0.9f); if (b == first + 1) d.setAutoComp (false); if (b == first + 3) d.setInputGainDb (-3.1f); }, true },
            { "Input up by 20 dB and Output down by 20 in one block, Input down by half a dB a block later", 64,
              [=] (TapeMachineDSP& d, std::size_t b) { if (b == first / 4) { d.setInputGainDb (10.9f); d.setOutputGainDb (-10.9f); } if (b == first / 4 + 1) d.setInputGainDb (10.4f); }, false },
            { "Input up by 20 dB, Output down by 20 a block later, Input down by 4 a block after that", 64,
              [=] (TapeMachineDSP& d, std::size_t b) { if (b == first / 4) d.setInputGainDb (10.9f); if (b == first / 4 + 1) d.setOutputGainDb (-10.9f); if (b == first / 4 + 2) d.setInputGainDb (6.9f); }, false },
        };
        for (const Case& c : cases)
        {
            const std::size_t size = static_cast<std::size_t> (c.block), count = 62400 / size;
            const auto everyBlock = [&] (bool landed) {
                TapeMachineDSP d;
                quietUnlinked (d); d.setAutoComp (c.linked);
                d.prepare (kRate, c.block);
                Render out (count * size);
                run (d, out, c.block, 0, count, [&] (std::size_t b) { c.events (d, b); if (landed) d.landOutput(); });
                return out;
            };
            const Render with = everyBlock (true), without = everyBlock (false);
            hold (std::string ("landing in every block: ") + c.name, differing (with, without, 0, count * size) == 0,
                  std::to_string (differing (with, without, 0, count * size)) + " samples differ from the path that never landed (must be 0)");
            hold (std::string ("landing in every block: ") + c.name, peakDb (without, 0, count * size) > -60.0, "the render is not silent");
        }
    }
    // Landed where Output is asked, as the switcher lands a path, with nothing to take: what
    // the output hears of Input is inside what Output answered for, and the path is the path
    // that never landed, to the bit. (Drops of Input are 5.9 dB a block at most: no clean
    // start.)
    // - Input moved on past the ramp Output answered for and back, twice. Found in review:
    //   the stretch's near end had followed what the output heard past that ramp, and the
    //   landings took 0.78 and 0.91 dB.
    // - Output asked while Input's ramp still had some of its way in front of the output
    //   gain, then Input and Output two blocks later. Found in review: what was in front of
    //   the output gain had been left out of what Output answered for, and the landing took
    //   1.24 dB.
    // - Input down; Output asked with Input up past where it had been, while the output still
    //   hears Input under there; Input down again, and Output again. What Output answers for
    //   starts at what the output hears when it is asked, not where the stretch before it
    //   ended.
    // - Input dragged down, then up; Output asked while the bottom of Input's way down is
    //   still in front of the output gain; Input down a block later, and Output again while
    //   the output hears that bottom. Read as where Input's ramp was when Output was asked,
    //   not as what the output hears, the bottom would be taken back (0.61 dB).
    // - Input to a level, from below and from above; after it has stood there, Input on up, and
    //   two or six blocks later back to that level, with Output. Input has not moved since it
    //   stood. Found in review: counted from what the output heard of that level, which the
    //   ramp stops short of on the side it came from (by 8e-5 dB at -5 dB), the return read
    //   as a move of that much, and from below a landing took Input's way out back (0.96 and
    //   3.45 dB), from above nothing.
    {
        struct Event { std::size_t block; char what; float db; };
        struct Case { const char* name; int block; float input, output; std::vector<Event> events; };
        const std::vector<Case> cases {
            { "Input on past Output's ramp and back, Output asked with it", 64, 5.4f, -3.1f,
              { { 2, 'i', 1.33f }, { 2, 'o', 9.4f }, { 4, 'o', -4.1f }, { 5, 'i', -2.6f }, { 7, 'i', 6.6f }, { 8, 'i', 3.5f },
                { 9, 'o', -6.9f }, { 10, 'i', -1.28f } } },
            { "Input up past Output's ramp and down in steps, Output asked after", 64, -12.0f, 12.0f,
              { { 2, 'i', -2.0f }, { 2, 'o', 2.0f }, { 3, 'i', 12.0f }, { 4, 'i', 6.1f }, { 5, 'i', 0.2f }, { 6, 'i', -5.7f },
                { 7, 'i', -11.6f }, { 9, 'o', 12.0f } } },
            { "Output asked with Input's ramp in front of the output gain, then both again", 16, -3.0f, 3.0f,
              { { 0, 'i', 12.0f }, { 5, 'i', 6.1f }, { 6, 'i', 0.2f }, { 7, 'i', -4.0f }, { 7, 'o', 7.0f }, { 9, 'i', 2.0f },
                { 9, 'o', -2.0f } } },
            { "Input down, Output asked with Input up past where it was, Input down, Output again", 64, -9.1f, 9.1f,
              { { 0, 'i', -15.0f }, { 6, 'i', -3.1f }, { 6, 'o', 3.1f }, { 8, 'i', -9.0f }, { 10, 'o', 9.1f } } },
            { "Output asked with the bottom of Input's way down in front of the output gain, Input down, Output again", 16, 10.9f, -10.9f,
              { { 0, 'i', 5.0f }, { 1, 'i', -0.9f }, { 2, 'i', -6.8f }, { 3, 'i', -12.7f }, { 6, 'i', 12.0f }, { 9, 'o', -5.0f },
                { 10, 'i', 6.1f }, { 11, 'o', 3.0f } } },
            { "Input up to a level, on up after it has stood, back to it with Output two blocks later", 64, -6.3f, -1.0f,
              { { 0, 'i', -5.0f }, { 160, 'i', 0.8f }, { 162, 'i', -5.0f }, { 162, 'o', -4.4f } } },
            { "Input up to a level, on up after it has stood, back to it with Output six blocks later", 64, -6.3f, -1.0f,
              { { 0, 'i', -5.0f }, { 160, 'i', 0.8f }, { 166, 'i', -5.0f }, { 166, 'o', -4.4f } } },
            { "Input down to a level, on up after it has stood, back to it with Output two blocks later", 64, -3.7f, -1.0f,
              { { 0, 'i', -5.0f }, { 160, 'i', 0.8f }, { 162, 'i', -5.0f }, { 162, 'o', -4.4f } } },
        };
        for (const Case& c : cases)
        {
            const std::size_t size = static_cast<std::size_t> (c.block), first = 9600 / size, count = first + 24000 / size;
            const auto asked = [&] (bool landed) {
                TapeMachineDSP d;
                swissDeck (d); d.setAutoComp (false); d.setInputGainDb (c.input); d.setOutputGainDb (c.output);
                d.prepare (kRate, c.block);
                Render out (count * size);
                run (d, out, c.block, 0, count, [&] (std::size_t b) {
                    bool outputAsked = false;
                    for (const Event& e : c.events)
                        if (b == first + e.block)
                        {
                            if (e.what == 'i') d.setInputGainDb (e.db);
                            else { d.setOutputGainDb (e.db); outputAsked = true; }
                        }
                    if (landed && outputAsked) d.landOutput();
                });
                return out;
            };
            const Render with = asked (true), without = asked (false);
            hold (std::string ("landing where Output is asked: ") + c.name, differing (with, without, 0, count * size) == 0,
                  std::to_string (differing (with, without, 0, count * size)) + " samples differ from the path that never landed (must be 0)");
            hold (std::string ("landing where Output is asked: ") + c.name, peakDb (without, 0, count * size) > -60.0, "the render is not silent");
        }
    }
    // The side a landing takes from is the sign of Input's move as asked, not its size: Input
    // back a float step off the level its run started at has moved, and a landing takes all the
    // output hears of Input's way out on that side, as for any move that way; a float step the
    // other way, nothing (owner's ruling of 2026-12-01: the full take stays, and so does this
    // edge). Input to -5 dB, on up to +0.8 after it has stood, back two blocks later with Output.
    {
        const int size = 64;
        const std::size_t n = size, first = 9600 / n, count = first + 24000 / n, backAt = first + 162;
        const auto backTo = [&] (float back, bool landed) {
            TapeMachineDSP d;
            swissDeck (d); d.setAutoComp (false); d.setInputGainDb (-6.3f); d.setOutputGainDb (-1.0f);
            d.prepare (kRate, size);
            Render out (count * n);
            run (d, out, size, 0, count, [&] (std::size_t b) {
                if (b == first) d.setInputGainDb (-5.0f);
                if (b == first + 160) d.setInputGainDb (0.8f);
                if (b == backAt) { d.setInputGainDb (back); d.setOutputGainDb (-4.4f); if (landed) d.landOutput(); }
            });
            return out;
        };
        const float above = std::nextafter (-5.0f, 0.0f), below = std::nextafter (-5.0f, -10.0f);
        const Render aboveWith = backTo (above, true), aboveWithout = backTo (above, false);
        const Render belowWith = backTo (below, true), belowWithout = backTo (below, false);
        const std::size_t z = backAt * n;
        const char* what = "landing: Input back a float step off the level its run started at, with Output";
        holdAtLeast (what, "a float step above: the path that did not land over the one that did, 0 to 2 ms on, dB (it takes the way out)",
                     rmsDb (aboveWithout, z, z + 2 * ms) - rmsDb (aboveWith, z, z + 2 * ms), 0.25);
        hold (what, differing (belowWith, belowWithout, 0, count * n) == 0,
              std::to_string (differing (belowWith, belowWithout, 0, count * n)) + " samples differ a float step below from the path that never landed (must be 0)");
    }
    // Of what the output hears of Input past the ramp Output answered for, a landing takes all
    // and no more: half Input's move, half the landing. Input dragged down in four blocks of
    // 16, and five blocks later up by 24.7 dB with Output; a block later Input down by 5.9
    // dB, or by half that; and Output up by 10 six blocks on, where the ramp Output answered
    // for is still under what the output heard when Output was asked, and the output hears
    // Input's move down under that ramp. The landing's gain, read sample by sample against
    // the path that never landed, is twice as deep for the whole move as for half of it.
    // (With that ramp read a sample late or early, the whole move's landing was 2.10 and
    // 1.92 times the half's.)
    {
        const int size = 16;
        const std::size_t n = static_cast<std::size_t> (size), first = 9600 / n, count = first + 24000 / n, landsAt = first + 15;
        const auto halfOrWhole = [&] (float down, bool landed) {
            TapeMachineDSP d;
            hotUnlinked (d);
            d.prepare (kRate, size);
            Render out (count * n);
            run (d, out, size, 0, count, [&] (std::size_t b) {
                const float dragged[4] = { 5.0f, -0.9f, -6.8f, -12.7f };
                if (b >= first && b < first + 4) d.setInputGainDb (dragged[b - first]);
                if (b == first + 8) { d.setInputGainDb (12.0f); d.setOutputGainDb (-5.0f); if (landed) d.landOutput(); }
                if (b == first + 9) d.setInputGainDb (12.0f - down);
                if (b == landsAt) { d.setOutputGainDb (5.0f); if (landed) d.landOutput(); }
            });
            return out;
        };
        const Render wholeWith = halfOrWhole (5.9f, true), wholeWithout = halfOrWhole (5.9f, false);
        const Render halfWith = halfOrWhole (2.95f, true), halfWithout = halfOrWhole (2.95f, false);
        const std::size_t from = landsAt * n + kOutAfter + ms, to = from + 2 * ms;
        float floorOfWave = 0.0f;
        for (std::size_t i = from; i < to; ++i) floorOfWave = std::max ({ floorOfWave, std::abs (wholeWithout.left[i]), std::abs (halfWithout.left[i]) });
        floorOfWave *= 0.25f;
        double furthest = 0.0, halfDeepest = 0.0;
        for (std::size_t i = from; i < to; ++i)
        {
            if (std::abs (wholeWithout.left[i]) <= floorOfWave || std::abs (halfWithout.left[i]) <= floorOfWave) continue;
            const double whole = toDb (std::abs (static_cast<double> (wholeWith.left[i]) / wholeWithout.left[i]));
            const double half = toDb (std::abs (static_cast<double> (halfWith.left[i]) / halfWithout.left[i]));
            halfDeepest = std::max (halfDeepest, half);
            furthest = std::max (furthest, half > 0.0 ? std::abs (whole / half - 2.0) : 2.0);
        }
        const char* what = "landing: Input up past the ramp Output answered for, down by 5.9 dB or by half that, then Output";
        holdAtLeast (what, "the gain of the half move's landing at its largest, 1 to 3 ms on, dB (it lands)", halfDeepest, 0.1);
        holdAtMost (what, "largest distance of the whole move's landing over the half's from 2, 1 to 3 ms on", furthest, 0.005);
    }
    {
        const auto settled = [&] (bool landed) {
            TapeMachineDSP d;
            quietUnlinked (d);
            d.prepare (kRate, block);
            Render out (blocks * n);
            run (d, out, block, 0, blocks, [&] (std::size_t b) {
                if (b == at - 200) d.setInputGainDb (10.9f);
                if (b == at - 198) d.setOutputGainDb (-10.9f);
                if (b == at) { d.setOutputGainDb (-20.9f); if (landed) d.landOutput(); }
            });
            return out;
        };
        const Render with = settled (true), without = settled (false);
        hold ("landing: a pair two blocks apart, settled, then Output down again", differing (with, without, 0, blocks * n) == 0,
              std::to_string (differing (with, without, 0, blocks * n)) + " samples differ from the path that did not land (must be 0)");
    }
    // A landing that has nothing to take changes nothing, also while the output gain is on
    // a ramp of its own. Output down by 5 dB, Input up a block later and up again a block
    // after that; then landOutput() in each of three blocks (a kept path waiting for its
    // Output), and Output down by 20 with a landing. The three change nothing: the same
    // path without them is the same to the bit, and the last landing is all there.
    {
        const auto waiting = [&] (bool everyBlock) {
            TapeMachineDSP d;
            quietUnlinked (d);
            d.prepare (kRate, block);
            Render out (blocks * n);
            run (d, out, block, 0, blocks, [&] (std::size_t b) {
                if (b == at) d.setOutputGainDb (4.1f);
                if (b == at + 1) d.setInputGainDb (0.9f);
                if (b == at + 2) d.setInputGainDb (10.9f);
                if (everyBlock && b >= at + 3 && b < at + 6) d.landOutput();
                if (b == at + 6) { d.setOutputGainDb (-15.9f); d.landOutput(); }
            });
            return out;
        };
        const Render with = waiting (true), without = waiting (false);
        hold ("landing: three landings with nothing to take, then one", differing (with, without, 0, blocks * n) == 0,
              std::to_string (differing (with, without, 0, blocks * n)) + " samples differ from the path that landed once (must be 0)");
    }
    // Input moved twice before Output follows, the first move 40 ms before the second (one
    // run). Up by 20 dB, then down by 5 (a drop of more than 6 dB would be the path's own
    // clean start), and Output down by 15 three blocks later: the output has heard 18.4 dB
    // beyond the Input that Output answers for (all of the first move, less 1.6 of the way
    // back), and that is what there is to take back, not the 15 dB Input ends up moved by:
    // landed there, the two ramps that are left cancel.
    // The other way round there is nothing to take: up by 6 dB, then down by 9 (3 dB under
    // where it began; in two blocks, as a drop of more than 6 dB in one is the path's own
    // clean start), and Output up by 8. What the output has heard is still above the Input
    // that Output answers for, and Input has been moved below it.
    // With the first move 0.2 s before the second, the level it brought has stood, and the
    // second move starts a new run from there. Down by 5 and Output down by 15: nothing of
    // Input's way down is to be taken back (the path is too loud, not too quiet), and the
    // path is the path that did not land, to the bit. Down by 9 and Output up by 8: that
    // pair lands what the output has heard of the 9 dB down, as far as the sum asked for.
    {
        // The second move in two equal steps, a block apart.
        const auto twice = [&] (std::size_t gap, float first, float second, float output, bool landed) {
            TapeMachineDSP d;
            quietUnlinked (d);
            d.prepare (kRate, block);
            Render out (blocks * n);
            run (d, out, block, 0, blocks, [&] (std::size_t b) {
                if (b == at - gap) d.setInputGainDb (first);
                if (b == at - 1) d.setInputGainDb (0.5f * (first + second));
                if (b == at) d.setInputGainDb (second);
                if (b == at + 3) { d.setOutputGainDb (output); if (landed) d.landOutput(); }
            });
            return out;
        };
        const std::size_t z = (at + 3) * n + kOutAfter;
        {
            const Render with = twice (30, 10.9f, 5.9f, -5.9f, true), without = twice (30, 10.9f, 5.9f, -5.9f, false);
            const double under = rmsDb (without, z + 2 * ms, z + 4 * ms) - rmsDb (with, z + 2 * ms, z + 4 * ms);
            holdAtLeast ("landing: Input up by 20 dB, 40 ms later down by 5, then Output down by 15", "level 2 to 4 ms on, the path that did not land over the one that did, dB", under, 9.4);
            holdAtMost ("landing: Input up by 20 dB, 40 ms later down by 5, then Output down by 15", "level 2 to 4 ms on, the path that did not land over the one that did, dB", under, 10.3);
            const Render otherWith = twice (30, -3.1f, -12.1f, 17.1f, true), otherWithout = twice (30, -3.1f, -12.1f, 17.1f, false);
            hold ("landing: Input up by 6 dB, 40 ms later down by 9, then Output up by 8", differing (otherWith, otherWithout, 0, blocks * n) == 0,
                  std::to_string (differing (otherWith, otherWithout, 0, blocks * n)) + " samples differ from the path that did not land (must be 0)");
        }
        {
            const Render with = twice (150, 10.9f, 5.9f, -5.9f, true), without = twice (150, 10.9f, 5.9f, -5.9f, false);
            hold ("landing: Input up by 20 dB, 0.2 s later down by 5, then Output down by 15", differing (with, without, 0, blocks * n) == 0,
                  std::to_string (differing (with, without, 0, blocks * n)) + " samples differ from the path that did not land (must be 0)");
            const Render otherWith = twice (150, -3.1f, -12.1f, 17.1f, true), otherWithout = twice (150, -3.1f, -12.1f, 17.1f, false);
            const double over = rmsDb (otherWith, z + 2 * ms, z + 4 * ms) - rmsDb (otherWithout, z + 2 * ms, z + 4 * ms);
            holdAtLeast ("landing: Input up by 6 dB, 0.2 s later down by 9, then Output up by 8", "level 2 to 4 ms on, the path that landed over the one that did not, dB", over, 1.1);
            holdAtMost ("landing: Input up by 6 dB, 0.2 s later down by 9, then Output up by 8", "level 2 to 4 ms on, the path that landed over the one that did not, dB", over, 1.5);
        }
    }
    // Input moved away from the level Output was last set against, left there, and moved
    // back. A pair (Input up by 20 dB, Output down by 2.9) in one block; Input dragged back
    // down in ten steps of 2 dB, a block apart; 0.5 s later Input up by 20 again, and
    // Output down by 20 three blocks after that. The landing is the one a path prepared on
    // the levels Input had come to rest at makes. (Found in review: counted from the Input
    // of the pair, Input read as not moved at all, and nothing was taken back.)
    // And the same history with Input moved back only part of the way, to +5.9, together
    // with Output down by 5.1 in one block: the output has heard nothing of that move yet,
    // and there is nothing to take back. (Counted from the Input of the pair, the 20 dB of
    // the drag read as heard Input to take back, and the landing put 10 dB back at once.)
    {
        const auto history = [&] (TapeMachineDSP& d, std::size_t b) {
            if (b == at - 700) { d.setInputGainDb (10.9f); d.setOutputGainDb (6.2f); }
            if (b >= at - 500 && b < at - 490) d.setInputGainDb (8.9f - 2.0f * static_cast<float> (b - (at - 500)));
        };
        const auto back = [&] (bool withHistory, bool landed) {
            TapeMachineDSP d;
            quietUnlinked (d);
            if (! withHistory) d.setOutputGainDb (6.2f);
            d.prepare (kRate, block);
            Render out (blocks * n);
            run (d, out, block, 0, blocks, [&] (std::size_t b) {
                if (withHistory) history (d, b);
                if (b == at) d.setInputGainDb (10.9f);
                if (b == at + 3) { d.setOutputGainDb (-13.8f); if (landed) d.landOutput(); }
            });
            return out;
        };
        const std::size_t z = (at + 3) * n + kOutAfter;
        const auto landingOf = [&] (bool withHistory) {
            const Render with = back (withHistory, true), without = back (withHistory, false);
            return rmsDb (without, z + 2 * ms, z + 4 * ms) - rmsDb (with, z + 2 * ms, z + 4 * ms);
        };
        const double withHistory = landingOf (true), fresh = landingOf (false);
        const char* what = "landing: a pair, Input dragged back down and left, then Input up by 20 and Output down by 20";
        holdAtLeast (what, "level 2 to 4 ms on, the path that did not land over the one that did, dB (it lands)", withHistory, 3.0);
        holdAtMost (what, "the same, distance from a path prepared on the levels Input came to rest at, dB", std::abs (withHistory - fresh), 0.05);

        const auto partWay = [&] (bool landed) {
            TapeMachineDSP d;
            quietUnlinked (d);
            d.prepare (kRate, block);
            Render out (blocks * n);
            run (d, out, block, 0, blocks, [&] (std::size_t b) {
                history (d, b);
                if (b == at) { d.setInputGainDb (5.9f); d.setOutputGainDb (1.1f); if (landed) d.landOutput(); }
            });
            return out;
        };
        const Render with = partWay (true), without = partWay (false);
        hold ("landing: a pair, Input dragged back down and left, then Input up by 15 and Output down by 5.1 in one block", differing (with, without, 0, blocks * n) == 0,
              std::to_string (differing (with, without, 0, blocks * n)) + " samples differ from the path that did not land (must be 0)");
    }
    // A landing in every block, with something to take: Output down by 40 dB, and Input up
    // by 20 a block later. For some blocks the sum is over what is asked for (Output has
    // further to go than Input), and the landings take what the output has heard of Input,
    // never past the sum that is asked for: the path is at most 3.7 dB under the one that
    // never landed, and on its level again 60 ms on.
    {
        const auto ahead = [&] (bool landed) {
            TapeMachineDSP d;
            quietUnlinked (d);
            d.prepare (kRate, block);
            Render out (blocks * n);
            run (d, out, block, 0, blocks, [&] (std::size_t b) {
                if (b == at) d.setOutputGainDb (-30.9f);
                if (b == at + 1) d.setInputGainDb (10.9f);
                if (landed && b > at && b <= at + 40) d.landOutput();
            });
            return out;
        };
        const Render with = ahead (true), without = ahead (false);
        const std::size_t z = at * n + kOutAfter;
        double lowest = 0.0;
        for (std::size_t m = 0; m + 2 <= 60; ++m)
            lowest = std::min (lowest, rmsDb (with, z + m * ms, z + (m + 2) * ms) - rmsDb (without, z + m * ms, z + (m + 2) * ms));
        holdAtLeast ("landing in every block: Output down by 40 dB, then Input up by 20", "lowest 2 ms of the 60 from Output under the path's that never landed, dB", lowest, -4.2);
        holdAtMost ("landing in every block: Output down by 40 dB, then Input up by 20", "lowest 2 ms of the 60 from Output under the path's that never landed, dB", lowest, -3.3);
        holdAtMost ("landing in every block: Output down by 40 dB, then Input up by 20", "level 60 to 80 ms on, distance from the path that never landed, dB",
                    std::abs (rmsDb (with, z + 60 * ms, z + 80 * ms) - rmsDb (without, z + 60 * ms, z + 80 * ms)), 0.05);
    }
    // What Output answered for is counted from what the output was hearing when Output was
    // last asked to move. Input up by 10 dB and Output down by 10, both settled; then Input
    // down by 4, and Output up by 4 three blocks later: the output has heard 1.3 dB of
    // Input's way down, below where it stood when Output last moved, and the landing takes
    // that back (up). And after a clean start it is counted from there: from the hot setting
    // Input down by 20 dB (the path's own clean start), then up by 10, and Output down by 10
    // three blocks later: 3.2 dB of that rise have been heard, and are taken back. So too
    // with the rise three blocks after the clean start, before the level it brought has
    // stood: the same 3.2 dB. (Had the clean start kept what Output answered for before it,
    // or the ramp of Input it answered for, nothing would be taken back here.)
    {
        struct Later { const char* name; bool fromHot; std::size_t dropBefore; double least, most; };
        const auto later = [&] (const Later& l, bool landed) {
            TapeMachineDSP d;
            if (l.fromHot) hotUnlinked (d); else quietUnlinked (d);
            d.prepare (kRate, block);
            Render out (blocks * n);
            run (d, out, block, 0, blocks, [&] (std::size_t b) {
                if (l.fromHot)
                {
                    if (b == at - l.dropBefore) d.setInputGainDb (-9.1f);
                    if (b == at) d.setInputGainDb (0.9f);
                    if (b == at + 3) { d.setOutputGainDb (-20.9f); if (landed) d.landOutput(); }
                }
                else
                {
                    if (b == at - 200) d.setInputGainDb (0.9f);
                    if (b == at - 100) d.setOutputGainDb (-0.9f);
                    if (b == at) d.setInputGainDb (-3.1f);
                    if (b == at + 3) { d.setOutputGainDb (3.1f); if (landed) d.landOutput(); }
                }
            });
            return out;
        };
        const std::size_t z = (at + 3) * n + kOutAfter;
        for (const Later& l : { Later { "landing: Input up and Output down, settled, then Input down by 4, then Output up by 4", false, 0, 0.5, 0.9 },
                                Later { "landing: Input down by 20 dB (a clean start), then up by 10, then Output down by 10", true, 200, -1.9, -1.5 },
                                Later { "landing: Input down by 20 dB (a clean start), three blocks later up by 10, then Output down by 10", true, 3, -1.9, -1.5 } })
        {
            const Render with = later (l, true), without = later (l, false);
            const double over = rmsDb (with, z + 2 * ms, z + 4 * ms) - rmsDb (without, z + 2 * ms, z + 4 * ms);
            holdAtLeast (l.name, "level 2 to 4 ms on, the path that landed over the one that did not, dB", over, l.least);
            holdAtMost (l.name, "level 2 to 4 ms on, the path that landed over the one that did not, dB", over, l.most);
        }
    }
    // What Output has answered for is over once it has been heard. A pair set in one block
    // (Input up by 20 dB, Output down by 20) and settled for half a second, or heard in full
    // but not yet standing for 0.1 s (60 ms on); then Input down by 5.9 and Output up by 5.9
    // six blocks later, or Input up by 5 from a pair that went the other way: the landing is
    // the one a path prepared on those levels makes, though Input is moving back over ground
    // the first pair's ramps went over. (Found in review: kept for good, that ground was never
    // landed on again. After 0.1 s the new run that starts from a level that has stood has
    // it covered too; at 60 ms only the stretch's following what is heard does.)
    {
        struct History { const char* name; float input, output, thenInput, thenOutput; };
        struct Gap { const char* name; std::size_t blocks; };
        for (const Gap& gap : { Gap { "", 400 }, Gap { " 60 ms later", 45 } })
        for (const History& h : { History { "Input up by 20 dB and Output down by 20 in one block, settled, then Input down by 5.9 and Output up by 5.9", 10.9f, -10.9f, 5.0f, -5.0f },
                                  History { "Input down by 5 dB and Output up by 5 in one block, settled, then Input up by 5 and Output down by 5", -14.1f, 14.1f, -9.1f, 9.1f } })
        {
            const auto after = [&] (bool history, bool landed) {
                TapeMachineDSP d;
                quietUnlinked (d);
                if (! history) { d.setInputGainDb (h.input); d.setOutputGainDb (h.output); }
                d.prepare (kRate, block);
                Render out (blocks * n);
                run (d, out, block, 0, blocks, [&] (std::size_t b) {
                    if (history && b == at - gap.blocks) { d.setInputGainDb (h.input); d.setOutputGainDb (h.output); }
                    if (b == at) d.setInputGainDb (h.thenInput);
                    if (b == at + 6) { d.setOutputGainDb (h.thenOutput); if (landed) d.landOutput(); }
                });
                return out;
            };
            const std::size_t z = (at + 6) * n + kOutAfter;
            const auto landingOf = [&] (bool history) {
                const Render with = after (history, true), without = after (history, false);
                return rmsDb (with, z + 2 * ms, z + 4 * ms) - rmsDb (without, z + 2 * ms, z + 4 * ms);
            };
            const double withHistory = landingOf (true), fresh = landingOf (false);
            holdAtLeast (std::string ("landing: ") + h.name + gap.name, "level 2 to 4 ms on, the path that landed against the one that did not, dB (it lands)", std::abs (withHistory), 1.0);
            holdAtMost (std::string ("landing: ") + h.name + gap.name, "the same, distance from a path prepared on the pair's levels, dB", std::abs (withHistory - fresh), 0.1);
        }
    }
    // With the link on, the output gain is minus Input, and it lands on minus the Input the
    // output hears: Input up by 20 dB unlinked, and three blocks later the link (the stored
    // Output stays +9.1 and counts for nothing). The same 6.3 dB are taken back.
    {
        const auto linked = [&] (bool landed) {
            TapeMachineDSP d;
            quietUnlinked (d);
            d.prepare (kRate, block);
            Render out (blocks * n);
            run (d, out, block, 0, blocks, [&] (std::size_t b) {
                if (b == at) d.setInputGainDb (10.9f);
                if (b == at + 3) { d.setAutoComp (true); if (landed) d.landOutput(); }
            });
            return out;
        };
        const Render with = linked (true), without = linked (false);
        const std::size_t z = (at + 3) * n + kOutAfter;
        const double under = rmsDb (without, z + 2 * ms, z + 4 * ms) - rmsDb (with, z + 2 * ms, z + 4 * ms);
        holdAtLeast ("landing: Input up by 20 dB, then the link on", "level 2 to 4 ms on, the path that did not land over the one that did, dB", under, 3.2);
        holdAtMost ("landing: Input up by 20 dB, then the link on", "level 2 to 4 ms on, the path that did not land over the one that did, dB", under, 3.6);
    }
    // restart() in a landing: the render from there is a fresh instance's, bit for bit.
    {
        TapeMachineDSP d, fresh;
        quietUnlinked (d);
        d.prepare (kRate, block);
        Render out (blocks * n), ofFresh (blocks * n);
        run (d, out, block, 0, blocks, [&] (std::size_t b) {
            if (b == at) d.setInputGainDb (30.9f);
            if (b == at + 20) { d.setOutputGainDb (-30.9f); d.landOutput(); }      // 39 dB: 3.3 ms; a block on, 23 dB are left,
            if (b == at + 21) d.restart();                                         // more than the empty path would hide
        });
        quietUnlinked (fresh); fresh.setInputGainDb (30.9f); fresh.setOutputGainDb (-30.9f);
        fresh.prepare (kRate, block);
        run (fresh, ofFresh, block, at + 21, blocks);
        hold ("landing: restart() a block into a landing", differing (out, ofFresh, (at + 21) * n, blocks * n) == 0,
              std::to_string (differing (out, ofFresh, (at + 21) * n, blocks * n)) + " samples differ from an instance prepared there (must be 0)");
    }
    // After a clean start there is nothing to take back: Input drops by 20 dB (the path's own
    // clean start), and Output follows.
    {
        const auto hot = [&] (bool landed) {
            TapeMachineDSP d;
            hotUnlinked (d);
            d.prepare (kRate, block);
            Render out (blocks * n);
            run (d, out, block, 0, blocks, [&] (std::size_t b) {
                if (b == at) d.setInputGainDb (-9.1f);
                if (b == at + 3) { d.setOutputGainDb (9.1f); if (landed) d.landOutput(); }
            });
            return out;
        };
        const Render with = hot (true), without = hot (false);
        hold ("landing: Input down by 20 dB (a clean start), then Output up", differing (with, without, 0, blocks * n) == 0,
              std::to_string (differing (with, without, 0, blocks * n)) + " samples differ from the path that did not land (must be 0)");
    }
}

// --- which kept path takes the levels ----------------------------------------------------------
// A kept path is the old sound if the levels had stood before the deck was switched, and
// takes nothing; if one of them was moved a short while before, it is on its way and takes
// them as they are set, as a single path would, and lands. Held against the two paths
// themselves: the old one as it must have been, mixed with a new one given what is set.
void checkKeptPath()
{
    const std::size_t fadeLen = static_cast<std::size_t> (TapeMachineSwitcher::kFadeSec * static_cast<float> (kRate));
    // The fade from `fadeFirst` on: the switcher against `ofOld` mixed with `ofNew` along a
    // raised cosine; before it `ofOld` (from `sameFrom` on), after it `ofNew`, to the bit.
    const auto holdTheFade = [&] (const std::string& what, const TapeMachineSwitcher& switcher, const Render& out, const Render& ofOld, const Render& ofNew,
                                  std::size_t sameFrom, std::size_t fadeFirst) {
        hold (what, switcher.fadesStarted() == 1, std::to_string (switcher.fadesStarted()) + " fades started (must be 1)");
        hold (what, differing (out, ofOld, sameFrom, fadeFirst) == 0, std::to_string (differing (out, ofOld, sameFrom, fadeFirst)) + " samples before the fade differ from the old path (must be 0)");
        hold (what, differing (out, ofNew, fadeFirst + fadeLen, out.left.size()) == 0,
              std::to_string (differing (out, ofNew, fadeFirst + fadeLen, out.left.size())) + " samples after the fade differ from a path started afresh at its first block (must be 0)");
        double worst = 0.0, moved = 0.0;
        std::size_t notNumbers = 0;     // a distance that is not a number would not show in `worst`
        for (std::size_t i = fadeFirst; i < fadeFirst + fadeLen; ++i)
        {
            const float t = static_cast<float> (i - fadeFirst) / static_cast<float> (fadeLen);
            const float g = 0.5f - 0.5f * std::cos (3.14159265358979f * t);
            const double offLeft  = std::abs (static_cast<double> (out.left[i]) - (ofOld.left[i] + g * (ofNew.left[i] - ofOld.left[i])));
            const double offRight = std::abs (static_cast<double> (out.right[i]) - (ofOld.right[i] + g * (ofNew.right[i] - ofOld.right[i])));
            notNumbers += ! std::isfinite (offLeft) || ! std::isfinite (offRight);
            worst = std::max (worst, std::max (offLeft, offRight));
            moved = std::max (moved, std::abs (static_cast<double> (ofNew.left[i]) - ofOld.left[i]));
        }
        hold (what, notNumbers == 0, std::to_string (notNumbers) + " samples in the fade are not finite, in the switcher or in a path (must be 0)");
        holdAtMost (what, "largest distance, in the fade, from the old path as it must be mixed with the new one", worst, 1.0e-6);
        holdAtLeast (what, "largest distance between the two paths in the fade (they must differ, or the mix holds nothing)", moved, 1.0e-3);
    };

    // The levels had stood: in the fade of a deck switch, Output alone and then Input reach
    // the incoming path, and the outgoing one plays on as it was. (checkSwitch holds the fade
    // to the old path left alone, mixed with a new path given the parts as they are set.)
    const Setting nothing = [] (TapeMachineSettings&) {};
    const Setting calibration = [] (TapeMachineSettings& d) { d.setCalibration (3); };
    const Setting output = [] (TapeMachineSettings& d) { d.setOutputGainDb (9.1f); };
    const Setting input = [] (TapeMachineSettings& d) { d.setInputGainDb (-9.1f); };
    for (const int block : { 16, 64 })
    {
        checkSwitch ("unlinked: calibration, and in its fade Output alone", hotUnlinked, { calibration, nothing, nothing, nothing, nothing, output }, 1, block);
        checkSwitch ("unlinked: calibration, and in its fade Output and then Input", hotUnlinked,
                     { calibration, nothing, nothing, nothing, nothing, output, nothing, nothing, nothing, nothing, input }, 1, block);
        checkSwitch ("unlinked: calibration, and in its fade Input alone", quietUnlinked, { calibration, nothing, nothing, nothing, nothing, [] (TapeMachineSettings& d) { d.setInputGainDb (10.9f); } }, 1, block);
    }

    // How long is long. Input is moved alone, `before` blocks later the deck is switched, and
    // Output follows in the next block (the fade waits a block for it). Stood for
    // kStandSec and kStandBlocks blocks, the kept path is the old sound: it stays on that
    // Input and the old Output. One block short of either, it is on its way: it takes the
    // Output, which lands (all 20 dB: Input's ramp is long over). 4800 samples are 75 blocks
    // of 64; at blocks of 2048 the eight blocks are the longer of the two.
    struct Stood { int block; std::size_t before; bool oldSound; };
    for (const Stood& row : { Stood { 64, 74, false }, Stood { 64, 75, true }, Stood { 2048, 7, false }, Stood { 2048, 8, true } })
    {
        const std::size_t n = static_cast<std::size_t> (row.block);
        const std::size_t moved = static_cast<std::size_t> (kRate) / n, deck = moved + row.before, fadeBlock = deck + 2;
        const std::size_t blocks = fadeBlock + static_cast<std::size_t> (kRate) / n, total = blocks * n;
        const std::size_t lastOfTheFade = fadeBlock + (fadeLen + n - 1) / n;
        const std::string what = "unlinked: Input, " + std::to_string (row.before) + " blocks of " + std::to_string (row.block) + " later the calibration, then Output ("
                                 + (row.oldSound ? "the levels had stood" : "one block short of standing") + ")";
        TapeMachineSwitcher switcher;
        quietUnlinked (switcher);
        switcher.prepare (kRate, row.block);
        Render out (total), ofOld (total), ofNew (total);
        run (switcher, out, row.block, 0, blocks, [&] (std::size_t b) {
            if (b == moved) switcher.setInputGainDb (10.9f);
            if (b == deck) switcher.setCalibration (3);
            if (b == deck + 1) switcher.setOutputGainDb (-10.9f);
        });
        TapeMachineDSP old;
        quietUnlinked (old);
        old.prepare (kRate, row.block);
        run (old, ofOld, row.block, 0, blocks, [&] (std::size_t b) {
            if (b == moved) old.setInputGainDb (10.9f);
            if (row.oldSound) return;
            if (b == deck + 1) old.setOutputGainDb (-10.9f);
            if (b >= deck && b <= lastOfTheFade) old.landOutput();      // a kept path on its way is given the levels in every block
        });
        TapeMachineDSP fresh;
        quietUnlinked (fresh); fresh.setInputGainDb (10.9f); fresh.setOutputGainDb (-10.9f); fresh.setCalibration (3);
        fresh.prepare (kRate, row.block);
        run (fresh, ofNew, row.block, fadeBlock, blocks);
        holdTheFade (what, switcher, out, ofOld, ofNew, 0, fadeBlock * n);
    }

    const int block = 64;
    const std::size_t n = 64, at = kSwitchBlockAt, blocks = at + 750, total = blocks * n;
    const std::size_t fadeBlocks = (fadeLen + n - 1) / n;
    // On its way, a kept path goes on taking the levels: Input reaches the running path, the
    // deck and Output follow three blocks later (the kept path takes that Output, and it
    // lands), and three blocks into the fade Output is moved again. The outgoing path takes
    // that one too, on the output gain's own ramp: nothing of Input is left to take back.
    {
        const std::size_t fadeBlock = at + 4;
        const char* what = "unlinked: Input, then the calibration and Output, and in the fade Output again";
        TapeMachineSwitcher switcher;
        quietUnlinked (switcher);
        switcher.prepare (kRate, block);
        Render out (total), ofOld (total), ofNew (total);
        run (switcher, out, block, 0, blocks, [&] (std::size_t b) {
            if (b == at) switcher.setInputGainDb (10.9f);
            if (b == at + 3) { switcher.setCalibration (3); switcher.setOutputGainDb (-10.9f); }
            if (b == at + 7) switcher.setOutputGainDb (-0.9f);
        });
        TapeMachineDSP old;
        quietUnlinked (old);
        old.prepare (kRate, block);
        run (old, ofOld, block, 0, blocks, [&] (std::size_t b) {
            if (b == at) old.setInputGainDb (10.9f);
            if (b == at + 3) old.setOutputGainDb (-10.9f);
            if (b == at + 7) old.setOutputGainDb (-0.9f);
            if (b >= at + 3 && b <= fadeBlock + fadeBlocks) old.landOutput();      // given the levels in every block it is kept in
        });
        TapeMachineDSP fresh;
        quietUnlinked (fresh); fresh.setInputGainDb (10.9f); fresh.setOutputGainDb (-10.9f); fresh.setCalibration (3);
        fresh.prepare (kRate, block);
        run (fresh, ofNew, block, fadeBlock, blocks, [&] (std::size_t b) { if (b == at + 7) fresh.setOutputGainDb (-0.9f); });
        holdTheFade (what, switcher, out, ofOld, ofNew, 0, fadeBlock * n);
    }

    // The deck is switched a block before the rest: Input reaches the running path, the deck
    // follows two blocks later, and Output arrives three blocks into the fade. The outgoing
    // path has waited for it for five blocks, and lands as if Output had come at once.
    {
        const std::size_t fadeBlock = at + 3;
        const char* what = "unlinked: Input, then the calibration, and in its fade Output";
        TapeMachineSwitcher switcher;
        quietUnlinked (switcher);
        switcher.prepare (kRate, block);
        Render out (total), ofOld (total), ofNew (total);
        run (switcher, out, block, 0, blocks, [&] (std::size_t b) {
            if (b == at) switcher.setInputGainDb (10.9f);
            if (b == at + 2) switcher.setCalibration (3);
            if (b == at + 6) switcher.setOutputGainDb (-10.9f);
        });
        TapeMachineDSP old;
        quietUnlinked (old);
        old.prepare (kRate, block);
        run (old, ofOld, block, 0, blocks, [&] (std::size_t b) {
            if (b == at) old.setInputGainDb (10.9f);
            if (b == at + 6) { old.setOutputGainDb (-10.9f); old.landOutput(); }
        });
        TapeMachineDSP fresh;
        quietUnlinked (fresh); fresh.setInputGainDb (10.9f); fresh.setCalibration (3);
        fresh.prepare (kRate, block);
        run (fresh, ofNew, block, fadeBlock, blocks, [&] (std::size_t b) { if (b == at + 6) fresh.setOutputGainDb (-10.9f); });
        holdTheFade (what, switcher, out, ofOld, ofNew, 0, fadeBlock * n);
    }

    // The blocks that count are the host's, not the pieces a block larger than the prepared
    // one is worked through in. Prepared for 64, run in blocks of 1024 (16 pieces each):
    // Input alone, the deck 7 or 8 host blocks later, Output a host block after the deck.
    // After 7 the levels have stood for 0.15 s and for 112 pieces, but not for 8 blocks:
    // the path is on its way and takes the Output (it is 20 dB loud for the 21 ms until
    // then, 17.9 ms of them over the line that is read). After 8 it is the old sound and
    // stays loud through the fade (29.9 ms).
    for (const std::size_t before : { std::size_t { 7 }, std::size_t { 8 } })
    {
        const std::size_t host = 1024, moved = static_cast<std::size_t> (kRate) / host, deck = moved + before, count = deck + static_cast<std::size_t> (kRate) / host;
        TapeMachineSwitcher switcher;
        quietUnlinked (switcher);
        switcher.prepare (kRate, 64);
        Render out (count * host);
        run (switcher, out, static_cast<int> (host), 0, count, [&] (std::size_t b) {
            if (b == moved) switcher.setInputGainDb (10.9f);
            if (b == deck) switcher.setCalibration (3);
            if (b == deck + 1) switcher.setOutputGainDb (-10.9f);
        });
        const float limit = static_cast<float> (std::pow (10.0, (peakDb (out, (count - 20) * host, count * host) + 3.0) / 20.0));
        std::size_t over = 0;
        for (std::size_t i = deck * host; i < (deck + 12) * host; ++i) over += std::abs (out.left[i]) > limit;
        const double overMs = 1000.0 * static_cast<double> (over) / kRate;
        const std::string what = "unlinked, prepared for 64 and run in blocks of 1024: Input, " + std::to_string (before) + " blocks later the calibration, then Output";
        if (before == 7) holdAtMost (what, "time more than 3 dB over the settled peak from the deck's block on, ms", overMs, 22.0);
        else             holdAtLeast (what, "time more than 3 dB over the settled peak from the deck's block on, ms (the old sound, through the fade)", overMs, 26.0);
    }

    // Input moved in every block, across a deck switch, with Output still: the kept path is
    // on its way and follows Input as a single path would. Nothing lands: a landing is for
    // an Output that is asked to move (or the link). (The fade waits its two blocks for the
    // settings to stand still, and then starts.)
    {
        const std::size_t first = at - 10, fadeBlock = at + 1 + static_cast<std::size_t> (TapeMachineSwitcher::kMaxWaits);
        const auto inputAt = [=] (std::size_t b) {
            const long k = static_cast<long> ((b - first) % 16);
            return -9.1f + 0.5f * static_cast<float> (8 - std::labs (k - 8));
        };
        const char* what = "unlinked: Input moved in every block, across the calibration";
        TapeMachineSwitcher switcher;
        quietUnlinked (switcher);
        switcher.prepare (kRate, block);
        Render out (total), ofOld (total), ofNew (total);
        run (switcher, out, block, 0, blocks, [&] (std::size_t b) {
            if (b >= first && b < first + 64) switcher.setInputGainDb (inputAt (b));
            if (b == at) switcher.setCalibration (3);
        });
        TapeMachineDSP old;
        quietUnlinked (old);
        old.prepare (kRate, block);
        run (old, ofOld, block, 0, blocks, [&] (std::size_t b) { if (b >= first && b < first + 64) old.setInputGainDb (inputAt (b)); });
        TapeMachineDSP fresh;
        quietUnlinked (fresh); fresh.setInputGainDb (inputAt (fadeBlock)); fresh.setCalibration (3);
        fresh.prepare (kRate, block);
        run (fresh, ofNew, block, fadeBlock, blocks, [&] (std::size_t b) { if (b >= first && b < first + 64) fresh.setInputGainDb (inputAt (b)); });
        holdTheFade (what, switcher, out, ofOld, ofNew, 0, fadeBlock * n);
    }

    // A linked path that is kept takes nothing, on its way or not: its output follows its
    // own Input. Linked, Input down by 2 dB, and a block later the deck and Input down by
    // another 2: the outgoing path stays on the first.
    {
        const std::size_t fadeBlock = at + 2;
        const char* what = "linked: Input, then the calibration and Input again";
        TapeMachineSwitcher switcher;
        hotLinked (switcher);
        switcher.prepare (kRate, block);
        Render out (total), ofOld (total), ofNew (total);
        run (switcher, out, block, 0, blocks, [&] (std::size_t b) {
            if (b == at) switcher.setInputGainDb (8.9f);
            if (b == at + 1) { switcher.setCalibration (3); switcher.setInputGainDb (6.9f); }
        });
        TapeMachineDSP old;
        hotLinked (old);
        old.prepare (kRate, block);
        run (old, ofOld, block, 0, blocks, [&] (std::size_t b) { if (b == at) old.setInputGainDb (8.9f); });
        TapeMachineDSP fresh;
        hotLinked (fresh); fresh.setInputGainDb (6.9f); fresh.setCalibration (3);
        fresh.prepare (kRate, block);
        run (fresh, ofNew, block, fadeBlock, blocks);
        holdTheFade (what, switcher, out, ofOld, ofNew, 0, fadeBlock * n);
    }

    // What a path was when it was last kept is not what it is the next time. The deck is
    // switched and switched back (each path has been kept as the old sound once), and then
    // Input is moved, with the deck and Output three blocks later: the path is on its way
    // now and takes the Output. And the deck switched once and then prepare(), which makes
    // the path that was kept in that switch the running one again. Left on Output +9.1 the
    // path would be 20 dB loud for the fade.
    for (const bool prepareToo : { false, true })
    {
        const std::size_t count = at + 1100;
        const auto burstOf = [&] (auto& engine) {
            quietUnlinked (engine);
            engine.prepare (kRate, block);
            Render out (count * n);
            run (engine, out, block, 0, count, [&] (std::size_t b) {
                if (b == at) engine.setCalibration (3);
                if (! prepareToo && b == at + 150) engine.setCalibration (1);
                if (prepareToo && b == at + 290) engine.prepare (kRate, block);
                if (b == at + 300) engine.setInputGainDb (10.9f);
                if (b == at + 303) { engine.setCalibration (prepareToo ? 1 : 3); engine.setOutputGainDb (-10.9f); }
            });
            const std::size_t z = (at + 300) * n, ms = static_cast<std::size_t> (kRate / 1000.0);
            return peakDb (out, z, z + 300 * ms) - std::max (peakDb (out, z - 100 * ms, z), peakDb (out, z + 700 * ms, z + 900 * ms));
        };
        TapeMachineSwitcher switcher;
        TapeMachineDSP single;
        const double ofSwitcher = burstOf (switcher), ofSingle = burstOf (single);
        holdAtMost (std::string (prepareToo ? "unlinked: the deck switched, prepare()" : "unlinked: the deck switched and switched back") + ", then Input, then the calibration and Output",
                    "peak over the louder of before and settled, beyond a single path's, dB", std::max (ofSwitcher, 0.0) - std::max (ofSingle, 0.0), 3.0);
    }

    // reset() between the two: Input is moved, the host resets, and the deck and Output are
    // set before the next block. reset() gives the path that Input, and it has not stood:
    // the path is on its way and takes the Output. Left on Output +9.1 it would be 20 dB
    // loud for the fade.
    {
        const char* what = "unlinked: Input, reset(), then the calibration and Output before the next block";
        TapeMachineSwitcher switcher;
        quietUnlinked (switcher);
        switcher.prepare (kRate, block);
        Render out (total);
        run (switcher, out, block, 0, blocks, [&] (std::size_t b) {
            if (b == at) { switcher.setInputGainDb (10.9f); switcher.reset(); switcher.setCalibration (3); switcher.setOutputGainDb (-10.9f); }
        });
        const std::size_t z = at * n, ms = static_cast<std::size_t> (kRate / 1000.0);
        holdAtMost (what, "peak in the 200 ms from the reset over the louder of before and settled, dB",
                    peakDb (out, z, z + 200 * ms) - std::max (peakDb (out, z - 250 * ms, z), peakDb (out, z + 500 * ms, z + 750 * ms)), 3.0);
    }

    // prepare() is a new start: what is set then is taken for a setting that has stood. Input
    // alone, ten blocks later prepare(), then the deck (before the next block, and ten blocks
    // on), and in its fade Output: the outgoing path is the old sound and plays on as it was
    // (20 dB loud, as it was asked to be). The third time the path that runs after prepare()
    // was kept before it, on its way (Input, and the deck a block later): that is over too.
    struct Again { std::size_t wait; bool keptBefore; };
    for (const Again& row : { Again { 0, false }, Again { 10, false }, Again { 0, true } })
    {
        const std::size_t again = at + 10, deck = again + row.wait, fadeBlock = deck + 1;
        const int calibrationThen = row.keptBefore ? 3 : 1, calibrationNew = row.keptBefore ? 1 : 3;
        const std::string what = std::string ("unlinked: ") + (row.keptBefore ? "a path kept on its way, then " : "") + "Input, prepare(), the calibration "
                                 + (row.wait == 0 ? "before the next block" : "ten blocks on") + ", and in its fade Output";
        TapeMachineSwitcher switcher;
        quietUnlinked (switcher);
        switcher.prepare (kRate, block);
        Render out (total), ofOld (total), ofNew (total);
        run (switcher, out, block, 0, blocks, [&] (std::size_t b) {
            if (row.keptBefore && b == at - 300) switcher.setInputGainDb (-8.1f);
            if (row.keptBefore && b == at - 299) switcher.setCalibration (3);
            if (b == at) switcher.setInputGainDb (10.9f);
            if (b == again) switcher.prepare (kRate, block);
            if (b == deck) switcher.setCalibration (calibrationNew);
            if (b == deck + 5) switcher.setOutputGainDb (-10.9f);
        });
        TapeMachineDSP old;
        quietUnlinked (old); old.setInputGainDb (10.9f); old.setCalibration (calibrationThen);
        old.prepare (kRate, block);
        run (old, ofOld, block, again, blocks);
        TapeMachineDSP fresh;
        quietUnlinked (fresh); fresh.setInputGainDb (10.9f); fresh.setCalibration (calibrationNew);
        fresh.prepare (kRate, block);
        run (fresh, ofNew, block, fadeBlock, blocks, [&] (std::size_t b) { if (b == deck + 5) fresh.setOutputGainDb (-10.9f); });
        // From prepare() on: the fade on both channels, a sample that is not a number failing
        // it, and the new path alone after it (found by the automated review: the left channel
        // alone, and std::max let a NaN through).
        holdTheFade (what + " (since prepare())", switcher, out, ofOld, ofNew, again * n, fadeBlock * n);
    }

    // Low programme. On an 80 Hz tone a move of gain shows as a jump from one sample to
    // the next that the tone itself does not make. Input, then the deck and Output 3 and 20
    // blocks later, and 0.4 s later (6.3, 19.5 and 20 dB to take back), each at 16 places:
    // the landing's largest jump over the 16 stays under the largest a single path makes
    // with its clean start. That is the worst place against the worst place, and no more
    // than that: at 2 to 5 of the 16 places the landing's jump is the larger one, by up to
    // 4 dB, and the output gain's own ramp (no landing) reads 6 to 8 dB under the landing's
    // (5.7 against 13.3 for the 6.3 dB, 19.7 against 25.7 for the 19.5). Known delta.
    lowTone = true;
    for (const long gap : { 3L, 20L, 300L })
    {
        double ofSwitcher = -100.0, ofSingle = -100.0;
        for (std::size_t later = 0; later < 16; ++later)
        {
            const std::size_t deck = at + later, inputAt = deck - static_cast<std::size_t> (gap);
            const std::size_t count = deck + 750, z = deck * n, ms = static_cast<std::size_t> (kRate / 1000.0);
            const auto jumpOf = [&] (auto& engine) {
                quietUnlinked (engine);
                engine.prepare (kRate, block);
                Render out (count * n);
                run (engine, out, block, 0, count, [&] (std::size_t b) {
                    if (b == inputAt) engine.setInputGainDb (10.9f);
                    if (b == deck) { engine.setCalibration (3); engine.setOutputGainDb (-10.9f); }
                });
                // The tone's own: before Input was moved, or (with Input moved long before)
                // just before the deck is switched, where the tone is 20 dB up; and settled.
                const double before = gap < 100 ? jumpDb (out, z - 600 * ms, z - 500 * ms) : jumpDb (out, z - 250 * ms, z - 1 * ms);
                return jumpDb (out, z, z + 200 * ms) - std::max (before, jumpDb (out, z + 500 * ms, z + 700 * ms));
            };
            TapeMachineSwitcher switcher;
            TapeMachineDSP single;
            ofSwitcher = std::max (ofSwitcher, jumpOf (switcher));
            ofSingle = std::max (ofSingle, jumpOf (single));
        }
        const std::string what = "an 80 Hz tone: Input, then the calibration and Output " + std::to_string (gap) + " blocks later, the worst of 16 places";
        holdAtMost (what, "largest sample jump over the tone's own, the switcher's beyond a single path's, dB", ofSwitcher - ofSingle, 0.0);
        holdAtLeast (what, "largest sample jump over the tone's own, the switcher's, dB (there is a landing)", ofSwitcher, 3.0);
    }
    lowTone = false;
}

// --- Gain Link off --------------------------------------------------------------------------
// Two settings whose Input and Output are 20 dB apart and cancel: unlinked, a path with the
// Input of the one and the Output of the other is 20 dB off. A preset's parts are set blocks
// apart, and the switcher is read against one TapeMachineDSP given the same parts at the same
// blocks. The single path is off for as long as the parts are apart; the switcher must not be
// off by more, or for longer.
// Where it is, within the bounds below: when a later part switches the deck, a single path
// ends what is left of a mismatch at once, by its clean start. A kept path here whose
// levels were moved just before takes the levels as they are set and lands its Output; one
// whose levels had stood takes nothing. That costs up to 1.9 dB of peak in the deliveries
// below at their one place in the programme, and 2.7 dB at the worst of 16 places (Input,
// then the deck and Output three blocks apart); from a hot setting to a quiet one the level stays low for some
// milliseconds longer: up to 7.6 dB under the single path's lowest 10 ms. The bounds are
// there to catch what keeping a path on half a pair costs: 15 to 18 dB for 16 to 57 ms.
struct Delivery
{
    const char* name;
    Setting before;
    std::vector<std::pair<std::size_t, Setting>> parts;     // blocks after the first part, and what is set there
    std::vector<std::pair<std::size_t, Setting>> history {};  // blocks BEFORE the first part, and what is set there
};
struct Levels { double burst = 0.0, overMs = 0.0, hole = 0.0, shortHole = 0.0; int fades = 0; };

// Peak over the louder of before and settled; time more than 3 dB over that; lowest 10 ms
// under the quieter of before and settled, and the lowest 2 ms near the first part.
// A clean-start cut happens at that edge; a later quiet passage can mask it.
// `later`: the whole delivery that many blocks later, which is another place in the programme.
template <class Engine>
Levels deliver (const Delivery& d, int block, std::size_t later = 0)
{
    const std::size_t n = static_cast<std::size_t> (block), at = static_cast<std::size_t> (0.5 * kRate) / n + later, blocks = at + static_cast<std::size_t> (1.3 * kRate) / n;
    for (const auto& h : d.history) hold (d.name, h.first <= at, "the history fits before the delivery");
    Engine engine;
    d.before (engine);
    engine.prepare (kRate, block);
    Render out (blocks * n);
    run (engine, out, block, 0, blocks, [&] (std::size_t b) {
        for (const auto& h : d.history) if (b + h.first == at) h.second (engine);
        for (const auto& part : d.parts) if (b == at + part.first) part.second (engine);
    });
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
    for (std::size_t a = z; a + 2 * ms <= z + 10 * ms; a += ms / 4) l.shortHole = std::min (l.shortHole, rmsDb (out, a, a + 2 * ms) - quiet);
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
        // The fade starts with Input alone moved: its outgoing path takes the Output in the fade.
        deliveries.push_back ({ "Input, then calibration, then Output", quietUnlinked, { { 0, input (10.9f) }, { gap, calibration }, { 2 * gap, output (-10.9f) } } });
        // What follows Input is the link: the kept path takes it, and lands on minus its Input.
        deliveries.push_back ({ "unlinked quiet to linked hot: Input, then calibration and link on", quietUnlinked, { { 0, input (10.9f) }, { gap, both (calibration, linkOn) } } });
        // Input moved twice: the kept path still takes the Output.
        deliveries.push_back ({ "Input in two moves, then calibration and Output", quietUnlinked, { { 0, input (0.9f) }, { gap, input (10.9f) }, { 2 * gap, both (calibration, output (-10.9f)) } } });
    }
    // The new path is started on Input alone moved, and Output arrives while the fade runs:
    // it must take it, also while a second switch is asked for (its levels had not stood).
    // The outgoing path is the old sound and takes neither.
    deliveries.push_back ({ "calibration and Input, then Output in the fade", quietUnlinked, { { 0, both (calibration, input (10.9f)) }, { 4, output (-10.9f) } } });
    deliveries.push_back ({ "calibration and Input, then the speed, then Output, all in one fade", quietUnlinked,
                            { { 0, both (calibration, input (10.9f)) }, { 3, [] (TapeMachineSettings& d) { d.setTapeSpeed (2); } }, { 5, output (-10.9f) } } });
    // The same with the second switch in the incoming path's second block: it was started
    // on levels that had not stood, and takes the Output while it is kept.
    // And four orders in which the levels or the link reach the running path before the deck
    // is switched, so that it is kept on the way from one setting to the other. (Found in
    // review, against a rule that took a path with both levels set for one on a setting: it
    // stayed there, 9 to 15 dB loud or 12 dB low, for the wait and the fade.)
    const auto storedOutput = [] (Setting start) { return Setting ([start] (TapeMachineSettings& d) { start (d); d.setOutputGainDb (2.5f); }); };
    for (const std::size_t gap : { std::size_t { 1 }, std::size_t { 3 } })
    {
        deliveries.push_back ({ "unlinked quiet to linked hot, the stored Output +2.5: Input and Output, then calibration and link on", quietUnlinked,
                                { { 0, both (input (10.9f), output (2.5f)) }, { gap, both (calibration, linkOn) } } });
        deliveries.push_back ({ "linked hot to unlinked quiet: link off, then calibration, Input and Output", storedOutput (hotLinked),
                                { { 0, linkOff }, { gap, both (calibration, both (input (-9.1f), output (9.1f))) } } });
        deliveries.push_back ({ "linked hot to unlinked quiet: Output, link off, then calibration and Input", storedOutput (hotLinked),
                                { { 0, output (9.1f) }, { gap, linkOff }, { 2 * gap, both (calibration, input (-9.1f)) } } });
        deliveries.push_back ({ "linked quiet to unlinked hot: Output, link off, then calibration and Input", storedOutput (quietLinked),
                                { { 0, output (-10.9f) }, { gap, linkOff }, { 2 * gap, both (calibration, input (10.9f)) } } });
        // The link alone, then the deck in a block of its own: the link is a level too, and
        // has not stood. (Taken for the old sound, the path would stay unlinked on Input
        // +10.9 and the stored Output, 13 dB loud.)
        deliveries.push_back ({ "linked hot to unlinked quiet: link off, then calibration, then Input and Output", storedOutput (hotLinked),
                                { { 0, linkOff }, { gap, calibration }, { 2 * gap, both (input (-9.1f), output (9.1f)) } } });
    }
    deliveries.push_back ({ "calibration and Input, then the speed a block into the fade, then Output", quietUnlinked,
                            { { 0, both (calibration, input (10.9f)) }, { 2, [] (TapeMachineSettings& d) { d.setTapeSpeed (2); } }, { 5, output (-10.9f) } } });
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
    // A whole preset in one block from an unlinked setting: the path takes the new
    // Input and link without its own 2 ms clean-start cut (#397).
    deliveries.push_back ({ "unlinked hot to linked quiet, the whole preset in one block", hotUnlinked,
                            { { 0, both (calibration, both (input (-9.1f), linkOn)) } } });
    // Three switches of the deck with the levels spread between them.
    deliveries.push_back ({ "hot to quiet: calibration, Output, speed, Input, machine, five blocks apart", hotUnlinked,
                            { { 0, calibration }, { 5, output (9.1f) }, { 10, speed }, { 15, input (-9.1f) }, { 20, machine } } });
    deliveries.push_back ({ "a second preset 10 blocks into a fade", hotUnlinked, { { 0, calibration }, { 10, secondPreset } } });
    deliveries.push_back ({ "a second preset 30 blocks into a fade", hotUnlinked, { { 0, calibration }, { 30, secondPreset } } });

    double worstOfSingle = -100.0;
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
            holdAtMost (what, "peak over the louder of before and settled, beyond a single path's, dB", excess, 3.0);
            holdAtMost (what, "time more than 3 dB over, beyond a single path's, ms", switcher.overMs - single.overMs, 5.0);
            holdAtLeast (what, "lowest 10 ms under the quieter of before and settled, against a single path's, dB", switcher.hole - single.hole, -9.0);
            worstOfSingle = std::max (worstOfSingle, -excess);
            if (std::string (d.name).find ("the whole preset in one block") != std::string::npos)
                holdAtLeast (what, "lowest 2 ms above the single path's clean-start cut, dB", switcher.shortHole - single.shortHole, 4.0);
            if (std::string (d.name).find ("the calibration alone") != std::string::npos)
                holdAtLeast (what, "lowest 10 ms against a single path's (a morph, so not lower), dB", switcher.hole - single.hole, -0.5);
        }
    // Input, then the deck and Output, at 16 places in the programme. The peak that is read
    // is the wave's as much as the gain's, so one place can read 3 dB under the next: until
    // Output follows, both engines are louder by the same ramp of Input, and a single path
    // ends that at once (its clean start) where a kept path goes on being heard. The kept
    // path's Output lands there (TapeMachineDSP::landOutput): left on its ramp it read 5.0 dB
    // beyond the single path with the parts three blocks apart and 3.8 dB with six (3 and 1
    // of the 16 places over 3 dB). With wow and flutter at 0 and as the plugin has them when
    // nothing is set, and with the link in place of Output.
    for (const bool wowAndFlutter : { false, true })
        for (const std::size_t gap : { std::size_t { 3 }, std::size_t { 6 } })
            for (const bool withTheLink : { false, true })
        {
            const Setting before = wowAndFlutter ? Setting ([] (TapeMachineSettings& d) { quietUnlinked (d); d.setWow (7.0f); d.setFlutter (3.0f); })
                                                 : Setting (quietUnlinked);
            const Delivery d { withTheLink ? "Input, then calibration and link on" : "Input, then calibration and Output", before,
                               { { 0, input (10.9f) }, { gap, withTheLink ? both (calibration, linkOn) : both (calibration, output (-10.9f)) } } };
            double worst = -100.0;
            for (std::size_t later = 0; later < 16; ++later)
                worst = std::max (worst, std::max (deliver<TapeMachineSwitcher> (d, 64, later).burst, 0.0) - std::max (deliver<TapeMachineDSP> (d, 64, later).burst, 0.0));
            holdAtMost (std::string ("levels in parts: ") + d.name + " (blocks 0/" + std::to_string (gap) + "), block 64, at 16 places"
                            + (wowAndFlutter ? ", wow and flutter as by default" : ""),
                        "largest peak over the louder of before and settled, beyond a single path's, dB", worst, 3.0);
        }

    // Three switches of the deck with the levels between them, at 16 places as well: the
    // outgoing path of the first fade is the old sound and takes neither level, and the
    // incoming one takes Output while it takes what is set, and Input once it is kept (its
    // levels had not stood).
    // (Both given every level as it arrived, they went up Output's ramp together for the ten
    // blocks to Input: up to 6.3 dB beyond the single path, which is in its clean starts
    // for that time, and over 5 dB at 6 of the 16 places.)
    {
        const Delivery& d = deliveries[deliveries.size() - 3];
        hold ("levels in parts, at 16 places", std::string (d.name).find ("five blocks apart") != std::string::npos, "the delivery with three switches of the deck is the one read");
        if (std::string (d.name).find ("five blocks apart") == std::string::npos) return;
        double worst = -100.0;
        for (std::size_t later = 0; later < 16; ++later)
            worst = std::max (worst, std::max (deliver<TapeMachineSwitcher> (d, 16, later).burst, 0.0) - std::max (deliver<TapeMachineDSP> (d, 16, later).burst, 0.0));
        holdAtMost (std::string ("levels in parts: ") + d.name + ", block 16, at 16 places",
                    "largest peak over the louder of before and settled, beyond a single path's, dB", worst, 3.0);
    }

    // The four orders found in review, at 16 places, wow and flutter as by default.
    for (const Delivery& d : deliveries)
        if (std::string (d.name).find ("stored Output +2.5") != std::string::npos || std::string (d.name).find ("link off, then calibration") != std::string::npos)
        {
            const Setting start = d.before;
            const Delivery withWow { d.name, [start] (TapeMachineSettings& s) { start (s); s.setWow (7.0f); s.setFlutter (3.0f); }, d.parts };
            double worst = -100.0, lowest = 100.0;
            for (std::size_t later = 0; later < 16; ++later)
            {
                const Levels single = deliver<TapeMachineDSP> (withWow, 64, later), switcher = deliver<TapeMachineSwitcher> (withWow, 64, later);
                worst = std::max (worst, std::max (switcher.burst, 0.0) - std::max (single.burst, 0.0));
                lowest = std::min (lowest, switcher.hole - single.hole);
            }
            std::string gaps;
            for (const auto& part : d.parts) gaps += (gaps.empty() ? "" : "/") + std::to_string (part.first);
            const std::string what = std::string ("levels in parts: ") + d.name + " (blocks " + gaps + "), block 64, at 16 places, wow and flutter as by default";
            holdAtMost (what, "largest peak over the louder of before and settled, beyond a single path's, dB", worst, 3.0);
            holdAtLeast (what, "lowest 10 ms under the quieter of before and settled, against a single path's, dB", lowest, -9.0);
        }

    // The first delivery above with a history: Output up by 2.9 dB, then a pair (Input up by
    // 20 dB, Output down by 2.9) set in one block, Input dragged back down alone in ten
    // steps of 2 dB, a block apart, and the delivery 0.5 s later, at the 16 places in the
    // programme the review read it at. Input has come to rest where the delivery starts, as
    // without the history. (Found in review: the landing counted Input's move from the
    // Input of the pair, read no move at all, and took nothing: 5.0 dB at 3 of 16 places,
    // as with no landing.)
    for (const bool wowAndFlutter : { false, true })
    {
        std::vector<std::pair<std::size_t, Setting>> history { { 650, output (12.0f) }, { 600, both (input (10.9f), output (9.1f)) } };
        for (int k = 0; k < 10; ++k) history.push_back ({ static_cast<std::size_t> (400 - k), input (8.9f - 2.0f * static_cast<float> (k)) });
        const Setting before = wowAndFlutter ? Setting ([] (TapeMachineSettings& d) { quietUnlinked (d); d.setWow (7.0f); d.setFlutter (3.0f); })
                                             : Setting (quietUnlinked);
        const Delivery d { "Input, then calibration and Output, after a pair and Input dragged back", before,
                           { { 0, input (10.9f) }, { 3, both (calibration, output (-10.9f)) } }, history };
        double worst = -100.0;
        for (std::size_t later = 300; later < 316; ++later)
            worst = std::max (worst, std::max (deliver<TapeMachineSwitcher> (d, 64, later).burst, 0.0) - std::max (deliver<TapeMachineDSP> (d, 64, later).burst, 0.0));
        holdAtMost (std::string ("levels in parts: ") + d.name + " (blocks 0/3), block 64, at 16 places" + (wowAndFlutter ? ", wow and flutter as by default" : ""),
                    "largest peak over the louder of before and settled, beyond a single path's, dB", worst, 3.0);
    }

    // The comparisons hold something: the two engines differ, and by a lot where the levels
    // are apart for long (the single path is on a lone Output at once, the paths here go up
    // its ramp).
    holdAtLeast ("Gain Link off, all deliveries", "largest burst a single path shows over the switcher's, dB (they differ somewhere)", worstOfSingle, 0.5);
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

void checkUnlinkedInputSteps()
{
    for (const int machine : { 0, 1 })
    {
        const Setting before = [machine] (TapeMachineSettings& d) { hotUnlinked (d); d.setTapeMachine (machine); };
        const Setting drop = [] (TapeMachineSettings& d) { d.setInputGainDb (-9.1f); };
        const Delivery inputOnly { "unlinked Input drop alone", before, { { 0, drop } } };
        const auto deck = machine == 0 ? "Swiss" : "American";
        for (const int block : { 16, 64, 512 })
        {
            const std::string what = std::string (deck) + ", unlinked Input drop alone, block " + std::to_string (block);
            const Levels single = deliver<TapeMachineDSP> (inputOnly, block), sw = deliver<TapeMachineSwitcher> (inputOnly, block);
            holdAtLeast (what, "lowest 2 ms above the single path's clean-start cut, dB", sw.shortHole - single.shortHole, 2.0);
            hold (what, fadesOf (inputOnly, block) == 0, "unlinked Input alone stays on one path");
        }

        for (const int block : { 16, 64 })
            for (const std::size_t gap : { 1u, 2u, 3u, 4u })
            {
                const Delivery downBack { "deck switch with Input down and back", before,
                    { { 0, [drop] (TapeMachineSettings& d) { d.setCalibration (3); drop (d); } },
                      { gap, [] (TapeMachineSettings& d) { d.setInputGainDb (10.9f); } } } };
                const std::string what = std::string (deck) + ", deck switch with Input down and back, block "
                                       + std::to_string (block) + ", gap " + std::to_string (gap);
                const Levels sw = deliver<TapeMachineSwitcher> (downBack, block);
                holdAtLeast (what, "lowest 10 ms below the quieter endpoint, dB", sw.hole, -2.0);
                holdAtMost (what, "peak above the louder endpoint, dB", sw.burst, 0.5);
                hold (what, fadesOf (downBack, block) == 1, "the deck change still starts a fade");
            }
    }
}

void checkPairedOutputWait()
{
    constexpr int block = 16;
    const std::size_t at = kSwitchBlockAt, blocks = at + 12, first = at * block;
    // At 2x, the delay to the Output gain is half the outer round trip, both
    // local AA stages at the core rate, and the wow/flutter delay at the host rate.
    const auto wait = static_cast<std::size_t> (std::lround (0.5f * duskaudio::Oversampler::kStageALatency
                                                            + duskaudio::LocalAAStage::latency()))
                      + duskaudio::WowFlutterProcessor::kBaseDelay;
    for (const bool retargetInput : { true, false })
    {
        const auto render = [&] (bool raiseOutput) {
            TapeMachineSwitcher sw;
            hotUnlinked (sw);
            sw.prepare (kRate, block);
            Render out (blocks * block);
            run (sw, out, block, 0, blocks, [&] (std::size_t b) {
                if (b == at)
                {
                    sw.setInputGainDb (-9.1f);
                    if (raiseOutput) sw.setOutputGainDb (9.1f);
                }
                if (b == at + 1)
                {
                    if (retargetInput) sw.setInputGainDb (-9.2f);
                    else if (raiseOutput) sw.setOutputGainDb (8.9f);
                }
            });
            return out;
        };

        const Render boost = render (true), held = render (false);
        const char* what = retargetInput ? "paired Output rise, then Input retargeted on the next 16-sample block"
                                         : "paired Output rise, then Output retargeted on the next 16-sample block";
        const auto early = differing (boost, held, first, first + wait);
        hold (what, early == 0, std::to_string (early) + " samples differ before the alignment wait has elapsed (must be 0)");
        hold (what, differing (boost, held, first + wait, first + wait + block) != 0,
              "the Output boost starts after the alignment wait");
    }
}

// A large linked drop of Input during a fade is a second switch as well: the incoming path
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
void checkSwitches()
{
    const auto nothing = [] (TapeMachineSettings&, std::size_t) {};
    checkOnePath ("steady, Swiss", swissDeck, nothing);
    checkOnePath ("steady, American, block 512", americanDeck, nothing, 512);
    checkOnePath ("steady, mono", swissDeck, nothing, 64, 1);
    checkOnePath ("knobs on every block", swissDeck, [] (TapeMachineSettings& d, std::size_t b) {
        const float t = static_cast<float> (b % 200) / 200.0f;
        d.setInputGainDb (3.0f + 1.5f * t); d.setBias (40.0f + 20.0f * t); d.setHighpassHz (20.0f + 100.0f * t);
        d.setLowpassHz (20000.0f - 8000.0f * t); d.setReproHf (6.0f * t - 3.0f); d.setNoiseAmount (20.0f * t); d.setAutoCal (b % 400 < 200);
    });
    checkOnePath ("EQ standard, Repro to Sync and head width switched", americanDeck, [] (TapeMachineSettings& d, std::size_t b) {
        if (b == 500) d.setEqStandard (1);
        if (b == 700) d.setSignalPath (duskaudio::TapeCore::Sync);
        if (b == 900) d.setHeadWidth (2);
    });
    // Three small steps are three knob moves, though they add up to a large drop: what counts
    // is the drop from where the running path is, not from where it started. Up is never a switch.
    checkOnePath ("Input down by 1.5 dB three times, then up by 13.5 dB", swissDeck, [] (TapeMachineSettings& d, std::size_t b) {
        if (b == 300) d.setInputGainDb (1.5f);
        if (b == 500) d.setInputGainDb (0.0f);
        if (b == 700) d.setInputGainDb (-1.5f);
        if (b == 900) d.setInputGainDb (12.0f);
    });
    // Unlinked, the levels are knobs whatever their size: a drop of Input is not a switch.
    checkOnePath ("Gain Link off: Input down by 9 dB, Output up by 9, Input up by 12", [] (TapeMachineSettings& d) { swissDeck (d); d.setAutoComp (false); },
                  [] (TapeMachineSettings& d, std::size_t b) {
        if (b == 300) d.setInputGainDb (-6.0f);
        if (b == 500) d.setOutputGainDb (9.0f);
        if (b == 700) d.setInputGainDb (6.0f);
    });
    checkOnePath ("Input down by exactly 2 dB", swissDeck, [] (TapeMachineSettings& d, std::size_t b) {
        if (b == 500) d.setInputGainDb (1.0f);
    });
    checkOnePath ("the Swiss deck switched from 15 to 3.75 IPS (the same speed there)", swissDeck, [] (TapeMachineSettings& d, std::size_t b) {
        if (b == 500) d.setTapeSpeed (3);
    });
    checkLeavingInput();
    checkPathOnlyTiming();
    checkPathOnlyHeld();
    checkPathOnlyFirstBlock();
    checkPathOnlyReversal();
    checkPathOnlyDeckOverlap();
    checkMonitorReversalOnBass();
    checkDeckAndMonitorOnFirstBlock();
    checkMonitorDuringDeckFade();

    const Setting toAmerican = [] (TapeMachineSettings& d) { d.setTapeMachine (1); };
    const Setting toThirty   = [] (TapeMachineSettings& d) { d.setTapeSpeed (2); };
    const Setting toPlusNine = [] (TapeMachineSettings& d) { d.setCalibration (3); };
    const Setting inputDown  = [] (TapeMachineSettings& d) { d.setInputGainDb (-6.0f); };
    checkSwitch ("calibration +6 to +9", swissDeck, { toPlusNine }, 1, 64, true);
    checkSwitch ("speed 15 to 30 IPS", swissDeck, { toThirty }, 1, 64, true);
    checkSwitch ("Swiss to American", swissDeck, { toAmerican }, 1, 64, true);
    checkSwitch ("Input down by 9 dB", swissDeck, { inputDown }, 1, 64, true);
    const Setting linkedDrop = [] (TapeMachineSettings& d) { d.setInputGainDb (-1.7f); };
    checkSwitch ("Swiss linked Input down by 4.7 dB", swissDeck, { linkedDrop }, 1, 64, true);
    checkSwitch ("American linked Input down by 4.7 dB", americanDeck, { linkedDrop }, 1, 64, true);
    const Setting toGP9 = [] (TapeMachineSettings& d) { d.setTapeType (1); };
    checkSwitch ("Swiss tape type 456 to GP9", swissDeck, { toGP9 }, 1, 64, true);
    checkSwitch ("American tape type 456 to GP9", americanDeck, { toGP9 }, 1, 64, true);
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
    checkThroughInAPathFade();
    checkThroughAndBackInAFade();
    checkThroughDelayIsTakenPerFade();
    checkThroughTurnsRound();
    checkThroughFirstBlock();
}

void checkPresetsAndLanding()
{
    checkFactoryPresetPhase();
    checkWaitsStartOver();
    checkLanding();
    checkKeptPath();
}

void checkRecoveryAndBuffers()
{
    checkUnlinkedInputSteps();
    checkPairedOutputWait();
    checkInputDropInAFade();
    checkResetInAFade();
    checkResetInTheWait();
    checkEveryBlock (false);
    checkEveryBlock (true);
    checkBuffers();
    checkMeters();
    checkNoAllocation();
}
} // namespace

int main (int argc, char** argv)
{
    printAll = argc > 1 && std::string (argv[1]) == "--print";

    if (! DuskTests::runGroups (printAll ? 1 : argc, argv,
                                { checkSwitches, checkPathDelay, checkPresetsAndLanding, checkUnlinked, checkRecoveryAndBuffers }))
        return 2;

    if (failures == 0) std::printf ("SwitcherTest: all checks passed\n");
    else               std::printf ("SwitcherTest: %d check(s) FAILED\n", failures);
    return failures == 0 ? 0 : 1;
}
