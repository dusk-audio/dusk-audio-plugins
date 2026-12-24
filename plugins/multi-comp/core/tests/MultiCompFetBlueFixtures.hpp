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

// The timing of two Ratio buttons pressed together (2026-12-22), for the pairs from 4:1+8:1 (6) up: a 2 kHz programme
// (level in dBFS and seconds; -300 is silence) of a 120 ms and a 20 ms hit, a 0.5 s hold and a rhythm over a -40 dBFS
// bed, then 2 s and 0.5 s out of silence. Rows are the carrier's gain (dB re the bed, 1 ms frames) at pairFramesMs: the
// first hit's end and 50 / 150 / 300 ms behind it, 100 ms behind the short hit, 50 ms behind the hold, the rhythm's
// last hit, 50 ms and 1.9 s into the tone out of silence, and the last tone. No fit has read this capture.
struct PairSegment { float levelDbfs, seconds; };
inline constexpr std::array<PairSegment, 24> pairProgramme{{
    {-300.0f, 0.5f}, {-40.0f, 0.4f}, {-6.0f, 0.12f}, {-40.0f, 1.0f}, {-4.0f, 0.02f}, {-40.0f, 0.8f}, {-12.0f, 0.5f},
    {-40.0f, 0.8f}, {-8.0f, 0.08f}, {-40.0f, 0.12f}, {-8.0f, 0.08f}, {-40.0f, 0.12f}, {-8.0f, 0.08f}, {-40.0f, 0.12f},
    {-8.0f, 0.08f}, {-40.0f, 0.12f}, {-8.0f, 0.08f}, {-40.0f, 0.12f}, {-40.0f, 0.5f}, {-300.0f, 1.0f}, {-10.0f, 2.0f},
    {-300.0f, 0.3f}, {-20.0f, 0.5f}, {-300.0f, 0.5f}}};
inline constexpr std::array<size_t, 10> pairFramesMs{{1018, 1070, 1170, 1320, 2140, 3390, 5018, 6690, 8540, 9390}};
struct PairKnobs { float input, attack, release; };
inline constexpr std::array<PairKnobs, 4> pairKnobs{{
    {0.4375f, 0.35f, 0.35f}, {0.5f, 0.7f, 0.8f}, {0.5625f, 0.126f, 0.0f}, {0.4375f, 0.0f, 0.6f}}};
struct PairRow { int ratio, knobs; std::array<float, 10> gainsDb; };
inline constexpr std::array<PairRow, 20> pairTiming{{
    {6, 0, {{-20.65f, -20.10f, -18.06f, -14.15f, -20.79f, -14.65f, -19.61f, -16.88f, -17.88f, -8.89f}}},
    {6, 1, {{-22.64f, -13.36f, -4.20f, -0.21f, -6.80f, -11.26f, -21.74f, -18.31f, -20.18f, -11.21f}}},
    {6, 2, {{-29.20f, -29.35f, -28.17f, -24.68f, -28.52f, -21.75f, -26.74f, -24.11f, -24.63f, -15.69f}}},
    {6, 3, {{-18.76f, -16.60f, -12.38f, -7.07f, -14.47f, -11.98f, -18.01f, -14.90f, -16.59f, -8.02f}}},
    {7, 0, {{-33.54f, -33.59f, -28.31f, -15.22f, -23.34f, -12.00f, -19.36f, -20.84f, -17.49f, -8.07f}}},
    {7, 1, {{-23.49f, -5.65f, 0.0f, 0.0f, -0.07f, -3.49f, -22.07f, -19.03f, -20.30f, -10.99f}}},
    {7, 2, {{-45.87f, -47.91f, -45.81f, -36.41f, -30.31f, -19.67f, -26.77f, -28.57f, -24.85f, -15.13f}}},
    {7, 3, {{-22.21f, -17.61f, -7.49f, -0.05f, -15.77f, -8.89f, -18.43f, -18.02f, -16.58f, -8.09f}}},
    {8, 0, {{-19.55f, -18.90f, -16.51f, -11.98f, -19.57f, -13.82f, -19.07f, -15.83f, -17.39f, -8.51f}}},
    {8, 1, {{-21.48f, -10.86f, -1.50f, 0.0f, -3.73f, -9.28f, -20.92f, -17.03f, -19.50f, -10.65f}}},
    {8, 2, {{-27.31f, -27.20f, -25.68f, -21.86f, -27.55f, -20.96f, -26.01f, -23.05f, -24.28f, -15.16f}}},
    {8, 3, {{-18.07f, -15.46f, -10.49f, -4.57f, -13.11f, -11.14f, -17.33f, -13.96f, -15.72f, -7.30f}}},
    {9, 0, {{-42.57f, -42.87f, -35.03f, -14.98f, -24.36f, -10.17f, -19.05f, -23.96f, -17.21f, -7.81f}}},
    {9, 1, {{-22.76f, -1.31f, 0.0f, 0.0f, 0.0f, -0.32f, -21.45f, -17.94f, -19.82f, -10.63f}}},
    {9, 2, {{-46.01f, -46.93f, -41.90f, -27.26f, -32.66f, -17.96f, -26.35f, -31.74f, -24.55f, -14.88f}}},
    {9, 3, {{-22.34f, -15.81f, -3.11f, 0.0f, -16.08f, -5.91f, -17.49f, -18.45f, -15.40f, -7.25f}}},
    {10, 0, {{-34.69f, -33.40f, -22.71f, -2.31f, -21.49f, -6.73f, -17.31f, -21.98f, -15.51f, -6.20f}}},
    {10, 1, {{-20.63f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, -19.44f, -15.02f, -18.01f, -8.82f}}},
    {10, 2, {{-38.76f, -38.33f, -31.12f, -13.05f, -30.72f, -14.98f, -24.65f, -29.61f, -22.82f, -13.28f}}},
    {10, 3, {{-18.20f, -8.70f, 0.0f, 0.0f, -9.43f, -2.02f, -15.20f, -16.12f, -13.47f, -5.42f}}}}};
