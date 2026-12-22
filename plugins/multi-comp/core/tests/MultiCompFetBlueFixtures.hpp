// Copyright (C) 2026 Dusk Audio, GNU GPL v3.0 or later (see repository LICENSE).
// FET BLUE (mode 4): the second reference FET compressor's measured behaviour the voice is held to (core test
// --fet-blue). Every row is a reading of the reference at 48 kHz (tools fet_ae/: laws.py, tables.py, scf.py,
// ratio_gain.py, gate_burst.py; 2026-10-26/27), its knobs at Output .6259, Attack .5, Release .666 unless a row says
// otherwise.
#pragma once

#include <array>

namespace fetBlueFixtures
{
// The settled reduction (dB) on a 1 kHz staircase (-60..0 dBFS in 2 dB steps of 0.6 s, the last 0.3 s read, re
// the first step) at Input .375, for Ratio positions 2:1 (1), 4:1 (2) and 20:1 (4).
struct StaticRow { int ratio; float levelDbfs, reductionDb; };
inline constexpr std::array<StaticRow, 15> statics{{
    {1, -24.0f, -1.360f}, {1, -20.0f, -4.042f}, {1, -12.0f, -10.182f}, {1, -4.0f, -16.583f}, {1, 0.0f, -19.829f},
    {2, -24.0f, -0.838f}, {2, -20.0f, -3.798f}, {2, -12.0f, -10.373f}, {2, -4.0f, -17.220f}, {2, 0.0f, -20.714f},
    {4, -20.0f, -0.211f}, {4, -16.0f, -3.929f}, {4, -12.0f, -7.718f}, {4, -4.0f, -15.311f}, {4, 0.0f, -19.143f}}};
// The voice's static law fits these within its quadratic knee's worst over four Inputs (0.26 dB at 4:1).
inline constexpr float kStaticsBoundDb = 0.3f;

// Headroom moves the drive: 4:1, Input .375, its 8 dB and 24 dB positions (steps 1 and 5), reduction (dB) at -10
// and -20 dBFS (the reference reads hr24 at -20 dBFS as hr4 at 0 dBFS, -10.37).
struct HeadroomRow { int step; float levelDbfs, reductionDb; };
inline constexpr std::array<HeadroomRow, 4> headroom{{
    {1, -10.0f, -5.38f}, {1, 0.0f, -13.78f}, {5, -20.0f, -10.37f}, {5, -10.0f, -18.96f}}};

// The linear gain of each Ratio position re 4:1 (dB): the staircases' first step, -60 dBFS, at four Inputs within
// 0.003 dB of these means.
inline constexpr std::array<float, 11> ratioGainsDb{{
    -0.1006f, -0.1002f, 0.0f, 0.1003f, -0.3004f, -0.0386f, 1.2816f, 1.7017f, 1.7516f, 1.7517f, 1.3517f}};
inline constexpr float kRatioGainBoundDb = 0.01f;

// The amplifier with the gain element out (Ratio None, Input .375, 1 kHz steps of 1 s): the fundamental's gain change
// re -40 dBFS, H2 and H3 (dBc).
struct AmplifierRow { float levelDbfs, gainChangeDb, h2Dbc, h3Dbc; };
inline constexpr std::array<AmplifierRow, 3> amplifier{{
    {-20.0f, -0.08f, -45.3f, -53.3f}, {-8.0f, -0.43f, -36.0f, -38.4f}, {0.0f, -1.43f, -33.3f, -27.6f}}};
inline constexpr float kAmplifierGainBoundDb = 0.05f, kAmplifierHarmonicBoundDb = 0.5f;

// The gain element's own distortion: H2 and H3 (dBc) of settled 5 kHz tones at Input .5, for the ten Ratio
// positions with the element in circuit (2026-12-22). The rows are every 8 dB from -32 dBFS up. A
// harmonic is compared where either side stands over kElementFloorDbc.
struct ElementRow { int ratio; float levelDbfs, h2Dbc, h3Dbc; };
inline constexpr std::array<ElementRow, 50> element{{
    {1, -32.0f, -49.1f, -55.7f}, {1, -24.0f, -48.2f, -51.9f}, {1, -16.0f, -63.5f, -54.8f}, {1, -8.0f, -46.5f, -62.2f},
    {1, 0.0f, -37.9f, -82.5f}, {2, -32.0f, -45.7f, -63.0f}, {2, -24.0f, -47.8f, -51.5f}, {2, -16.0f, -63.4f, -55.2f},
    {2, -8.0f, -46.8f, -59.7f}, {2, 0.0f, -39.7f, -78.7f}, {3, -32.0f, -52.0f, -63.1f}, {3, -24.0f, -46.0f, -50.2f},
    {3, -16.0f, -62.7f, -53.6f}, {3, -8.0f, -46.6f, -60.2f}, {3, 0.0f, -39.1f, -80.5f}, {4, -32.0f, -48.5f, -58.8f},
    {4, -24.0f, -44.3f, -47.9f}, {4, -16.0f, -54.3f, -49.8f}, {4, -8.0f, -46.5f, -59.7f}, {4, 0.0f, -38.2f, -73.9f},
    {5, -32.0f, -47.0f, -58.7f}, {5, -24.0f, -48.0f, -51.8f}, {5, -16.0f, -63.5f, -55.0f}, {5, -8.0f, -46.7f, -60.6f},
    {5, 0.0f, -39.3f, -75.4f}, {6, -32.0f, -52.4f, -63.6f}, {6, -24.0f, -47.1f, -50.7f}, {6, -16.0f, -63.5f, -54.8f},
    {6, -8.0f, -45.9f, -59.8f}, {6, 0.0f, -38.1f, -73.4f}, {7, -32.0f, -70.0f, -77.9f}, {7, -24.0f, -45.0f, -48.4f},
    {7, -16.0f, -63.2f, -51.8f}, {7, -8.0f, -45.0f, -56.7f}, {7, 0.0f, -37.2f, -70.2f}, {8, -32.0f, -72.0f, -76.7f},
    {8, -24.0f, -46.1f, -49.9f}, {8, -16.0f, -60.8f, -52.4f}, {8, -8.0f, -46.1f, -60.1f}, {8, 0.0f, -39.3f, -76.3f},
    {9, -32.0f, -69.1f, -78.7f}, {9, -24.0f, -44.9f, -47.7f}, {9, -16.0f, -61.1f, -50.5f}, {9, -8.0f, -45.1f, -55.3f},
    {9, 0.0f, -37.1f, -65.4f}, {10, -32.0f, -71.8f, -75.5f}, {10, -24.0f, -43.5f, -45.7f},
    {10, -16.0f, -53.2f, -46.8f}, {10, -8.0f, -45.2f, -53.8f}, {10, 0.0f, -36.2f, -64.5f}}};
inline constexpr float kElementBoundDb = 1.0f, kElementFloorDbc = -50.0f;

// The element far over the settled levels: single 2.5 kHz cycles (a cosine under a Gaussian of 0.1 ms) from rest, at
// Input .5, Attack 0 (the slowest) and Release .666, 150 ms apart and in turn up and down at 0.05, 0.25, 0.5, 1, 2 and
// 4 times full scale. Each row is the height of the crests from 0.25 on, per input and re the first of the same sign
// (dB), up before down (2026-12-22).
struct CrestRow { int ratio; std::array<float, 10> crestsDb; };
inline constexpr std::array<CrestRow, 3> elementCrests{{
    {1, {{-1.02f, -0.70f, -2.89f, -2.90f, -6.49f, -6.63f, -10.47f, -11.99f, -14.99f, -18.05f}}},
    {2, {{-1.11f, -0.85f, -3.51f, -3.69f, -7.18f, -7.49f, -11.30f, -12.31f, -15.33f, -18.36f}}},
    {4, {{-1.60f, -1.91f, -4.68f, -4.97f, -8.44f, -9.01f, -12.52f, -13.53f, -16.35f, -19.01f}}}}};
inline constexpr float kElementCrestBoundDb = 1.0f;

// Release from the slow end (gate_burst.py): a 250 ms 2 kHz burst at 0.6 peak over a -40 dBFS bed, Input .5, Attack
// .126, Release 0: the carrier's gain (dB re the bed, 1 ms frames) 2 ms before the burst ends and 50 / 150 / 300 ms
// after it, at 2:1 (1), 4:1 (2), 8:1 (3) and 20:1 (4). The reference never sits deeper than at the burst's end. These
// captures are held out: no fit may read them. (release0.py's 1 kHz bursts, which these rows replace, are fit data.)
struct ReleaseRow { int ratio; float endDb, after50Db, after150Db, after300Db; };
inline constexpr std::array<ReleaseRow, 4> releaseFromSlowEnd{{
    {1, -22.53f, -22.20f, -21.37f, -19.83f}, {2, -23.52f, -23.18f, -22.14f, -20.26f},
    {3, -23.70f, -23.33f, -22.26f, -20.36f}, {4, -23.28f, -22.78f, -21.43f, -19.08f}}};
// The campaign's cell bar: a reading within 1.00 dB of the reference passes.
inline constexpr float kReleaseBoundDb = 1.0f;

// The SC Filter: settled gain with the filter in minus out (dB), -10 dBFS tones, 4:1, Input .5.
struct ScFilterRow { float hz, onMinusOffDb; };
inline constexpr std::array<ScFilterRow, 4> scFilter{{{100.0f, 3.65f}, {300.0f, -0.23f}, {1000.0f, -4.91f}, {4000.0f, -10.03f}}};
// The voice's three-shelf prototype, its gain set through the loop, reads these within 0.09 dB.
inline constexpr float kScFilterBoundDb = 0.15f;
}
