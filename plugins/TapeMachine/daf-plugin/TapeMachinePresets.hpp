// Copyright (C) 2026 Dusk Audio — GNU GPL v3.0 or later (see repository LICENSE).
// Third-party components in the built plugins (DAF — ISC; Dear ImGui — MIT; and
// others) are attributed in plugins/shared-daf/THIRD_PARTY_LICENSES.md.
//
// TapeMachinePresets.hpp — calibrated factory presets mapped onto TapeMachine 2's
// parameters. Each preset captures its deck, speed, tape formula, EQ,
// calibration, head width, drive, and reproduce-EQ settings.
//
// Gain link (Auto Compensation) is ON for every preset: driving the tape via Input
// adds saturation while the linked output gain takes the same amount off again.
// Playback calibration sets the deck's repro level independently of the gain pair.
// Each preset also stores an Output trim for unlinked operation.

#pragma once

#include "TapeMachineParams.hpp"

struct TmPreset
{
    const char* name;
    const char* category;
    int   tapeMachine;   // 0 Swiss (Swiss) / 1 American (American)
    int   tapeSpeed;     // 0 7.5 / 1 15 / 2 30 / 3 3.75 IPS
    int   tapeType;      // 0 456 / 1 GP9 / 2 900 / 3 250
    int   eqStandard;    // 0 NAB / 1 CCIR
    int   calibration;   // 0 +3 / 1 +6 / 2 +7.5 / 3 +9 dB
    int   signalPath;    // 0 Repro / 1 Sync / 2 Input / 3 Thru
    int   headWidth;     // 0 1/4" / 1 1/2" / 2 1"  (American only; ignored on Swiss)
    float inputGain;     // dB — the tape "drive"/colour control
    bool  autoCal;       // auto bias (calibrated) vs the manual bias value below
    float bias;          // % (50 = optimal); used only when autoCal is false
    float highpassFreq, lowpassFreq;
    float wow, flutter, noiseAmount;
    float reproLf, reproLmf, reproHmf, reproHf;  // advanced repro-head 4-band EQ (dB); 0 = neutral (rows may omit -> 0)
    float outTrim;  // per-preset OUTPUT makeup trim (dB), used only with Gain Link off.
                    // Post-tape LINEAR gain: shifts loudness only, transparent to
                    // THD/FR/aliasing. 0 = unity; every row sets it explicitly.
    bool  crosstalk = false;  // American-only adjacent-track bleed toggle, matching the reference
                    // preset's own Crosstalk switch. Omitted (=false) on Swiss presets (that deck
                    // models zero crosstalk) and on American presets whose reference ships it Off;
                    // set true only on American presets whose reference ships Crosstalk On.
    float levelHmfTrim = 0.0f; // hidden above-anchor presence correction data (full-factor dB)
    float levelHfTrim  = 0.0f; // hidden above-anchor top-octave correction data (full-factor dB)
    float lpQ = 0.707f; // lowpass SVF resonance. 0.707 (default) = the historic fixed Butterworth Q;
                    // lo-fi cassette-style presets raise it to model the reference's head-resonance
                    // peak right before the LP cliff (a +/-/+ FR wiggle the 4-band repro EQ cannot make).
    float progHmfTrim = 0.0f; // hidden PROGRAM-BAND above-anchor presence trim (6.3 kHz; Phase C).
    float progHfTrim  = 0.0f; // hidden PROGRAM-BAND above-anchor top-octave trim (11 kHz; Phase C).
                    // Keyed off a 500 Hz low-corner program envelope (NOT the broadband detector),
                    // so they shape sustained-program HF yet stay bypassed on the 1 kHz THD tone =>
                    // byte-identical THD. Both bands cut on presets that read bright and boost on
                    // the ones that read dark; counts are stated so drift is easy to spot.
                    // progHmfTrim nonzero on 7 of 20: Classic Rock Crisp -1, Modern Rock -2,
                    //   Thick Saturation -8, Hip-Hop Punch -8, Old Tape -8, Drum Bus -14,
                    //   Analog Warmth +8.
                    // progHfTrim nonzero on 12 of 20: Bright & Sizzly -3, Nice 456 Master -5,
                    //   Lush Film -5, Bass Bump -6, Classic Rock Crisp -6, Modern Rock -8,
                    //   Thick Saturation -8, Drum Bus -14, Hip-Hop Punch -18, Old Tape -20,
                    //   Vocal Presence +10, Analog Warmth +20.
                    // Sunbaked Cassette carries NEITHER: its 78% over-bias + high cal put the
                    // operating flux below the -12 anchor, so the above-anchor factor is 0 and
                    // the mechanism cannot engage (see the in-table note on that row).
    float reproSubBell = 0.0f; // per-preset repro sub-bell (31 Hz Q2.5, dB), bypassed at 0 dB.
    float progLfTrim = 0.0f; // hidden PROGRAM-BAND deep-sub bloom restore (33 Hz low-shelf, dB; EAR-GREEN).
                    // Adds the reference decks' deep-sub program thickening (measured ref pink-minus-sweep
                    // ~+5 dB @25 Hz @15 IPS) that mine lacked. Keyed off the 500 Hz program envelope =>
                    // neutral on the -12 dBFS sweep/THD tone (byte-identical).
                    // Nonzero on 13 of 20, and NOT speed-derived — it spans every speed, fitted
                    // per preset on program pink: Nice 456 Master +5.0 (30 IPS), Lush Film +5.5,
                    //   Classic Rock Crisp +7, Modern Rock +8, Fat 456 Master +9,
                    //   Bright & Sizzly +15 (7.5 IPS), Hip-Hop Punch +15.5,
                    //   Analog Warmth +15.5 (3.75 IPS), Bass Bump +16.5, Drum Bus +17.5,
                    //   Big 456 Master +18, Thick Saturation +19, Old Tape +20.5 (7.5 IPS).
                    // Zero on: Jazz Vision Master, Clean 900 Master, GP9 Drum Bus, Hi-Fi Shine,
                    //   Jazz Warmth, Vocal Presence, Sunbaked Cassette.
    float playbackTrim = 0.0f; // reference playback level, independent of the Input/Output gain pair
    float sustainPresence = 0.0f, sustainUpperMid = 0.0f, sustainAir = 0.0f; // LF-driven harmonic contour (dB)
};