// The campaign's cell bar, on the rms of a row.
inline constexpr float kPairBoundDb = 1.0f;

// The SC Filter: settled gain with the filter in minus out (dB), -10 dBFS tones, 4:1, Input .5.
struct ScFilterRow { float hz, onMinusOffDb; };
inline constexpr std::array<ScFilterRow, 4> scFilter{{{100.0f, 3.65f}, {300.0f, -0.23f}, {1000.0f, -4.91f}, {4000.0f, -10.03f}}};
// The voice's three-shelf prototype, its gain set through the loop, reads these within 0.09 dB.
inline constexpr float kScFilterBoundDb = 0.15f;

// How the detector starts: the gain (dB) this many ms into a one-sided ramp from rest to 0.2 of full scale, held 3 ms,
// at Input .5, Output .6259, Attack .5 and Release 1. Ratio positions of FET BLACK (4:1, 20:1, All) and FET BLUE (20:1,
// 2:1+8:1, 4:1+20:1, 2:1+20:1).
inline constexpr std::array<float, 8> onsetMs{{0.5f, 0.75f, 1.0f, 1.25f, 1.5f, 2.0f, 3.0f, 4.5f}};
struct OnsetRow { bool blue; int ratio, riseMs; std::array<float, 8> gainDb; };
inline constexpr std::array<OnsetRow, 14> onsets{{
    {false, 0, 2, {{16.24f, 13.74f, 11.14f, 8.82f, 6.82f, 3.65f, 0.46f, -1.25f}}},
    {false, 0, 4, {{17.46f, 16.43f, 14.86f, 13.13f, 11.46f, 8.54f, 4.21f, -0.12f}}},
    {false, 3, 2, {{16.39f, 12.92f, 9.99f, 7.69f, 5.84f, 2.93f, 1.56f, 0.59f}}},
    {false, 3, 4, {{17.73f, 17.41f, 15.58f, 13.51f, 11.70f, 8.79f, 4.62f, 0.78f}}},
    {false, 4, 2, {{19.00f, 16.55f, 12.51f, 9.51f, 7.15f, 3.60f, 0.61f, -0.72f}}},
    {false, 4, 4, {{19.01f, 18.91f, 18.42f, 15.43f, 13.06f, 9.49f, 4.69f, 0.01f}}},
    {true, 4, 2, {{7.49f, 5.20f, 2.65f, 0.42f, -1.48f, -4.34f, -5.73f, -6.04f}}},
    {true, 4, 4, {{7.63f, 7.57f, 7.19f, 5.67f, 4.15f, 1.43f, -2.53f, -5.84f}}},
    {true, 8, 2, {{9.68f, 8.68f, 5.66f, 3.26f, 1.35f, -1.70f, -3.70f, -4.23f}}},
    {true, 8, 4, {{9.68f, 9.63f, 9.57f, 8.31f, 6.55f, 3.62f, -0.28f, -3.78f}}},
    {true, 9, 2, {{9.68f, 9.62f, 7.32f, 4.11f, 1.79f, -1.79f, -4.58f, -5.50f}}},
    {true, 9, 4, {{9.68f, 9.63f, 9.57f, 9.51f, 7.66f, 4.02f, -0.63f, -4.71f}}},
    {true, 10, 2, {{9.28f, 9.22f, 9.14f, 6.41f, 3.90f, 0.50f, -2.05f, -2.78f}}},
    {true, 10, 4, {{9.28f, 9.23f, 9.17f, 9.11f, 9.05f, 6.31f, 1.73f, -2.14f}}}}};

