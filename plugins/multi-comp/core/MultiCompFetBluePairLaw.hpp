#pragma once

#include <array>
#include <cmath>

namespace duskaudio
{
// FET BLUE with two Ratio buttons pressed together, from 4:1+8:1 up: the timing circuit its feedback loop runs there
// (MultiCompModes::advanceFetFeedback) in place of a single button's release and slow populations. 2:1+4:1 releases
// as the single buttons do.
//
// A single button's reduction lets go at a rate in proportion to it. A pair's, read on the reference unit on
// 2026-12-22, does not: it falls at an almost constant rate and stops dead; behind a short hit at a slow Release it
// first goes on growing, at 2:1+20:1 from 8 to 38 dB within 170 ms; and an onset waits, a loud one less. One linear
// circuit does all three, if it rests below the point where the gain element starts to reduce. With h the control's
// height over that rest, 1 at the element's point, y a slow state behind it and R the Release pot's resistance over
// its value at .5:
//
//     slowSeconds y' = h - y        h' = feedthrough y' - leak (h - lift y) / R
//
// The element takes v^2 dB off, v = height (h - 1), and past v = bend goes on along the tangent.
//
// The detector charges the capacitor toward the signal: it compares the driven level, over the threshold at no
// reduction, with where the capacitor stands,
//
//     idle + (1 - idle) (h + feedthrough / (1 - feedthrough) (h - y))
//
// which is 1 settled at the element's point. Under that point this is the onset's dead time, and a bed under the
// threshold shortens it; above it the threshold stands higher by what y still lacks, and lower while y is ahead.
//
// The constants are one least-squares fit per pair on 1 kHz tones (and 4 kHz and 100 Hz bursts) at 25 Input, Attack
// and Release settings: bursts of 3 ms to 1 s at three levels, a 6 s hold, staircases, level steps and two rhythms
// over a -45 dBFS bed, and bursts and a held tone out of silence. They hold within 0.10-0.16 dB rms of the
// reference. 8:1+20:1's also had 120 ms bursts out of beds from -60 to -34 dBFS, which place the level its circuit
// starts to charge at: without them that lay 3 dB low, and a hit out of a -40 dBFS bed came out up to 11 dB shallow.
// The other pairs' lies right without them, and with them they read music, which no fit has seen, no closer. The SLO
// detent's scale and load (FetVoice::sloAttackScales, sloLoadDb) are a fit of their own at Attack 0.
struct FetPairLaw
{
    float leak = 0.0f;   // per ms at Release .5 (0: no law, another position)
    float lift = 0.0f, feedthrough = 0.0f, slowSeconds = 1.0f;
    float height = 1.0f, bend = 1.0f;   // in sqrt(dB)
    float idle = 0.0f;   // where the capacitor stands at h = y = 0
    // The detector's excess over the loop's attack time that lifts the capacitor from the rest to the element's point.
    float deadDb = 1.0f;
    float attackSlowing = 0.0f;   // the attack is 1 + attackSlowing y times slower
    // The Attack knob beside the single buttons' own law, in decades over its travel: in reduction, and under the
    // element's point.
    float attackKnobDecades = 0.0f, deadKnobDecades = 0.0f;
    // The threshold's rise over the Release knob's last 15 %, where the pot is at its end and nothing lets go faster.
    float releaseEndLoadDb = 0.0f;
    float tipReference = 1.0f;   // the voice's fbTipReferenceShare times this

    // v at a reduction, `root` its square root.
    float elementHeight(float reductionDb, float root) const noexcept
    {
        return root < bend ? root : (reductionDb + bend * bend) / (2.0f * bend);
    }
    // h with the circuit settled at a reduction. Without one it is at rest, for the pairs whose capacitor would stand
    // under 0 where the detector starts to hold it.
    double settledNode(float reductionDb) const noexcept
    {
        if (reductionDb > 1.0e-3f)
            return 1.0 + static_cast<double>(elementHeight(reductionDb, std::sqrt(reductionDb)) / height);
        return idle < 0.0f ? static_cast<double>(idle / (idle - 1.0f)) : 0.0;
    }
};

// In FET BLUE's order of the Ratio positions (FetVoice).
inline constexpr std::array<FetPairLaw, 11> kFetBluePairLaws{{
    {}, {}, {}, {}, {}, {},
    {0.00144177f, 0.592258f, 0.241798f, 0.135194f, 4.11831f, 4.64113f, -1.1304f,
     21.8084f, 0.206466f, 0.25311f, 1.97601f, 0.148914f, 1.03406f},   // 4:1+8:1
    {0.00176232f, 0.487003f, 0.32491f, 0.0916376f, 9.9169f, 4.26488f, 0.757355f,
     7.34357f, 0.0f, 0.337849f, 0.730134f, -0.390392f, 0.345671f},   // 8:1+20:1
    {0.00153791f, 0.589131f, 0.268196f, 0.152432f, 5.95268f, 3.88593f, -1.97112f,
     14.9713f, 0.0f, 0.699477f, 1.68099f, 0.157936f, 1.4306f},   // 2:1+8:1
    {0.00173951f, 0.46478f, 0.336947f, 0.0867724f, 16.0858f, 4.29437f, 0.396693f,
     25.2737f, 0.371454f, 0.633597f, 1.13703f, -0.321104f, 0.483953f},   // 4:1+20:1
    {0.00184136f, 0.490639f, 0.33074f, 0.0940692f, 26.7747f, 3.57856f, 0.0481462f,
     27.8355f, 0.188825f, 1.14836f, 1.07894f, -0.494298f, 0.464149f}   // 2:1+20:1
}};
}   // namespace duskaudio