// Preset field order:
//   name, category, machine, speed, type, eq, cal, path, head,
//   inGain, autoCal, bias, hp, lp, wow, flutter, noise,
//   reproLf, reproLmf, reproHmf, reproHf, outTrim, [crosstalk, levelHmfTrim, levelHfTrim, lpQ, progHmfTrim, progHfTrim, reproSubBell, progLfTrim,
//   playbackTrim, sustainPresence, sustainUpperMid, sustainAir]
// Level and program trims engage above the -12 dBFS calibration anchor. lpQ models
// the resonance before a lo-fi lowpass cutoff. Sustain trims shape upper harmonics
// when LF dominates, leaving the voicing of broadband material to the other EQs.
static constexpr TmPreset kTmPresets[] =
{
    // Input gain controls drive while the reproduce-EQ bands shape the calibrated
    // response. Higher calibration levels saturate more, and drive-linked HF
    // compensation keeps hot presets balanced.
    // ---- American: mixdown / mastering (2-bus glue) --------------------
    { "Big 456 Master", "American Master", 1, 1, 0, 0, 0, 0, 1, 2.7f, true, 50.f, 20.f, 20000.f, 2.f, 1.f, 65.6f, 0.7f, 0.5f, -0.5f, 2.1f, 0.f, true, 0.0f, 0.0f, 0.707f, 0.0f, 0.0f, 0.0f, 18.0f, -0.78f, 0.0f, 0.1f, 0.0f },
    { "Nice 456 Master", "American Master", 1, 2, 0, 0, 0, 0, 1, 2.6f, true, 50.f, 20.f, 20000.f, 1.f, 1.f, 62.1f, 1.1f, 0.4f, -3.f, 0.7f, 0.f, true, 0.0f, 0.0f, 0.707f, 0.0f, -5.0f, 0.0f, 5.0f },
    { "Jazz Vision Master", "American Master", 1, 1, 0, 0, 0, 0, 1, -4.9f, true, 50.f, 20.f, 20000.f, 1.f, 1.f, 29.5f, -0.7f, 1.f, -1.1f, 6.9f, -0.3f, true },
    { "Clean 900 Master", "American Master", 1, 1, 2, 1, 2, 0, 1, -12.f, true, 50.f, 20.f, 20000.f, 1.f, 1.f, 0.f, -2.3f, -0.2f, 4.5f, 4.7f, 0.f },

    // ---- American: colour / character ----------------------------------
    { "Fat 456 Master", "American Color", 1, 1, 0, 0, 0, 1, 1, 2.7f, true, 50.f, 45.f, 20000.f, 3.f, 2.f, 62.0f, 4.0f, 2.8f, 2.f, -0.3f, -0.5f, true, 0.0f, 0.0f, 0.707f, 0.0f, 0.0f, 0.0f, 9.0f, -0.55f, -0.5f, 1.1f, -0.4f },
    { "GP9 Drum Bus", "American Color", 1, 2, 1, 0, 1, 0, 2, 6.8f, true, 50.f, 20.f, 20000.f, 3.f, 2.f, 53.9f, 1.3f, -0.15f, -2.65f, 0.4f, 1.8f, false, 0.0f, -10.0f, 0.707f, 0.0f, 0.0f, 2.2f, 0.0f, 2.35f, -2.9f, 0.5f, -0.7f },
    { "Bass Bump", "American Color", 1, 1, 3, 0, 3, 0, 1, 7.8f, false, 72.f, 20.f, 20000.f, 3.f, 2.f, 87.1f, -0.5f, 0.4f, 0.6f, 1.6f, -1.0f, false, 0.0f, 0.0f, 0.707f, 0.0f, -6.0f, 0.0f, 16.5f, -1.44f, 0.0f, -0.8f, -1.2f },
    { "Bright & Sizzly", "American Color", 1, 0, 1, 0, 0, 0, 0, -10.2f, false, 26.f, 28.f, 19000.f, 5.f, 3.f, 16.7f, -2.1f, -0.32f, 0.49f, 0.12f, -0.7f, false, 0.0f, -3.0f, 0.707f, 0.0f, -3.0f, 0.43f, 15.0f, 0.0f, -0.7f, -0.5f, 0.5f },

    // ---- Swiss: mix / tracking ----------------------------------------
    { "Classic Rock Crisp", "Swiss Mix", 0, 1, 3, 0, 1, 0, 1, 0.0f, true, 50.f, 20.f, 20000.f, 0.f, 0.f, 2.9f, -0.3f, 0.2f, -0.9f, 0.5f, 0.4f, false, 0.0f, 0.0f, 0.707f, -1.0f, -6.0f, 0.0f, 7.0f, 0.38f },
    { "Modern Rock", "Swiss Mix", 0, 1, 0, 0, 1, 0, 1, 5.0f, true, 50.f, 20.f, 20000.f, 0.f, 0.f, 4.5f, -0.2f, 0.2f, -1.f, 1.2f, 0.9f, false, 0.0f, 0.0f, 0.707f, -2.0f, -8.0f, 0.0f, 8.0f, 0.8f, 2.0f, -2.6f, -1.7f },
    { "Drum Bus", "Swiss Mix", 0, 1, 1, 0, 1, 1, 1, 10.9f, false, 62.f, 20.f, 20000.f, 0.f, 0.f, 0.f, -1.7f, 0.4f, -0.4f, 8.7f, 2.53f, false, 0.0f, 0.0f, 0.707f, -14.0f, -14.0f, -0.3f, 17.5f, 1.66f, -8.2f, 1.0f, -1.9f },
    { "Hi-Fi Shine", "Swiss Mix", 0, 2, 1, 0, 1, 0, 1, 5.1f, true, 50.f, 20.f, 20000.f, 0.f, 0.f, 0.f, 0.6f, 0.3f, -0.8f, 5.5f, 0.3f, false, 0.0f, 0.0f, 0.707f, 0.0f, 0.0f, 0.0f, 0.0f, 0.46f, -2.2f, 1.4f, -0.2f },
    { "Lush Film", "Swiss Mix", 0, 1, 2, 0, 0, 1, 1, 3.1f, true, 50.f, 20.f, 20000.f, 0.f, 0.f, 0.f, -1.7f, 0.5f, -0.8f, 1.f, 0.9f, false, 0.0f, 0.0f, 0.707f, 0.0f, -5.0f, 0.0f, 5.5f, 0.95f, 1.3f, -1.4f, -0.7f },
    { "Jazz Warmth", "Swiss Mix", 0, 2, 2, 0, 0, 0, 1, -9.1f, true, 50.f, 20.f, 20000.f, 0.f, 0.f, 0.f, 0.6f, 0.4f, 0.2f, -0.6f, 0.f },

    // ---- Swiss: character / saturation --------------------------------
    { "Thick Saturation", "Swiss Color", 0, 1, 1, 0, 3, 1, 1, 2.2f, false, 40.f, 40.f, 20000.f, 0.f, 0.f, 3.7f, 0.04f, -0.86f, 0.56f, 6.05f, 0.0f, false, -4.0f, -5.0f, 0.707f, -8.0f, -8.0f, 1.96f, 19.0f, 1.2f, -1.1f, -1.7f, -1.8f },
    { "Hip-Hop Punch", "Swiss Color", 0, 1, 1, 0, 2, 1, 1, 6.8f, true, 50.f, 20.f, 20000.f, 0.f, 0.f, 5.9f, -0.1f, 0.5f, -0.6f, 7.8f, 0.f, false, 0.0f, -2.0f, 0.707f, -8.0f, -18.0f, 0.0f, 15.5f, 0.44f, 0.3f, -2.3f, -3.1f },
    { "Vocal Presence", "Swiss Color", 0, 2, 2, 0, 3, 1, 1, 11.8f, false, 64.2f, 28.f, 20000.f, 0.f, 0.f, 0.f, 1.38f, -0.5f, -1.37f, 1.26f, 2.5f, false, 0.0f, -7.0f, 0.707f, 0.0f, 10.0f, 0.0f, 0.0f, 2.92f, -4.0f, 2.0f, 0.5f },

    // ---- Lo-Fi (both decks) -------------------------------------------------
    // Sunbaked's over-bias puts it below the existing above-anchor program trim.
    // Its harmonic contour remains active on bass at that operating point.
    { "Sunbaked Cassette", "Lo-Fi", 1, 3, 2, 0, 0, 0, 0, 10.9f, false, 78.f, 25.f, 9880.f, 18.f, 12.f, 54.7f, -2.36f, -2.28f, -6.54f, -7.86f, -4.6f, true, 0.0f, 0.0f, 1.02f, 0.0f, 0.0f, 0.68f, 0.0f, -4.64f, -7.0f, 12.4f, 6.9f },
    { "Analog Warmth", "Lo-Fi", 1, 3, 3, 0, 3, 0, 0, -12.f, false, 37.3f, 27.3f, 15700.f, 14.f, 10.f, 25.1f, 2.25f, 0.31f, -5.6f, 2.18f, -0.4f, true, -2.0f, -14.0f, 0.962f, 8.0f, 20.0f, 0.58f, 15.5f, -0.8f, -0.3f, -0.7f, 0.5f },
    // Old Tape is Swiss (machine 0); the reference tracking deck has NO wow/flutter, so its
    // W&F is 0/0 by design (2026-07-12 authenticity decision) — loses the old 12/8 lo-fi wobble.
    // Keep the broadband top cut while restoring presence in the harmonics
    // generated by low-frequency material.
    { "Old Tape", "Lo-Fi", 0, 0, 3, 0, 2, 1, 1, 2.5f, false, 42.f, 30.f, 12000.f, 0.f, 0.f, 30.7f, -6.2f, 1.2f, -2.4f, -10.9f, 0.9f, false, 0.0f, 0.0f, 0.707f, -8.0f, -20.0f, 0.0f, 20.5f, 0.88f, 11.6f, 0.5f, 1.9f },
};