// A hit on a button pair with ATTACK at its slow stop: flat pulses from rest at Input .7 and Release .8, 48 samples up,
// 240 level and 192 down with raised cosines, up and down in turn, -39 to 0 dBFS in steps of 3 dB, .51 s apart. The gain
// (dB re sample 168 of the first) at these samples of each: the element bends the first of them and the reduction sets
// in under it.
inline constexpr std::array<int, 5> pairHitSamples{{24, 60, 120, 240, 320}};
struct PairHitRow { int ratio; float levelDbfs; bool negative; std::array<float, 5> gainsDb; };
inline constexpr std::array<PairHitRow, 30> pairHits{{
    {6, -12.0f, false, {{0.61f, -7.65f, -12.02f, -17.05f, -19.71f}}},
    {6, -12.0f, true, {{0.90f, -7.47f, -12.45f, -17.89f, -20.58f}}},
    {6, -6.0f, false, {{-3.06f, -12.04f, -16.55f, -21.95f, -24.89f}}},
    {6, -6.0f, true, {{-3.07f, -12.42f, -17.52f, -23.28f, -26.01f}}},
    {6, 0.0f, false, {{-8.24f, -16.31f, -21.33f, -26.92f, -29.98f}}},
    {6, 0.0f, true, {{-9.08f, -17.36f, -22.96f, -28.72f, -31.47f}}},
    {7, -12.0f, false, {{-0.48f, -9.02f, -12.95f, -17.70f, -20.30f}}},
    {7, -12.0f, true, {{-1.35f, -8.95f, -13.39f, -18.56f, -21.13f}}},
    {7, -6.0f, false, {{-4.74f, -13.74f, -17.51f, -22.63f, -25.51f}}},
    {7, -6.0f, true, {{-7.31f, -14.14f, -18.61f, -24.11f, -26.50f}}},
    {7, 0.0f, false, {{-10.64f, -17.98f, -22.31f, -27.71f, -30.72f}}},
    {7, 0.0f, true, {{-13.38f, -19.72f, -24.18f, -29.77f, -32.48f}}},
    {8, -12.0f, false, {{0.74f, -7.20f, -11.93f, -16.78f, -19.23f}}},
    {8, -12.0f, true, {{1.08f, -7.08f, -12.34f, -17.53f, -20.12f}}},
    {8, -6.0f, false, {{-1.00f, -11.91f, -16.58f, -21.75f, -24.31f}}},
    {8, -6.0f, true, {{-2.49f, -12.25f, -17.49f, -22.89f, -25.46f}}},
    {8, 0.0f, false, {{-7.17f, -16.32f, -21.35f, -26.68f, -29.39f}}},
    {8, 0.0f, true, {{-8.57f, -17.34f, -22.93f, -28.33f, -30.85f}}},
    {9, -12.0f, false, {{-0.33f, -8.14f, -12.53f, -17.21f, -19.63f}}},
    {9, -12.0f, true, {{-0.92f, -8.07f, -12.92f, -17.96f, -20.47f}}},
    {9, -6.0f, false, {{-4.32f, -13.32f, -17.23f, -22.15f, -24.82f}}},
    {9, -6.0f, true, {{-6.88f, -13.69f, -18.33f, -23.56f, -26.07f}}},
    {9, 0.0f, false, {{-10.26f, -17.73f, -22.08f, -27.19f, -30.00f}}},
    {9, 0.0f, true, {{-12.94f, -19.28f, -23.93f, -29.26f, -31.69f}}},
    {10, -12.0f, false, {{-0.57f, -5.05f, -11.12f, -15.27f, -17.25f}}},
    {10, -12.0f, true, {{-1.60f, -7.81f, -11.33f, -15.86f, -17.88f}}},
    {10, -6.0f, false, {{-4.99f, -12.44f, -15.92f, -20.16f, -22.32f}}},
    {10, -6.0f, true, {{-7.55f, -13.86f, -16.88f, -21.42f, -23.59f}}},
    {10, 0.0f, false, {{-10.94f, -17.05f, -20.72f, -25.33f, -27.34f}}},
    {10, 0.0f, true, {{-13.46f, -19.91f, -22.41f, -27.10f, -29.28f}}}}};
inline constexpr float kPairHitBoundDb = 0.2f;
}