static constexpr int kNumTmPresets = (int)(sizeof(kTmPresets) / sizeof(kTmPresets[0]));

// Apply a preset by invoking setter(paramId, value) for each parameter it owns.
// Used by both the plugin (loadProgram) and the UI (preset combo) so the two stay
// in lockstep. Gain link is forced on; Output Gain retains the preset's unlinked
// makeup trim but cannot affect the linked -input inverse. Parameters not listed
// keep their current value.
template <class SetFn>
inline void tmApplyPreset(int idx, SetFn&& set)
{
    if (idx < 0 || idx >= kNumTmPresets) return;
    const TmPreset& p = kTmPresets[idx];
    set(kParamTapeMachine,  (float)p.tapeMachine);
    set(kParamTapeSpeed,    (float)p.tapeSpeed);
    set(kParamTapeType,     (float)p.tapeType);
    set(kParamEqStandard,   (float)p.eqStandard);
    set(kParamCalibration,  (float)p.calibration);
    set(kParamSignalPath,   (float)p.signalPath);
    set(kParamHeadWidth,    (float)p.headWidth);
    // American front-panel toggles. Crosstalk mirrors the reference preset's own switch
    // (p.crosstalk); the Swiss deck models zero crosstalk so its presets leave it Off (moot).
    // W&F/Transformer stay On (the state the American tuning captured).
    set(kParamCrosstalk,    p.crosstalk ? 1.0f : 0.0f);
    set(kParamWowFlutterOn, 1.0f);
    set(kParamTransformer,  1.0f);
    set(kParamInputGain,    p.inputGain);
    set(kParamOutputGain,   p.outTrim);                 // retained for unlinked operation
    set(kParamAutoComp,     1.0f);                      // gain link on (exact -input inverse)
    set(kParamAutoCal,      p.autoCal ? 1.f : 0.f);
    set(kParamBias,         p.bias);
    set(kParamHighpassFreq, p.highpassFreq);
    set(kParamLowpassFreq,  p.lowpassFreq);
    set(kParamWow,          p.wow);
    set(kParamFlutter,      p.flutter);
    set(kParamNoiseAmount,  p.noiseAmount);
    // Sync the noise on/off toggle to the preset: a preset with noise must activate it
    // regardless of the user's previous state; zero amount disables it.
    set(kParamNoiseEnabled, p.noiseAmount > 0.0f ? 1.0f : 0.0f);
    set(kParamReproLF,      p.reproLf);
    set(kParamReproLMF,     p.reproLmf);
    set(kParamReproHMF,     p.reproHmf);
    set(kParamReproHF,      p.reproHf);
    set(kParamLevelHmfTrim, p.levelHmfTrim);
    set(kParamLevelHfTrim,  p.levelHfTrim);
    set(kParamLpQ,          p.lpQ);
    set(kParamProgHmfTrim,  p.progHmfTrim);
    set(kParamProgHfTrim,   p.progHfTrim);
    set(kParamProgLfTrim,   p.progLfTrim);
    set(kParamReproSubBell, p.reproSubBell);
    set(kParamPlaybackTrim, p.playbackTrim);
    set(kParamSustainPresence, p.sustainPresence);
    set(kParamSustainUpperMid, p.sustainUpperMid);
    set(kParamSustainAir, p.sustainAir);
}
