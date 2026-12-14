// Copyright (C) 2026 Dusk Audio — GNU GPL v3.0 or later (see repository LICENSE).
// Third-party components in the built plugins (DAF — ISC; Dear ImGui — MIT; and
// others) are attributed in plugins/shared-daf/THIRD_PARTY_LICENSES.md.
//
// MultiQUI.cpp — Dear ImGui UI for Multi-Q 2.
//
// Multi-Q's "British" EQ character routes through the SAME FourKEQDSP core as the
// standalone 4K EQ 2, so its British-mode UI is a carbon copy of FourKEQUI: a
// full-width response graph over six console channel-strip columns
// (FILTERS | LF | LMF | HMF | HF | MASTER) with per-band colour coding, INPUT/
// OUTPUT edge meters, preset + oversample selectors, a Brown/Black voicing
// toggle and Hide Graph — all remapped from FourKEQ's kParamId to Multi-Q's
// kParamBritish* indices. An EQ Type character selector (Digital/Match/British/
// Tube) lives in the header and switches between the four fully-drawn skins:
// Digital (8-band curve editor + strips + detail panel), Match (spectrum-learn
// overlays + LEARN & MATCH panel), British (this console) and Tube (passive tube program EQ).
//
// The default window fits the 960x680 face. Host-supplied sizes scale it uniformly.

#include "DafUI.hpp"
#include "DuskRestingEditor.hpp"
#include "MultiQParams.hpp"
#include "MultiQVersion.hpp"
#include "MultiQProgramPresets.hpp"  // Digital factory presets (header dropdown)
#include "MultiQAccess.hpp"   // same-process meter/analyzer bridge (weak accessors)
#include "FourKEQDSP.hpp"
#include "MultiQFilters.hpp"  // amb:: analog-matched designers + MqBiquadCoeffs (Digital curve)
#include "MultiQTube.hpp"     // Tube curve: the audio path's own networks
#include "MultiQTubeTransfer.hpp"   // Tube -> Digital bands

#include "DearImGui/imgui_internal.h"  // gradient shading on the Tube control meshes
#include "DuskKnobRing.hpp"
#include "DuskImGuiFont.hpp"
#include "DuskImGuiTextInput.hpp"
#include "DuskImGuiWidgets.hpp"
#include "PatreonBackersDaf.hpp"
#include "util/CrashLog.hpp"

#include <cmath>
#include <complex>
#include <string>
#include <cctype>
#include <limits>
#include <vector>
#include <algorithm>

START_NAMESPACE_DAF

namespace
{
    constexpr float kDesignW = DAF_UI_DEFAULT_WIDTH;
    constexpr float kDesignH = DAF_UI_DEFAULT_HEIGHT; // graph shown
    constexpr float kMinScale = 0.6f;
    constexpr uint kMinWidth = static_cast<uint>(kDesignW * kMinScale + 0.5f);
    constexpr uint kMinHeight = static_cast<uint>(kDesignH * kMinScale + 0.5f);
    constexpr float kBritishCollapsedH = 556.0f;   // British graph band removed
    constexpr float kFMin = 20.0f, kFMax = 20000.0f;

    // graph + meter rects
    constexpr float GX0 = 9, GY0 = 98, GX1 = 951, GY1 = 214; // outer frame lines up with IN/OUT meter outer edges
    constexpr float INX0 = 8,   INX1 = 34,  MET_Y0 = 246, MET_Y1 = 656;
    constexpr float MET_LBL_Y = 228;  // INPUT/OUTPUT caption, inside the control band
    constexpr float OUTX0 = 926, OUTX1 = 952;
    // column dividers
    constexpr float COL[7] = { 40, 186, 331, 477, 622, 768, 920 };

    // Multi-Comp 2's rack header materials and mode-tab dimensions.
    namespace headerTheme
    {
        constexpr ImU32 ink = IM_COL32(232, 234, 238, 255);
        constexpr ImU32 dim = IM_COL32(162, 168, 180, 255);
        constexpr ImU32 well = IM_COL32(24, 25, 29, 255);
        constexpr ImU32 raised = IM_COL32(43, 46, 54, 255);
        constexpr ImU32 edge = IM_COL32(75, 79, 90, 255);
        constexpr ImU32 green = IM_COL32(76, 103, 48, 255);
        constexpr ImU32 greenDark = IM_COL32(39, 57, 24, 255);
        constexpr ImU32 greenEdge = IM_COL32(103, 132, 75, 255);
        // BYPASSED: lit red, a warning that the whole rack is out (green means engaged).
        constexpr ImU32 red = IM_COL32(150, 60, 48, 255);
        constexpr ImU32 redEdge = IM_COL32(190, 96, 80, 255);
        // The header band, its lit top bevel (falling off to the right and down), and the
        // nameplate's black face and rim.
        constexpr ImU32 band = IM_COL32(14, 14, 15, 255);
        constexpr ImU32 bevelTopLeft = IM_COL32(205, 203, 197, 255);
        constexpr ImU32 bevelTopRight = IM_COL32(155, 154, 151, 255);
        constexpr ImU32 bevelBottomRight = IM_COL32(91, 91, 91, 255);
        constexpr ImU32 bevelBottomLeft = IM_COL32(118, 118, 116, 255);
        constexpr ImU32 nameplateTopLeft = IM_COL32(37, 37, 38, 255);
        constexpr ImU32 nameplateTopRight = IM_COL32(29, 29, 30, 255);
        constexpr ImU32 nameplateBottomRight = IM_COL32(16, 16, 17, 255);
        constexpr ImU32 nameplateBottomLeft = IM_COL32(19, 19, 20, 255);
        constexpr ImU32 nameplateRim = IM_COL32(185, 184, 180, 220);
        // ImGui's own navigation cursor, hidden on controls that draw their own focus mark.
        constexpr ImU32 noNavCursor = IM_COL32(0, 0, 0, 0);
        // Header type: the mode tabs, every button and menu, and the version, one size (design px).
        constexpr float textSize = 16.f;
        constexpr float tabWidth = 92.f, tabGap = 4.f, rowTop = 48.f, rowBottom = 74.f;
    }

    // band face colours
    constexpr ImU32 C_LF_BROWN  = IM_COL32(96, 56, 48, 255);   // British LF maroon knob
    constexpr ImU32 C_LMF_BLUE  = IM_COL32(56, 100, 156, 255); // British LMF blue knob
    constexpr ImU32 C_HMF_GREEN = IM_COL32(58, 108, 58, 255);  // British HMF green knob
    constexpr ImU32 C_HF_RED    = IM_COL32(158, 52, 46, 255);  // British HF red knob

    // Master-knob tick rings (continuous knobs: value + label per tick).
    constexpr float  MK_GAIN_V[]  = { -12.f, -6.f, 0.f, 6.f, 12.f };
    const     char*  MK_GAIN_L[]  = { "12", "6", "0", "6", "12" };
    constexpr float  MK_DRIVE_V[] = { 0.f, 25.f, 50.f, 75.f, 100.f };
    const     char*  MK_DRIVE_L[] = { "0", "25", "50", "75", "100" };

    constexpr ImU32 kPanel   = IM_COL32(34, 34, 37, 255);
    constexpr ImU32 kAmber   = IM_COL32(150, 96, 32, 255);
    constexpr ImU32 kGreenBtn = IM_COL32(48, 108, 56, 255);

    const int   kGridF[]  = { 20, 50, 100, 200, 500, 1000, 2000, 5000, 10000, 20000 };
    const char* kGridFL[] = { "20", "50", "100", "200", "500", "1k", "2k", "5k", "10k", "20k" };

    // ---- FourKEQ kParamId -> Multi-Q MqParamId remap ------------------------
    // The ported drawing code addresses parameters by these short FourKEQ names;
    // here they alias Multi-Q's British-block (and a few global) indices, so the
    // body of the console UI is a verbatim copy of FourKEQUI.
    constexpr uint32_t kHpfFreq       = kParamBritishHpfFreq;
    constexpr uint32_t kHpfEnabled    = kParamBritishHpfEnabled;
    constexpr uint32_t kLpfFreq       = kParamBritishLpfFreq;
    constexpr uint32_t kLpfEnabled    = kParamBritishLpfEnabled;
    constexpr uint32_t kLfGain        = kParamBritishLfGain;
    constexpr uint32_t kLfFreq        = kParamBritishLfFreq;
    constexpr uint32_t kLfBell        = kParamBritishLfBell;
    constexpr uint32_t kLmGain        = kParamBritishLmGain;
    constexpr uint32_t kLmFreq        = kParamBritishLmFreq;
    constexpr uint32_t kLmQ           = kParamBritishLmQ;
    constexpr uint32_t kHmGain        = kParamBritishHmGain;
    constexpr uint32_t kHmFreq        = kParamBritishHmFreq;
    constexpr uint32_t kHmQ           = kParamBritishHmQ;
    constexpr uint32_t kHfGain        = kParamBritishHfGain;
    constexpr uint32_t kHfFreq        = kParamBritishHfFreq;
    constexpr uint32_t kHfBell        = kParamBritishHfBell;
    constexpr uint32_t kEqType        = kParamBritishMode;      // Brown(0)/Black(1) voicing
    constexpr uint32_t kBypass        = kParamBypass;
    constexpr uint32_t kInputGain     = kParamBritishInputGain;
    constexpr uint32_t kOutputGain    = kParamBritishOutputGain;
    constexpr uint32_t kSaturation    = kParamBritishSaturation;
    constexpr uint32_t kOversampling  = kParamHqEnabled;        // 0=Off,1=2x,2=4x
    constexpr uint32_t kSpectrumPrePost = kParamAnalyzerPrePost;
    constexpr uint32_t kAutoGain      = kParamAutoGainEnabled;
    // NOTE: FourKEQ's kMsMode (M/S) has no clean Multi-Q equivalent — Multi-Q's
    // processing_mode is a 5-way choice (Stereo/L/R/Mid/Side), not a boolean, so
    // wiring a M/S toggle onto it would corrupt its semantics. The M/S toggle is
    // OMITTED (see drawColumns MASTER section).
    // NOTE: kShowGraph is a UI-local bool (Multi-Q has no persisted show-graph param).
    // Meters, pre/post analyzer rings, per-band dyn gain and limiter GR are read
    // live from the DSP through the MultiQAccess.hpp weak-symbol bridge.

    inline float mqDef(uint32_t p) { return kMqParams[p].def; }

    // British factory presets now come from the shared, generated Multi-Q table
    // (mqprog::kBritishPrograms in MultiQProgramPresets.hpp) — the same sparse
    // (paramIndex,value) rows the DAF shell exposes as host programs. The old
    // hand-rolled 4K-EQ list has been retired so the dropdown, the host programs
    // and MultiQPresets.h all stay in lockstep.

    // Character selector (EQ Type: Digital / Match / British / Tube).
    const char* kCharLabels[4] = { "DIGITAL", "MATCH", "BRITISH", "TUBE" };
    constexpr int kBritishModeIndex = 2; // kMqParams eq_type: 0 Digital,1 Match,2 British,3 Tube
    constexpr int kDigitalModeIndex = 0;
    constexpr int kMatchModeIndex   = 1;
    constexpr int kTubeModeIndex    = 3;

    //========================================================================
    // Digital curve-editor constants
    //========================================================================
    // Per-band colours ported from JUCE EQBand.h BandColors (band 0..7 ==
    // JUCE band 1..8). HPF red / LowShelf orange / 4x parametric / HighShelf
    // purple / LPF pink.
    constexpr ImU32 kDigitalBandCol[8] = {
        IM_COL32(0xff, 0x55, 0x55, 255), // 0 HPF   red
        IM_COL32(0xff, 0xaa, 0x00, 255), // 1 LowSh  orange
        IM_COL32(0xff, 0xee, 0x00, 255), // 2 Para   yellow
        IM_COL32(0x88, 0xee, 0x44, 255), // 3 Para   lime
        IM_COL32(0x00, 0xcc, 0xff, 255), // 4 Para   cyan
        IM_COL32(0x55, 0x88, 0xff, 255), // 5 Para   blue
        IM_COL32(0xaa, 0x66, 0xff, 255), // 6 HighSh purple
        IM_COL32(0xff, 0x66, 0xcc, 255), // 7 LPF    pink
    };
    // Band names EXACTLY as the JUCE original (EQBand.h kBandConfigs .name).
    const char* kDigitalBandShort[8] = { "HPF", "Low Shelf", "Low", "Low Mid", "Mid", "High Mid", "High Shelf", "LPF" };

    // Digital response plot rect + one-row band strip + bottom detail panel
    // (design coords). Graph ~top 45%, strips one row, detail panel bottom ~27%.
    // IN/OUT meters flank the graph (thin vertical strips just inside the chassis
    // margins); strips + detail span nearly full width (edge-to-edge cells).
    // NB: DGY0 sits below the Digital second toolbar row (y 90..116); the graph top
    // was lowered from 104 to 120 to seat that row cleanly under the header.
    constexpr float DGX0 = 44.f, DGY0 = 92.f, DGX1 = 916.f, DGY1 = 500.f;
    constexpr float DINX0 = 8.f, DINX1 = 34.f, DOUTX0 = 922.f, DOUTX1 = 948.f;  // 26 wide (JUCE meterWidth 28 × 960/1050)
    // Section heights matched to the JUCE build (MultiQEditor.cpp:1281-1331, scaled
    // to the 680 design): graph fills to 500, band strip 56 px, detail panel ~118 px.
    constexpr float DSTRIP_Y0 = 505.f, DSTRIP_Y1 = 558.f, DSTRIP_X0 = 10.f, DSTRIP_X1 = 950.f;
    constexpr float DPX0 = 10.f, DPY0 = 560.f, DPX1 = 950.f, DPY1 = 678.f;

    // Butterworth per-stage Q tables (inlined from core ButterworthQ so the UI
    // graph matches the DSP edge-filter cascade exactly, without pulling in the
    // core header's clashing symbols).
    constexpr float kButterQ = 0.7071067811865476f;
    constexpr float kBq2[]  = { 0.7071f };
    constexpr float kBq4[]  = { 0.5412f, 1.3066f };
    constexpr float kBq6[]  = { 0.5176f, 0.7071f, 1.9319f };
    constexpr float kBq8[]  = { 0.5098f, 0.6013f, 0.9000f, 2.5629f };
    constexpr float kBq12[] = { 0.5024f, 0.5412f, 0.6313f, 0.7071f, 1.0000f, 1.9319f };
    constexpr float kBq16[] = { 0.5006f, 0.5176f, 0.5612f, 0.6013f, 0.7071f, 0.9000f, 1.3066f, 2.5629f };
    inline float butterStageQ(int totalSecondOrder, int stageIdx, float userQ)
    {
        const float* q = nullptr;
        switch (totalSecondOrder)
        {
            case 1: q = kBq2;  break; case 2: q = kBq4;  break; case 3: q = kBq6;  break;
            case 4: q = kBq8;  break; case 6: q = kBq12; break; case 8: q = kBq16; break;
            default: return userQ;
        }
        if (stageIdx < 0 || stageIdx >= totalSecondOrder) return userQ;
        return q[stageIdx] * (userQ / kButterQ);
    }
    // slope choice index -> cascade shape (stages, secondOrderStages, firstStageFirstOrder)
    inline void slopeToCascade(int slope, int& stages, int& secondOrder, bool& firstFirst)
    {
        switch (slope)
        {
            case 0: stages = 1; firstFirst = true;  secondOrder = 0; break; // 6
            case 1: stages = 1; firstFirst = false; secondOrder = 1; break; // 12
            case 2: stages = 2; firstFirst = true;  secondOrder = 1; break; // 18
            case 3: stages = 2; firstFirst = false; secondOrder = 2; break; // 24
            case 4: stages = 3; firstFirst = false; secondOrder = 3; break; // 36
            case 5: stages = 4; firstFirst = false; secondOrder = 4; break; // 48
            case 6: stages = 6; firstFirst = false; secondOrder = 6; break; // 72
            default:stages = 8; firstFirst = false; secondOrder = 8; break; // 96
        }
    }

    // Both modules share the program EQ's grey-green enamel and cream silkscreen. The red
    // pilot on the program EQ shows whether the plug-in is processing audio; the mid-range
    // EQ's, whether that unit is powered.
    namespace tubeTheme
    {
        // faceplates
        constexpr ImU32 plate        = IM_COL32(73, 86, 88, 255);
        constexpr ImU32 plateRim     = IM_COL32(40, 48, 50, 255);    // plate outline
        constexpr ImU32 plateBevel   = IM_COL32(104, 118, 121, 255); // the lit top edge
        constexpr ImU32 rackEar      = IM_COL32(26, 26, 25, 255);    // rack-ear slots
        // the enamel's sheen: lit at the top left, falling into shade at the bottom right
        constexpr ImU32 sheenTopLeft     = IM_COL32(231, 228, 203, 17);
        constexpr ImU32 sheenTopRight    = IM_COL32(231, 228, 203, 4);
        constexpr ImU32 sheenBottomRight = IM_COL32(0, 0, 0, 31);
        constexpr ImU32 sheenBottomLeft  = IM_COL32(0, 0, 0, 12);
        constexpr ImU32 screwHead    = IM_COL32(150, 153, 152, 255);
        constexpr ImU32 screwShade   = IM_COL32(84, 88, 88, 255);
        constexpr ImU32 screwSlot    = IM_COL32(44, 46, 46, 255);
        // silkscreen
        constexpr ImU32 legend       = IM_COL32(237, 232, 207, 255); // legends, scales, nameplates
        constexpr ImU32 legendDim    = IM_COL32(188, 190, 179, 255); // on a unit that is out
        // controls
        constexpr ImU32 knobBody     = IM_COL32(16, 16, 17, 255);    // knob skirt, lever bar
        constexpr ImU32 knobFlute    = IM_COL32(46, 46, 49, 255);    // fluted grip, lever top
        constexpr ImU32 bakeliteLight = IM_COL32(104, 101, 91, 255);
        constexpr ImU32 bakeliteDark  = IM_COL32(12, 12, 13, 255);
        constexpr ImU32 capLight      = IM_COL32(63, 61, 55, 255);
        constexpr ImU32 chromeLight   = IM_COL32(228, 226, 210, 255);
        constexpr ImU32 rubyLight     = IM_COL32(255, 111, 94, 255);
        constexpr ImU32 rubyShade     = IM_COL32(102, 9, 12, 255);
        constexpr ImU32 knobCap      = IM_COL32(25, 25, 27, 255);
        constexpr ImU32 knobSheen    = IM_COL32(255, 255, 255, 30);
        constexpr ImU32 knobShadow   = IM_COL32(0, 0, 0, 80);        // cast down and right
        constexpr ImU32 knobPenumbra = IM_COL32(0, 0, 0, 18);        // the soft rings round it
        constexpr ImU32 pointer      = IM_COL32(236, 232, 220, 255); // white line at the value
        constexpr ImU32 chrome       = IM_COL32(205, 207, 210, 255); // toggle lever and nut
        constexpr ImU32 chromeShade  = IM_COL32(106, 109, 113, 255);
        constexpr ImU32 hover        = IM_COL32(236, 232, 220, 110); // ring round a hovered toggle
        constexpr ImU32 focus        = IM_COL32(237, 232, 207, 255); // and round a keyboard-focused one
        constexpr ImU32 lampLit      = IM_COL32(232, 38, 34, 255);   // pilot lamp: unit on
        constexpr ImU32 lampHot      = IM_COL32(255, 190, 180, 255); // its bright core
        constexpr ImU32 lampGlow     = IM_COL32(232, 38, 34, 56);
        constexpr ImU32 lampDark     = IM_COL32(72, 28, 26, 255);    // unit off
        // this plug-in's own trims, on a plain strip: not part of the units
        constexpr ImU32 strip        = IM_COL32(34, 36, 38, 255);
        constexpr ImU32 stripRim     = IM_COL32(56, 60, 62, 255);
        constexpr ImU32 stripText    = IM_COL32(196, 198, 200, 255);
        // response plot
        constexpr ImU32 plotFrame    = IM_COL32(52, 62, 65, 255);
        constexpr ImU32 plotGround   = IM_COL32(16, 20, 22, 255);
        constexpr ImU32 plotGridFreq = IM_COL32(38, 46, 49, 255);
        constexpr ImU32 plotGridDb   = IM_COL32(34, 41, 44, 255);
        constexpr ImU32 plotZero     = IM_COL32(68, 81, 84, 255);
        constexpr ImU32 plotFreqText = IM_COL32(140, 150, 150, 255);
        constexpr ImU32 plotDbText   = IM_COL32(160, 168, 166, 255);
        constexpr ImU32 plotNote     = IM_COL32(104, 116, 116, 255);   // READ-ONLY
        constexpr ImU32 curveLow     = IM_COL32(96, 160, 200, 205);    // low boost / cut
        constexpr ImU32 curveHigh    = IM_COL32(130, 196, 224, 205);   // high boost / cut
        constexpr ImU32 curveMid     = IM_COL32(216, 168, 110, 205);   // mid-range unit
        constexpr ImU32 curveTotal   = IM_COL32(236, 232, 220, 255);   // the whole path
        constexpr ImU32 hudOff       = IM_COL32(38, 46, 49, 235);      // analyzer / freeze off
        constexpr ImU32 hudFrozen    = IM_COL32(40, 110, 150, 255);

    }
    // A frequency switch's printed positions and the frequency each one is.
    struct TubeSwitchTyping
    {
        const char* const* printed;
        const float* hz;
        int n;
    };
    // Typed entry on a frequency switch (DuskPanel::knob's parseText; ctx is the switch's
    // TubeSwitchTyping). A printed position ("7", "1.5", "200") selects that position.
    // Otherwise the text is a frequency: with a unit (Hz or cps; k, kHz or kcs) as given,
    // a bare number as Hz or as kHz, whichever lands nearer a position (so "6" on a switch
    // printed in kHz is 6 kHz, "250" on one printed in Hz is 250 Hz). The nearest position,
    // by ratio, wins.
    bool parseTubeSwitch(const char* text, uint32_t, void* ctx, float& out)
    {
        const auto& sw = *static_cast<const TubeSwitchTyping*>(ctx);
        std::string t;
        for (const char* c = text; *c; ++c)
            if (! std::isspace((unsigned char)*c)) t += (char)std::tolower((unsigned char)*c);
        for (int i = 0; i < sw.n; ++i)
            if (t == sw.printed[i]) { out = (float)i; return true; }
        const char* end = nullptr;
        float value = 0.0f;   // locale-independent: a host's decimal comma does not apply
        if (! duskdaf::value_text::parseDecimal(t.c_str(), end, value) || ! (value > 0.0f)) return false;
        const std::string unit(end);
        double candidates[2] = { (double)value, (double)value * 1000.0 };
        int count = 2;
        if (unit == "k" || unit == "khz" || unit == "kcs") { candidates[0] = candidates[1]; count = 1; }
        else if (unit == "hz" || unit == "cps") count = 1;
        else if (! unit.empty()) return false;
        int best = 0;
        double bestDistance = std::numeric_limits<double>::infinity();
        for (int c = 0; c < count; ++c)
            for (int i = 0; i < sw.n; ++i)
            {
                const double distance = std::abs(std::log(candidates[c] / sw.hz[i]));
                if (distance < bestDistance) { bestDistance = distance; best = i; }
            }
        out = (float)best;
        return true;
    }
    // Tube type scale (baked sizes, see kFontSizes): legends and captions, printed scales.
    // Sized for legibility, not looks, so neither may shrink. The owner's floor asks for legends
    // of 16 px and up on screen at the smallest window; these are design px, and at the 0.6
    // minimum scale a 16 px legend shows at 9.6 px, under that floor (a plugin-wide question
    // left open for the owner).
    constexpr float kTubeLegendSize  = 16.f;
    constexpr float kTubeNumeralSize = 13.f;
    // Tube control sizes (radius, design px), by importance.
    constexpr float kTubeMainR    = 30.f;   // boost, atten, peak and dip: fluted knobs
    constexpr float kTubeBwR      = 20.f;   // bandwidth: fluted knob
    constexpr float kTubeSwitchR  = 19.f;   // frequency selectors: bar levers
    constexpr float kTubeSelR     = 17.f;   // attenuation select: arrowhead knob
    constexpr float kTubeTrimR    = 17.f;   // input, drive, output: small round knobs
    constexpr float kTubeScaleGap = 10.f;   // printed scale, out from a knob's edge
    // The two units' faceplates and the strip for the plug-in's trims (x0, y0, x1, y1). Inside
    // a plate the controls sit where they sit on the unit, scaled to the plate; legends and
    // scales are larger than the units' print, for reading at the plug-in's window sizes.
    constexpr float kProgramPlate[4] = { 44.f, 236.f, 828.f, 478.f };
    constexpr float kMidPlate[4]     = { 44.f, 486.f, 828.f, 658.f };
    constexpr float kTrimStrip[4]    = { 836.f, 236.f, 916.f, 658.f };
    constexpr float TGY0 = 100.f, TGY1 = 226.f;                 // tube response plot
    constexpr float kTubeGraphBand = kProgramPlate[1] - TGY0;
}

class MultiQUI : public duskdaf::RestingEditor<UI>, public duskdaf::ParamHost
{
public:
    MultiQUI()
        : RestingEditor(DAF_UI_DEFAULT_WIDTH, DAF_UI_DEFAULT_HEIGHT)
    {
        for (uint32_t i = 0; i < kParamCount; ++i)
            values[i] = kMqParams[i].def;
        // Free resize with a sane minimum; onImGuiDisplay uniformly scales +
        // letterboxes the fixed 960x680 design into any window size (no distortion).
        setGeometryConstraints(kMinWidth, kMinHeight, false);
        static const float kFontSizes[] = { 9.f, 11.f, 13.f, 16.f, 20.f, 26.f };
        fontSet = duskdaf::loadCrispFontSet(kFontSizes, 6, getScaleFactor());
        labelFont = fontSet.primary();
        panel.setFontSet(fontSet);
        fft.prepare(kFftSize);
        specDb.assign(kFftSize / 2 + 1, -120.0f);
        // Digital analyzer FFT — default Medium (4096); resized on resolution change.
        digFft_.prepare(digFftSize_);
        digSpecDb_.assign(digFftSize_ / 2 + 1, -120.0f);
        digPeakDb_.assign(digFftSize_ / 2 + 1, -120.0f);
        digFrozenDb_.assign(digFftSize_ / 2 + 1, -120.0f);
    }

    void beginEdit(uint32_t idx) override { editParameter(idx, true); }
    void endEdit(uint32_t idx) override   { editParameter(idx, false); }
    void setParam(uint32_t idx, float v) override { setParameterValue(idx, v); }

protected:
    // The mirror, the meters, the dynamics and limiter gain, solo, the Match state and
    // the analysers' latest samples.
    std::uint64_t outsideStamp() override
    {
        duskdaf::StampHash hash;
        for (const float value : values)
            hash.add(value);
       #if DAF_PLUGIN_WANT_DIRECT_ACCESS
        void* const inst = getPluginInstancePointer();
        if (inst == nullptr)
            return hash.value;
        if (multiQGetInputPeakL != nullptr)
            hash.add(multiQGetInputPeakL(inst)).add(multiQGetInputPeakR(inst))
                .add(multiQGetOutputPeakL(inst)).add(multiQGetOutputPeakR(inst));
        if (multiQGetLimiterGR != nullptr)
            hash.add(multiQGetLimiterGR(inst));
        if (multiQGetBandDynGain != nullptr)
            for (int b = 0; b < 8; ++b)
                hash.add(multiQGetBandDynGain(inst, b));
        if (multiQGetSoloBand != nullptr)
            hash.add(multiQGetSoloBand(inst));
        if (multiQGetSoloDelta != nullptr)
            hash.add(multiQGetSoloDelta(inst));
        if (multiQMatchIsLearning != nullptr)
            hash.add(multiQMatchIsLearning(inst));
        if (multiQMatchFrameCount != nullptr)
            hash.add(multiQMatchFrameCount(inst));
        if (multiQMatchHasCurrent != nullptr)
            hash.add(multiQMatchHasCurrent(inst));
        if (multiQMatchHasReference != nullptr)
            hash.add(multiQMatchHasReference(inst));
        if (multiQMatchHasCorrection != nullptr)
            hash.add(multiQMatchHasCorrection(inst));
        float recent[256];
        if (multiQGetInputSpectrum != nullptr)
            if (const auto* ring = multiQGetInputSpectrum(inst))
            {
                ring->snapshot(recent, 256);
                hash.bytes(recent, sizeof(recent));
            }
        if (multiQGetOutputSpectrum != nullptr)
            if (const auto* ring = multiQGetOutputSpectrum(inst))
            {
                ring->snapshot(recent, 256);
                hash.bytes(recent, sizeof(recent));
            }
       #endif
        return hash.value;
    }

    void parameterChanged(uint32_t index, float value) override
    {
        if (index >= kParamCount) return;
        values[index] = value;
    }

    void onImGuiDisplay() override
    {
        const float winW = (float)getWidth(), winH = (float)getHeight();

        // Restore the persisted preset-dropdown selection once, on first paint (the
        // host has already restored plugin state by now). Read it straight off the
        // live plugin via the direct-access bridge; clamp stale indices to Init.
        if (!uiPresetsSynced_)
        {
            uiPresetsSynced_ = true;
           #if DAF_PLUGIN_WANT_DIRECT_ACCESS
            if (multiQGetUiPresets != nullptr)
                if (void* inst = getPluginInstancePointer())
                {
                    const std::string strv = multiQGetUiPresets(inst);
                    int d = -1, br = -1, tb = -1;
                    if (!strv.empty() && std::sscanf(strv.c_str(), "%d,%d,%d", &d, &br, &tb) == 3)
                    {
                        digPreset_    = (d  >= 0 && d  < mqprog::kNumDigitalPrograms) ? d  : -1;
                        currentPreset = (br >= 0 && br < mqprog::kNumBritishPrograms) ? br : -1;
                        tubePreset_   = (tb >= 0 && tb < mqprog::kNumTubePrograms)    ? tb : -1;
                    }
                }
           #endif
        }

        const int mode = choiceIdx(kParamEqType);

        // Uniform scale + letterbox: scale the whole design by the SMALLER of the
        // width/height ratios and centre it; leftover area is a chassis margin.
        const float designH = designHeight(mode);
        const bool graphVisible = designH == kDesignH;
        const float s = std::min(winW / kDesignW, winH / designH);
        const ImVec2 org((winW - kDesignW * s) * 0.5f, (winH - designH * s) * 0.5f);
        panel.begin(s, org, labelFont, this);

        // Control rows keep their design spacing (no vertical compression); shift
        // up when the graph is hidden to fill the reclaimed band.
        ctlDstTop_ = graphVisible ? 220.0f : 96.0f;
        ctlScaleY_ = 1.0f;

        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
        ImGui::SetNextWindowPos(ImVec2(0, 0));
        ImGui::SetNextWindowSize(ImVec2(winW, winH));
        // No keyboard navigation under an overlay: an arrow key or Tab there would move the focus
        // and show the cursor at the start of the next frame, ahead of the activation check, so a
        // Space in that frame would work the control under the card (see the end of the frame).
        ImGui::Begin("MultiQ2", nullptr,
                     ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                     ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoCollapse |
                     ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse |
                     ImGuiWindowFlags_NoBackground |
                     (showCredits || showHelpOverlay_ ? ImGuiWindowFlags_NoNavInputs : 0));

        ImDrawList* dl = ImGui::GetWindowDrawList();
        dl->AddRectFilled(ImVec2(0, 0), ImVec2(winW, winH), IM_COL32(30, 30, 33, 255)); // chassis fills window
        const bool helpOverlayWasOpen = showHelpOverlay_;
        const bool creditsWasOpen = showCredits;

        // Claim pointer input before submitting any controls under an overlay.
        if (showCredits || showHelpOverlay_)
        {
            ImGui::SetCursorScreenPos(ImVec2(0, 0));
            ImGui::InvisibleButton("modalblock", ImVec2(winW, winH));
            if (showHelpOverlay_ && ImGui::IsItemClicked()) showHelpOverlay_ = false;
        }

        drawRackHeader(dl, mode, winW);
        switch (mode)
        {
        case kBritishModeIndex:
            if (graphVisible) drawGraph(dl);
            drawColumns(dl);
            drawMeters(dl);
            break;
        case kTubeModeIndex: drawTube(dl, graphVisible); break;
        case kMatchModeIndex: drawMatch(dl); break;
        default: drawDigital(dl); break;
        }

        if (showCredits)
            drawCredits(dl, winW, winH, helpOverlayWasOpen || !creditsWasOpen);

        // Keyboard shortcuts (parity with JUCE MultiQEditor::keyPressed) + the
        // '?' help overlay. Handled last so it sees this frame's mode/selection.
        // None under the credits card, nor in the frame it closes: its keys are its own
        // (Escape closes it), and a shortcut would work the face unseen beneath it (Down
        // lowered the selected Digital band's gain, B toggled the bypass).
        if (!showCredits && !creditsWasOpen)
            handleKeyboardShortcuts();
        if (showHelpOverlay_)
            drawHelpOverlay(dl, winW, winH);
        // Keyboard navigation reaches the face past the pointer block: with an overlay up, Space
        // or Enter would still activate a focused control (the header's BYPASS among them), and
        // a disabled item would not stop it (ImGui's nav activation does not test the flag).
        // ImGui activates only under a visible nav cursor, so it is hidden while an overlay is up.
        // Set here, after the overlay opens, it holds from the next frame's input on, the key that
        // closes the overlay included, and stays hidden after it until navigation (an arrow or
        // Tab) shows it again.
        if (showCredits || showHelpOverlay_)
            ImGui::SetNavCursorVisible(false);

        // Own resize grip, submitted LAST so it wins ImGui's hover race (over the
        // preset popup, the credits card and the '?' overlay alike) and paints over
        // everything. AUv2 hosts (Logic) never provide a window grip of their own;
        // on VST3/CLAP the host's grip stays available and this is simply a second
        // way to do the same thing. `designH`, not kDesignH: the hardware skins'
        // designs are shorter with the graph hidden, and the grip has to drive the
        // same aspect this frame was letterboxed to.
        const duskdaf::ResizeGripState grip =
            panel.resizeGrip(dl, winW, winH, kDesignW, designH, kMinScale);

        ImGui::End();
        ImGui::PopStyleVar(2);
        textInputFocus.update(*this);

        // Cursor feedback. The DAF-Widgets ImGui backend never forwards
        // ImGui::SetMouseCursor() to the window, so drive DGL's cursor directly.
        // Edge-triggered: setCursor() is a window-level call, not a per-frame one.
        if (grip.hot != gripCursorSet)
        {
            gripCursorSet = grip.hot;
            setCursor(gripCursorSet ? DGL_NAMESPACE::kMouseCursorUpLeftDownRight
                                    : DGL_NAMESPACE::kMouseCursorArrow);
        }

        // Applied after End() so a host that services the resize synchronously
        // cannot re-enter the UI in the middle of this window's submission.
        const float nextDesignH = designHeight(choiceIdx(kParamEqType));
        const uint height = static_cast<uint>(winH);
        if (height != observedWindowHeight_)
        {
            // A host can resize freely or delay/decline a request. Keep the
            // user's zoom and avoid accumulating rounding on hide/show cycles.
            if (height != std::lround(windowHeightScale_ * lastDesignHeight_))
                windowHeightScale_ = winH / lastDesignHeight_;
            observedWindowHeight_ = height;
        }
        if (nextDesignH != lastDesignHeight_)
        {
            lastDesignHeight_ = nextDesignH;
            const uint minH = static_cast<uint>(std::lround(kMinHeight * nextDesignH / kDesignH));
            setGeometryConstraints(kMinWidth, minH, false);
            if (!resetSizePending_)
                setSize(static_cast<uint>(winW),
                        std::max(minH, static_cast<uint>(std::lround(windowHeightScale_ * nextDesignH))));
        }
        else if (grip.resized && !resetSizePending_)
            setSize(grip.width, grip.height);
        // Ctrl+0 (handleKeyboardShortcuts) asks for the default size of this frame's layout.
        // It is the frame's only size request: a layout change or a grip drag in the same
        // frame would otherwise follow it and undo the reset.
        if (resetSizePending_)
        {
            resetSizePending_ = false;
            setSize(DAF_UI_DEFAULT_WIDTH,
                    static_cast<uint>(std::lround(DAF_UI_DEFAULT_HEIGHT * nextDesignH / kDesignH)));
        }
    }

    // Control-area vertical remap (see FourKEQUI): maps a design Y in the
    // [220..662] band to the repositioned band so the strip fills the height.
    float cY(float y) const { return ctlDstTop_ + (y - 220.0f) * ctlScaleY_; }

    float designHeight(int mode) const
    {
        if (mode == kBritishModeIndex && !britishGraphVisible_) return kBritishCollapsedH;
        if (mode == kTubeModeIndex && !tubeGraphVisible_) return kDesignH - kTubeGraphBand;
        return kDesignH;
    }

    //========================================================================
    // Keyboard shortcuts — parity with JUCE MultiQEditor::keyPressed / the '?'
    // overlay (paintShortcutOverlay). Global keys work in every character; the
    // band-editing keys are gated to Digital + Match (JUCE returns early for
    // British/Tube). Skipped while a text field is capturing input.
    //========================================================================
    void handleKeyboardShortcuts()
    {
        const ImGuiIO& io = ImGui::GetIO();
        if (io.WantTextInput) return;
        auto pressed = [](ImGuiKey k) { return ImGui::IsKeyPressed(k, false); };

        // Overlay up: any key dismisses it, and no shortcut acts on that key.
        if (showHelpOverlay_)
        {
            for (ImGuiKey k = ImGuiKey_NamedKey_BEGIN; k < ImGuiKey_NamedKey_END; k = (ImGuiKey)(k + 1))
                if (ImGui::IsKeyPressed(k, false)) { showHelpOverlay_ = false; break; }
            return;
        }
        // '?' (Shift+/) toggles the overlay on.
        if (io.KeyShift && pressed(ImGuiKey_Slash)) { showHelpOverlay_ = true; return; }

        // ---- global shortcuts (all characters) ----
        if (pressed(ImGuiKey_B)) { toggleParam(kBypass); return; }
        if (pressed(ImGuiKey_H)) { toggleParam(kParamAnalyzerEnabled); return; }
        if (!io.KeyShift && pressed(ImGuiKey_Q)) { cycleParam(kParamQCoupleMode, 9); return; }
        if (pressed(ImGuiKey_M)) { cycleParam(kParamProcessingMode, 5); return; }
        if (pressed(ImGuiKey_F)) { toggleFreeze(); return; }
        if (io.KeyCtrl && pressed(ImGuiKey_0))
        {
            // Resolved after ImGui::End() with the layout and grip requests (see onImGuiDisplay).
            resetSizePending_ = true;
            return;
        }

        // ---- Digital / Match only (JUCE bails for British/Tube) ----
        const int mode = (int)std::lround(values[kParamEqType]);
        if (mode != kDigitalModeIndex && mode != kMatchModeIndex) return;

        auto toggleEnabled = [&](int b) {
            setParamNotify(mqidx::enabled(b), values[mqidx::enabled(b)] > 0.5f ? 0.f : 1.f);
        };

        // Shift+1..8 toggle band enable; 1..8 select band.
        for (int i = 0; i < 8; ++i)
        {
            if (pressed((ImGuiKey)(ImGuiKey_1 + i)) || pressed((ImGuiKey)(ImGuiKey_Keypad1 + i)))
            {
                if (io.KeyShift) toggleEnabled(i);
                else             selectedBand_ = i;
                return;
            }
        }

        // Tab / Shift+Tab cycle bands.
        if (pressed(ImGuiKey_Tab))
        {
            if (io.KeyShift) selectedBand_ = (selectedBand_ < 0) ? 7 : (selectedBand_ + 7) % 8;
            else             selectedBand_ = (selectedBand_ + 1) % 8;
            return;
        }

        const int b = selectedBand_;
        if (b < 0 || b >= 8) return;

        if (pressed(ImGuiKey_D)) { setParamNotify(mqidx::dynEnabled(b), values[mqidx::dynEnabled(b)] > 0.5f ? 0.f : 1.f); return; }
        if (pressed(ImGuiKey_E)) { toggleEnabled(b); return; }
        if (pressed(ImGuiKey_Delete) || pressed(ImGuiKey_Backspace)) { setParamNotify(mqidx::enabled(b), 0.f); return; }
        if (pressed(ImGuiKey_A)) { toggleAB(); return; }
        if (pressed(ImGuiKey_S))
        {
            const int soloB = digSoloBand();
            digSetSolo(soloB == b ? -1 : b, false);
            return;
        }
        if (pressed(ImGuiKey_R))
        {
            if (mqidx::gain(b) >= 0) setParamNotify(mqidx::gain(b), mqDef(mqidx::gain(b)));
            setParamNotify(mqidx::q(b), mqDef(mqidx::q(b)));
            return;
        }

        // Arrow keys nudge the selected band. Shift = fine steps (JUCE values).
        const float gStep = io.KeyShift ? 0.5f : 1.0f;
        const float fMul  = io.KeyShift ? 1.02f : 1.1f;
        if (mqidx::gain(b) >= 0 && (pressed(ImGuiKey_UpArrow) || pressed(ImGuiKey_DownArrow)))
        {
            const uint32_t gp = mqidx::gain(b);
            float g = values[gp] + (pressed(ImGuiKey_UpArrow) ? gStep : -gStep);
            g = g < -24.f ? -24.f : (g > 24.f ? 24.f : g);
            setParamNotify(gp, g);
            return;
        }
        if (pressed(ImGuiKey_RightArrow) || pressed(ImGuiKey_LeftArrow))
        {
            const uint32_t fp = mqidx::freq(b);
            float f = values[fp] * (pressed(ImGuiKey_RightArrow) ? fMul : 1.0f / fMul);
            f = f < 20.f ? 20.f : (f > 20000.f ? 20000.f : f);
            setParamNotify(fp, f);
            return;
        }
    }

    // '?' overlay — mirrors JUCE paintShortcutOverlay (two-column shortcut list).
    // Drawn in design coordinates via panel.*; the dim wash covers the whole
    // (letterboxed) window in screen space.
    void drawHelpOverlay(ImDrawList* dl, float winW, float winH)
    {
        dl->AddRectFilled(ImVec2(0, 0), ImVec2(winW, winH), IM_COL32(16, 16, 24, 224));
        // No input blocker here: it is submitted with the other modal blockers
        // BEFORE the controls (see drawUI), because an InvisibleButton submitted
        // at this point loses ImGui's hover race to the already-submitted knobs.

        // Centre panel in the 960x680 design space (440x340).
        const float px0 = 260.f, py0 = 170.f, px1 = 700.f, py1 = 510.f, cx = 480.f;
        dl->AddRectFilled(panel.P(px0, py0), panel.P(px1, py1), IM_COL32(24, 24, 32, 240), 8.f * sc());
        dl->AddRect(panel.P(px0, py0), panel.P(px1, py1), IM_COL32(255, 255, 255, 96), 8.f * sc(), 0, 1.f * sc());

        panel.text(dl, cx, py0 + 18.f, 15.f, IM_COL32(221, 221, 221, 255), "Keyboard Shortcuts", 0, true);

        struct SC { const char* key; const char* desc; };
        static const SC left[] = {
            {"1-8", "Select band"}, {"Shift+1-8", "Toggle band on/off"},
            {"Tab / Shift+Tab", "Next / previous band"}, {"B", "Toggle bypass"},
            {"H", "Toggle analyzer"},
            {"Q", "Cycle Q-coupling"}, {"M", "Cycle processing mode"}, {"F", "Freeze spectrum"},
        };
        static const SC right[] = {
            {"D", "Toggle dynamics"}, {"S", "Toggle solo"},
            {"Dbl-click band", "Reset to default"}, {"Dbl-click empty", "Create band here"},
            {"Scroll wheel", "Adjust Q"}, {"Cmd+0", "Reset window size"},
            {"?", "Show/hide this overlay"},
        };
        const float colY = py0 + 54.f, lineH = 18.f, fs = 11.f;
        // key column right-aligned, description left of a divider (JUCE layout).
        const float lKeyR = 400.f, lDesc = 408.f, rKeyR = 632.f, rDesc = 640.f;
        for (int i = 0; i < (int)(sizeof(left)/sizeof(left[0])); ++i) {
            panel.text(dl, lKeyR, colY + i * lineH, fs, IM_COL32(136, 204, 255, 255), left[i].key, 1);
            panel.text(dl, lDesc, colY + i * lineH, fs, IM_COL32(170, 170, 170, 255), left[i].desc, -1);
        }
        for (int i = 0; i < (int)(sizeof(right)/sizeof(right[0])); ++i) {
            panel.text(dl, rKeyR, colY + i * lineH, fs, IM_COL32(136, 204, 255, 255), right[i].key, 1);
            panel.text(dl, rDesc, colY + i * lineH, fs, IM_COL32(170, 170, 170, 255), right[i].desc, -1);
        }

        panel.text(dl, cx, py1 - 16.f, 10.f, IM_COL32(102, 102, 102, 255), "Press any key to dismiss", 0);
    }

private:
    bool showHelpOverlay_ = false;
    bool resetSizePending_ = false;   // Ctrl+0 asked for the default size this frame
    static constexpr int kFftSize = 2048;
    const auto& pal() const { return panel.palette(); }
    float sc() const { return panel.scale(); }

    //========================================================================
    // Shared rack header. Hosts, presets and clicks all drive the same EQ Type.
    //========================================================================
    // Lit green means engaged; `warning` lights it red instead (BYPASSED).
    bool rackButton(ImDrawList* dl, const char* id, float left, float right,
                    float top, float bottom, const char* label, float textSize,
                    bool lit = false, bool modeTab = false, bool warning = false)
    {
        namespace ht = headerTheme;
        const ImVec2 a = panel.P(left, top), b = panel.P(right, bottom);
        ImGui::SetCursorScreenPos(a);
        ImGui::PushStyleColor(ImGuiCol_NavCursor, ht::noNavCursor);   // its focus mark is drawn below
        const bool clicked = ImGui::InvisibleButton(id, b - a, ImGuiButtonFlags_EnableNav);
        ImGui::PopStyleColor();
        const bool hot = ImGui::IsItemHovered();
        const ImU32 litFill = warning ? ht::red : ht::greenDark, litEdge = warning ? ht::redEdge : ht::greenEdge;
        dl->AddRectFilled(a, b, ImGui::GetColorU32(lit ? litFill : hot ? ht::raised : ht::well), 2.f * sc());
        dl->AddRect(a, b, ImGui::GetColorU32(lit ? litEdge : ht::edge), 2.f * sc(), 0, sc());
        if (lit && modeTab)
            dl->AddRectFilled(panel.P(left + 2.f, bottom - 2.f), panel.P(right - 2.f, bottom), ht::green);
        if (ImGui::IsItemFocused() && ImGui::GetIO().NavVisible)
            dl->AddRect(a, b, ht::ink, 2.f * sc(), 0, sc());
        panel.text(dl, (left + right) * 0.5f, (top + bottom - textSize) * 0.5f, textSize,
                   ImGui::GetColorU32(lit || hot ? ht::ink : ht::dim), label, 0, true);
        return clicked;
    }

    template <size_t Count, class Load>
    void drawFactoryMenu(const char* id, const mqprog::Program (&programs)[Count],
                         int selected, bool allowInit, Load load)
    {
        const char* preview = selected >= 0 && selected < static_cast<int>(Count)
                                  ? programs[selected].name : (allowInit ? "Init" : "Default");
        ImGui::SetCursorScreenPos(panel.P(244, 9));
        ImGui::SetNextItemWidth(228.f * sc());
        ImGui::PushStyleColor(ImGuiCol_Button, headerTheme::greenDark);
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, headerTheme::green);
        if (ImGui::BeginCombo(id, preview))
        {
            if (allowInit && ImGui::Selectable("Init", selected < 0)) load(-1);
            for (int i = 0; i < static_cast<int>(Count); ++i)
            {
                if (ImGui::Selectable(programs[i].name, i == selected)) load(i);
                if (i == selected) ImGui::SetItemDefaultFocus();
            }
            ImGui::EndCombo();
        }
        ImGui::PopStyleColor(2);
    }

    void drawRackHeader(ImDrawList* dl, int mode, float winW)
    {
        namespace ht = headerTheme;
        const float s = sc();
        const float top = panel.P(0, 0).y;
        dl->AddRectFilled(ImVec2(0, top), ImVec2(winW, top + 80.f * s), ht::band);
        dl->AddRectFilledMultiColor(ImVec2(0, top), ImVec2(winW, top + 4.f * s),
                                    ht::bevelTopLeft, ht::bevelTopRight, ht::bevelBottomRight, ht::bevelBottomLeft);
        dl->AddLine(ImVec2(0, top + 43.f * s), ImVec2(winW, top + 43.f * s), ht::edge, s);
        const ImVec2 plate = panel.P(16, 6), end = panel.P(193, 38);
        dl->AddRectFilledMultiColor(plate, end, ht::nameplateTopLeft, ht::nameplateTopRight,
                                    ht::nameplateBottomRight, ht::nameplateBottomLeft);
        dl->AddRect(plate, end, ht::nameplateRim, 3.5f * s, 0, s);
        dl->AddLine(panel.P(24, 35), panel.P(185, 35), ht::greenEdge, s);
        // The title, and the version on its line: bottom-aligned with it (line boxes ending at 31)
        // and right-aligned at 184 in the nameplate. A wider fallback face (DejaVu Sans Bold, on a
        // Linux without Liberation) does not fit both at their sizes, so the title then steps down
        // to the next baked size; the version keeps its 16 px. Past that the version gives way to
        // the right rather than run into the title.
        auto designWidth = [&](float size, const char* text) {
            const float px = size * s;
            return panel.pickFont(px)->CalcTextSizeA(px, FLT_MAX, 0.f, text).x / s;
        };
        const char* const title = "MULTI-Q 2";
        const char* const version = "v" MQ2_VERSION_STRING;
        const float versionWidth = designWidth(ht::textSize, version);
        const float titleSize = 25.f + designWidth(23.f, title) + 5.f + versionWidth <= 184.f ? 23.f : 20.f;
        panel.text(dl, 25, 31.f - titleSize, titleSize, ht::ink, title, -1, true);
        panel.text(dl, std::max(184.f - versionWidth, 25.f + designWidth(titleSize, title) + 5.f), 15,
                   ht::textSize, ht::dim, version, -1);
        panel.text(dl, 944, 10, 21.f, ht::ink, "DUSK AUDIO", 1, true);
        ImGui::SetCursorScreenPos(plate);
        if (ImGui::InvisibleButton("titlecredits", end - plate))
        {
            showCredits = true;
            creditsArmed = false;
            creditsActionPressOwned = false;
            creditsScroll = 0.f;
        }

        for (int i = 0; i < 4; ++i)
        {
            const float left = 16.f + i * (ht::tabWidth + ht::tabGap);
            char id[16];
            std::snprintf(id, sizeof(id), "char%d", i);
            if (rackButton(dl, id, left, left + ht::tabWidth, ht::rowTop, ht::rowBottom,
                           kCharLabels[i], ht::textSize, mode == i, true) && mode != i)
                setParamNotify(kParamEqType, static_cast<float>(i));
        }

        pushComboStyle(s);
        ImGui::PushFont(panel.pickFont(ht::textSize * s));
        ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 2.f * s);
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding,
                            ImVec2(7.f * s, std::max(0.f, (26.f * s - ImGui::GetFontSize()) * 0.5f)));
        if (mode != kMatchModeIndex)
        {
            if (rackButton(dl, "compare", 202, 238, 9, 35, abIsA_ ? "A" : "B", ht::textSize, abIsA_)) toggleAB();
            ImGui::SetItemTooltip("Switch A/B comparison bank");
            if (mode == kDigitalModeIndex)
                drawFactoryMenu("##dppreset", mqprog::kDigitalPrograms, digPreset_, true, [this](int i){ applyDigitalPreset(i); });
            else if (mode == kBritishModeIndex)
                drawFactoryMenu("##brpreset", mqprog::kBritishPrograms, currentPreset, false, [this](int i){ applyPreset(i); });
            else
                drawFactoryMenu("##tbpreset", mqprog::kTubePrograms, tubePreset_, true, [this](int i){ applyTubePreset(i); });
        }
        if (mode != kDigitalModeIndex)
        {
            const float left = mode == kMatchModeIndex ? 202.f : 481.f;
            const bool waitingForMatch = mode == kMatchModeIndex && !matchHasCorrection();
            ImGui::BeginDisabled(waitingForMatch);
            if (rackButton(dl, "xfer2dig", left, left + 180.f, 9, 35, "TRANSFER TO DIGITAL", ht::textSize))
                transferCurrentEQToDigital();
            ImGui::EndDisabled();
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip | ImGuiHoveredFlags_AllowWhenDisabled))
                ImGui::SetTooltip("%s", waitingForMatch ? "Learn Current and Reference, then click Match."
                                                        : "Transfer the current EQ curve to Digital mode bands");
        }
        if (mode == kTubeModeIndex || mode == kBritishModeIndex)
        {
            bool& visible = mode == kTubeModeIndex ? tubeGraphVisible_ : britishGraphVisible_;
            if (rackButton(dl, "hidegraph", 668, 785, 9, 35, visible ? "HIDE GRAPH" : "SHOW GRAPH", ht::textSize))
                visible = !visible;
        }

        if (mode == kDigitalModeIndex) drawDigitalHeader(dl);
        if (mode == kBritishModeIndex) drawBritishHeader(dl);
        const bool bypass = values[kBypass] > 0.5f;
        if (rackButton(dl, "rackbypass", 852, 944, ht::rowTop, ht::rowBottom,
                       bypass ? "BYPASSED" : "BYPASS", ht::textSize, bypass, false, true)) toggleParam(kBypass);
        ImGui::PopStyleVar(2);
        ImGui::PopFont();
        popComboStyle();
    }

    void drawBritishHeader(ImDrawList* dl)
    {
        namespace ht = headerTheme;
        char os[32];
        std::snprintf(os, sizeof(os), "Oversample: %s", mqp::kOversampling[choiceIdx(kOversampling)]);
        if (rackButton(dl, "os", 405, 548, ht::rowTop, ht::rowBottom, os, ht::textSize)) cycleParam(kOversampling, 3);
        const bool brown = values[kEqType] < 0.5f;
        if (rackButton(dl, "eqtype", 554, 642, ht::rowTop, ht::rowBottom, brown ? "BROWN" : "BLACK", ht::textSize))
            cycleParam(kEqType, 2);
        if (rackButton(dl, "fft", 648, 740, ht::rowTop, ht::rowBottom, showFft ? "FFT ON" : "FFT OFF", ht::textSize, showFft))
            showFft = !showFft;
        if (rackButton(dl, "prepost", 746, 846, ht::rowTop, ht::rowBottom,
                       values[kSpectrumPrePost] > 0.5f ? "FFT PRE" : "FFT POST", ht::textSize))
            toggleParam(kSpectrumPrePost);
    }

    //========================================================================
    // shared helpers
    //========================================================================
    ImVec2 dOrg() const { return panel.P(0.f, 0.f); }
    ImVec2 invP(ImVec2 screen) const
    {
        const ImVec2 o = dOrg(); const float s = sc();
        return ImVec2((screen.x - o.x) / s, (screen.y - o.y) / s);
    }
    static float clamp01(float v) { return v < 0.f ? 0.f : (v > 1.f ? 1.f : v); }
    double digitalSampleRate() const { return getSampleRate() > 0.0 ? getSampleRate() : 48000.0; }
    int choiceIdx(uint32_t p) const
    {
        int i = (int)std::lround(values[p]);
        const int n = kMqParams[p].numChoices;
        return i < 0 ? 0 : (i >= n ? n - 1 : i);
    }
    void cycleChoice(uint32_t id)
    {
        int n = kMqParams[id].numChoices; if (n < 1) n = 1;
        float nv = values[id] + 1.0f; if (nv > n - 1 + 0.5f) nv = 0.0f;
        editParameter(id, true); values[id] = nv; setParameterValue(id, nv); editParameter(id, false);
    }

    //========================================================================
    // DIGITAL — interactive log-frequency curve editor + 8 band strips
    //========================================================================
    // Digital dB range set — matches JUCE DisplayScaleMode {±12, ±24, ±30, ±60, Warped}.
    // Index 4 = Warped: sqrt-warped axis with an effective ±24 dB span (JUCE Warped
    // sets minDisplayDB/maxDisplayDB to ∓24 and warps via getYForDB). digRangeDb()
    // returns the linear/effective span; digGridStep() the dB ladder step (JUCE: 6 by
    // default, 10 for ±30, 20 for ±60); digWarped() gates the nonlinear mapping.
    static float digRangeDb(int idx) { static const float R[5] = { 12.f, 24.f, 30.f, 60.f, 24.f }; return R[idx < 0 ? 0 : (idx > 4 ? 4 : idx)]; }
    bool  digWarped()  const { return digRangeIdx == 4; }
    int   digGridStep() const { return digRangeIdx == 3 ? 20 : (digRangeIdx == 2 ? 10 : 6); }
    float digY(float db, float bottom = DGY1) const
    {
        if (digWarped())
        {
            // sqrt-warped axis (verbatim mapping of British dbToNy warped branch /
            // JUCE getYForDB): more vertical resolution around 0 dB. m = warped span.
            const float m = 24.f;
            float d = db < -m ? -m : (db > m ? m : db);
            const float tt = (d >= 0.f ? 1.f : -1.f) * std::sqrt(std::abs(d) / m);
            return DGY0 + (0.5f - 0.5f * tt) * (bottom - DGY0);
        }
        const float r = digRangeDb(digRangeIdx);
        float d = db < -r ? -r : (db > r ? r : db);
        return DGY0 + (0.5f - 0.5f * d / r) * (bottom - DGY0);
    }
    // Inverse of digY — MUST stay the exact inverse (incl. Warped) so dragged nodes
    // track the cursor. For the linear scales this is the original formula; for
    // Warped: norm→tt (=sign·√(|d|/m)) → db = sign(tt)·tt²·m (mirrors JUCE getDBAtY).
    float digDbFromY(float y) const
    {
        const float norm = (y - DGY0) / (DGY1 - DGY0);
        if (digWarped())
        {
            const float m = 24.f;
            const float tt = (0.5f - norm) * 2.f;   // = sign·√(|d|/m)
            return (tt >= 0.f ? 1.f : -1.f) * tt * tt * m;
        }
        const float r = digRangeDb(digRangeIdx);
        return (0.5f - norm) * 2.f * r;
    }

    void digTiltShelf(duskaudio::MqBiquadCoeffs& c, double sr, double freq, float gainDB) const
    {
        // 1st-order tilt shelf — verbatim from MultiQDSP::computeTiltShelf.
        const double w0 = 2.0 * duskaudio::kMultiQPi * freq;
        const double T = 1.0 / sr;
        const double wc = (2.0 / T) * std::tan(w0 * T / 2.0);
        const double A = std::pow(10.0, gainDB / 40.0);
        const double sqrtA = std::sqrt(A);
        const double twoOverT = 2.0 / T;
        const double b0 = twoOverT + wc * sqrtA, b1 = wc * sqrtA - twoOverT;
        const double a0 = twoOverT + wc / sqrtA, a1 = wc / sqrtA - twoOverT;
        c.coeffs[0] = float(b0 / a0); c.coeffs[1] = float(b1 / a0); c.coeffs[2] = 0.f;
        c.coeffs[3] = 1.f; c.coeffs[4] = float(a1 / a0); c.coeffs[5] = 0.f;
    }

    double digitalEdgeMag(int b, double freq, double sr, bool hp) const
    {
        const double fc = std::max(20.0, std::min((double)values[mqidx::freq(b)], sr * 0.45));
        const float userQ = values[mqidx::q(b)];
        int stages, secondOrder; bool firstFirst;
        slopeToCascade((int)std::lround(values[mqidx::slope(b)]), stages, secondOrder, firstFirst);
        double mag = 1.0; int soIdx = 0;
        for (int stage = 0; stage < stages; ++stage)
        {
            duskaudio::MqBiquadCoeffs c;
            if (firstFirst && stage == 0)
            {
                if (hp) duskaudio::amb::computeFirstOrderHighPass(c, fc, sr);
                else    duskaudio::amb::computeFirstOrderLowPass(c, fc, sr);
            }
            else
            {
                const float sq = butterStageQ(secondOrder, soIdx, userQ);
                if (hp) duskaudio::amb::computeHighPass(c, fc, sr, sq);
                else    duskaudio::amb::computeLowPass(c, fc, sr, sq);
                ++soIdx;
            }
            mag *= c.getMagnitudeForFrequency(freq, sr);
        }
        return mag;
    }

    // Linear magnitude of one enabled Digital band (matches computeBandCoeffs).
    // gainOffset shifts the band's gain (dB) — used to draw the live dynamic curve
    // (each dyn-enabled band offset by its current dynamic-EQ gain).
    double digitalBandMag(int b, double freq, double sr, float gainOffset = 0.f) const
    {
        if (values[mqidx::enabled(b)] < 0.5f) return 1.0;
        if (b == 0) return digitalEdgeMag(0, freq, sr, true);
        if (b == 7) return digitalEdgeMag(7, freq, sr, false);
        duskaudio::MqBiquadCoeffs c;
        const float gain = values[mqidx::gain(b)] + gainOffset;
        const float q    = values[mqidx::q(b)];
        const float fc   = values[mqidx::freq(b)];
        const int shape  = (int)std::lround(values[mqidx::shape(b)]);
        if (b == 1)
        {
            if (shape == 1)      duskaudio::amb::computePeaking(c, fc, sr, gain, q);
            else if (shape == 2) duskaudio::amb::computeHighPass(c, fc, sr, q);
            else                 duskaudio::amb::computeLowShelf(c, fc, sr, gain, q);
        }
        else if (b == 6)
        {
            if (shape == 1)      duskaudio::amb::computePeaking(c, fc, sr, gain, q);
            else if (shape == 2) duskaudio::amb::computeLowPass(c, fc, sr, q);
            else                 duskaudio::amb::computeHighShelf(c, fc, sr, gain, q);
        }
        else
        {
            if (shape == 1)      duskaudio::amb::computeNotch(c, fc, sr, q);
            else if (shape == 2) duskaudio::amb::computeBandPass(c, fc, sr, q);
            else if (shape == 3) digTiltShelf(c, sr, fc, gain);
            else                 duskaudio::amb::computePeaking(c, fc, sr, gain, q);
        }
        return c.getMagnitudeForFrequency(freq, sr);
    }

    float digitalResponseDb(float freq) const
    {
        const double sr = digitalSampleRate();
        double mag = 1.0;
        for (int b = 0; b < 8; ++b) mag *= digitalBandMag(b, freq, sr);
        double db = 20.0 * std::log10(std::max(mag, 1e-6));
        db += values[kParamMasterGain];
        return (float)db;
    }

    // Composite response with each dyn-enabled band offset by its live dynamic-EQ
    // gain (the moving "dynamic" curve). Matches JUCE getFrequencyResponseWithDynamics.
    float digitalResponseDbDyn(float freq) const
    {
        const double sr = digitalSampleRate();
        double mag = 1.0;
        for (int b = 0; b < 8; ++b)
        {
            const float dg = values[mqidx::dynEnabled(b)] > 0.5f ? smoothedDynGain_[b] : 0.f;
            mag *= digitalBandMag(b, freq, sr, dg);
        }
        double db = 20.0 * std::log10(std::max(mag, 1e-6));
        db += values[kParamMasterGain];
        return (float)db;
    }

    // Per-frame read + smoothing of the DSP's live per-band dynamic-EQ gain
    // (read-only meter tap through the same-process bridge). Mirrors JUCE
    // EQGraphicDisplay::smoothedDynamicGains.
    void updateDynGains()
    {
        float raw[8] = {};
       #if DAF_PLUGIN_WANT_DIRECT_ACCESS
        bool have = false;
        if (multiQGetBandDynGain != nullptr) // weak: null in the split LV2 UI
            if (void* inst = getPluginInstancePointer())
            {
                have = true;
                for (int b = 0; b < 8; ++b) raw[b] = multiQGetBandDynGain(inst, b);
            }
        const float dt = std::min(std::max(ImGui::GetIO().DeltaTime, 0.f), 0.1f);
        const float sm = 1.0f - std::exp(-dt / 0.05f); // ~50 ms UI smoothing
        for (int b = 0; b < 8; ++b)
            smoothedDynGain_[b] += ((have ? raw[b] : 0.f) - smoothedDynGain_[b]) * sm;
       #else
        for (int b = 0; b < 8; ++b) smoothedDynGain_[b] = 0.f;
       #endif
    }

    // Does band b's control node carry gain (draggable in Y)? Matches JUCE
    // getControlPointPosition: only peaking-shaped nodes sit off the 0 dB line.
    bool digBandCarriesGain(int b) const
    {
        if (b == 0 || b == 7) return false;               // HPF/LPF at 0 dB
        const int shape = (int)std::lround(values[mqidx::shape(b)]);
        if (b == 1 || b == 6) return shape == 1;          // shelf bands: only Peaking
        return shape == 0;                                // parametric: only Peaking
    }

    // Does a *drag* on band b's node change its gain? Matches JUCE setBandGain
    // (EQGraphicDisplay :1819-1838): every band 1..6 is gain-draggable EXCEPT
    // parametric bands (2..5) currently in Notch(1)/BandPass(2). Both shelves
    // (bands 1/6 in shelf, peaking or — for tilt — the parametric Tilt shape 3)
    // therefore drag their gain even though their node sits on the 0 dB line
    // (getControlPointPosition only lifts the node for peaking). HPF/LPF: never.
    bool digBandDragGain(int b) const
    {
        if (b <= 0 || b >= 7) return false;               // HPF (0) / LPF (7)
        if (b >= 2 && b <= 5)
        {
            const int shape = (int)std::lround(values[mqidx::shape(b)]);
            if (shape == 1 || shape == 2) return false;   // Notch / BandPass: no gain
        }
        return true;                                      // shelves, peaking, tilt
    }

    // Shape-glyph drawn INSIDE a control node (JUCE drawBandControlPoint :1008-1101).
    // Primitives only — no unicode: HPF "/", LPF "\", low/high shelf steps, notch
    // "V", bandpass "^", else the band number. cx/cy are the (design-space) node
    // centre, iconR the glyph half-extent, w the stroke width, col the ink colour.
    // The pass filters intentionally omit horizontal tails so they remain distinct
    // from shelves. Coordinate offsets match the JUCE Path builders (y grows down
    // in both frameworks, so +y is below centre).
    void digNodeGlyph(ImDrawList* dl, int b, float cx, float cy,
                      float iconR, float w, ImU32 col) const
    {
        const int shape = (mqidx::shape(b) >= 0) ? (int)std::lround(values[mqidx::shape(b)]) : 0;
        // Resolve the glyph kind from band + shape (mirrors digitalBandMag routing).
        // 0=number 1=HPF 2=LPF 3=lowShelf 4=highShelf 5=notch 6=bandpass
        int g = 0;
        if      (b == 0) g = 1;                                   // HPF
        else if (b == 7) g = 2;                                   // LPF
        else if (b == 1) g = (shape == 1) ? 0 : (shape == 2 ? 1 : 3); // peak / HPF / lowShelf
        else if (b == 6) g = (shape == 1) ? 0 : (shape == 2 ? 2 : 4); // peak / LPF / highShelf
        else             g = (shape == 1) ? 5 : (shape == 2 ? 6 : 0); // notch / bandpass / (peak,tilt)

        if (g == 0)   // band number
        {
            panel.text(dl, cx, cy - 5.f, 9.f, col, std::to_string(b + 1).c_str(), 0, true);
            return;
        }
        auto pt = [&](float ux, float uy) { return panel.P(cx + ux * iconR, cy + uy * iconR); };
        ImVec2 v[5]; int n = 0;
        switch (g)
        {
            case 1: v[0]=pt(-0.4f,0.4f); v[1]=pt(0.4f,-0.4f); n=2; break; // HPF /
            case 2: v[0]=pt(-0.4f,-0.4f);v[1]=pt(0.4f,0.4f);  n=2; break; // LPF falling slope
            case 3: v[0]=pt(-0.6f,0.3f); v[1]=pt(-0.15f,0.3f);v[2]=pt(0.15f,-0.3f);v[3]=pt(0.6f,-0.3f); n=4; break; // low shelf
            case 4: v[0]=pt(-0.6f,-0.3f);v[1]=pt(-0.15f,-0.3f);v[2]=pt(0.15f,0.3f);v[3]=pt(0.6f,0.3f);  n=4; break; // high shelf
            case 5: v[0]=pt(-0.6f,-0.3f);v[1]=pt(-0.15f,-0.3f);v[2]=pt(0.f,0.5f);  v[3]=pt(0.15f,-0.3f);v[4]=pt(0.6f,-0.3f); n=5; break; // notch V
            case 6: v[0]=pt(-0.6f,0.3f); v[1]=pt(-0.15f,0.3f);v[2]=pt(0.f,-0.5f);  v[3]=pt(0.15f,0.3f); v[4]=pt(0.6f,0.3f);  n=5; break; // bandpass ^
        }
        dl->AddPolyline(v, n, col, 0, w);
    }

    // Design-space x -> frequency (inverse of flog over the plot rect).
    float digFreqFromX(float x) const
    {
        const float t = clamp01((x - DGX0) / (DGX1 - DGX0));
        return std::pow(10.f, std::log10(kFMin) + t * (std::log10(kFMax) - std::log10(kFMin)));
    }

    // Musical note name for a frequency, ported verbatim from JUCE
    // EQGraphicDisplay.cpp frequencyToNoteName (A4 = 440 Hz, +/- cents suffix).
    static void freqToNoteName(char* buf, size_t n, float hz)
    {
        if (hz <= 0.f) { if (n) buf[0] = '\0'; return; }
        static const char* names[12] = { "C","C#","D","D#","E","F","F#","G","G#","A","A#","B" };
        const float midi   = 12.f * std::log2(hz / 440.f) + 69.f;
        const int   rounded = (int)std::lround(midi);
        const int   cents   = (int)std::lround((midi - (float)rounded) * 100.f);
        const int   idx     = ((rounded % 12) + 12) % 12;
        const int   octave  = (rounded / 12) - 1;
        if (cents != 0) std::snprintf(buf, n, "%s%d %s%dc", names[idx], octave, cents > 0 ? "+" : "", cents);
        else            std::snprintf(buf, n, "%s%d", names[idx], octave);
    }

    // Context-menu band type name (matches JUCE showBandContextMenu :1871-1898).
    const char* digBandTypeName(int b) const
    {
        if (b == 0) return "High-Pass";
        if (b == 7) return "Low-Pass";
        const int shape = (int)std::lround(values[mqidx::shape(b)]);
        if (b == 1) { static const char* n[3] = { "Low Shelf", "Peaking", "High-Pass" }; return n[shape < 0 ? 0 : (shape > 2 ? 2 : shape)]; }
        if (b == 6) { static const char* n[3] = { "High Shelf", "Peaking", "Low-Pass" }; return n[shape < 0 ? 0 : (shape > 2 ? 2 : shape)]; }
        static const char* n[4] = { "Parametric", "Notch", "Band Pass", "Tilt Shelf" };
        return n[shape < 0 ? 0 : (shape > 3 ? 3 : shape)];
    }

    // Write + notify one param, wrapped in a begin/end edit gesture.
    void setParamNotify(uint32_t id, float v)
    {
        editParameter(id, true); values[id] = v; setParameterValue(id, v); editParameter(id, false);
    }

    // Params that a real A/B compare must NOT swap. The character/skin selector
    // (eq_type) is excluded so an A/B click always compares WITHIN the current
    // view instead of yanking the user into another skin. Multi-Q's DAF param
    // table has no output-only/meter params (metering is via the spectrum
    // bridge, not automation), so nothing else needs skipping.
    static bool abSkipParam(uint32_t i) { return i == (uint32_t)kParamEqType; }

    // Real A/B compare (JUCE MultiQEditor::toggleDigitalAB / toggleBritishAB):
    // hold two full parameter snapshots and swap the LIVE params to the other
    // bank on click. Shared by the Digital, British and Tube headers.
    //   - First use: seed BOTH banks from the current state, so A==B until the
    //     user edits something (exactly like JUCE, where B starts as a copy of A).
    //   - Click: save the current live values[] into the active bank, flip the
    //     active bank, then LOAD the other bank by pushing every param through
    //     the host (begin/set/end). setParamNotify writes values[] too, so the
    //     graph + every control reflect the loaded bank on the same frame.
    void toggleAB()
    {
        if (!abInit_)
        {
            for (uint32_t i = 0; i < kParamCount; ++i)
                abBankA_[i] = abBankB_[i] = values[i];
            abInit_ = true;
        }
        // 1) snapshot the CURRENT live state into the active bank
        float* active = abIsA_ ? abBankA_ : abBankB_;
        for (uint32_t i = 0; i < kParamCount; ++i)
            active[i] = values[i];
        // 2) flip, then 3) load the other bank into the live params
        abIsA_ = !abIsA_;
        const float* load = abIsA_ ? abBankA_ : abBankB_;
        for (uint32_t i = 0; i < kParamCount; ++i)
        {
            if (abSkipParam(i)) continue;
            if (load[i] != values[i])
                setParamNotify(i, load[i]);   // pushes host + updates values[] now
        }
    }

    // Reset a band to defaults. Alt-drag reset (JUCE :1315-1318) keeps the shape;
    // double-click / "Reset to Default" (JUCE :1484-1496) also zeroes the shape.
    void digResetBand(int b, bool resetShape)
    {
        setParamNotify((uint32_t)mqidx::freq(b), mqDef(mqidx::freq(b)));
        if (mqidx::gain(b) >= 0) setParamNotify((uint32_t)mqidx::gain(b), 0.f);
        setParamNotify((uint32_t)mqidx::q(b), 0.71f);
        if (resetShape && mqidx::shape(b) >= 0) setParamNotify((uint32_t)mqidx::shape(b), 0.f);
        selectedBand_ = b;
    }

    // Double-click on empty graph = JUCE "spectrum grab" (:1500-1563): enable the
    // DISABLED parametric band (index 2..5) whose DEFAULT freq is nearest the click
    // (log2 distance), force it to peaking, and drop it at the clicked freq/gain.
    void digSpectrumGrab(ImVec2 mp)
    {
        if (mp.x < DGX0 || mp.x > DGX1 || mp.y < DGY0 || mp.y > DGY1) return;
        const float clickFreq = digFreqFromX(mp.x);
        const float clickGain = digDbFromY(mp.y);
        int   band = -1;
        float best = 1e30f;
        for (int i = 2; i <= 5; ++i)
        {
            if (values[mqidx::enabled(i)] < 0.5f)
            {
                const float d = std::fabs(std::log2(clickFreq) - std::log2(mqDef(mqidx::freq(i))));
                if (d < best) { best = d; band = i; }
            }
        }
        if (band < 0) return;                             // all parametric bands live
        setParamNotify((uint32_t)mqidx::enabled(band), 1.f);
        setParamNotify((uint32_t)mqidx::shape(band), 0.f);   // peaking first (else gain no-ops)
        float f = clickFreq < kFMin ? kFMin : (clickFreq > kFMax ? kFMax : clickFreq);
        setParamNotify((uint32_t)mqidx::freq(band), f);
        float g = clickGain < -24.f ? -24.f : (clickGain > 24.f ? 24.f : clickGain);
        setParamNotify((uint32_t)mqidx::gain(band), g);
        setParamNotify((uint32_t)mqidx::q(band), 0.71f);
        selectedBand_ = band;
    }

    //---- Solo write/read bridge (weak-guarded like the meter/dyn-gain bridge) ----
    int digSoloBand()
    {
       #if DAF_PLUGIN_WANT_DIRECT_ACCESS
        if (multiQGetSoloBand != nullptr)
            if (void* inst = getPluginInstancePointer()) return multiQGetSoloBand(inst);
       #endif
        return -1;
    }
    bool digSoloDelta()
    {
       #if DAF_PLUGIN_WANT_DIRECT_ACCESS
        if (multiQGetSoloDelta != nullptr)
            if (void* inst = getPluginInstancePointer()) return multiQGetSoloDelta(inst);
       #endif
        return false;
    }
    void digSetSolo(int band, bool delta)
    {
       #if DAF_PLUGIN_WANT_DIRECT_ACCESS
        if (multiQSetSolo != nullptr)
            if (void* inst = getPluginInstancePointer()) multiQSetSolo(inst, band, delta);
       #else
        (void)band; (void)delta;
       #endif
    }

    //========================================================================
    // MATCH — spectrum-learn bridge (weak-guarded like the meter/solo bridge)
    //========================================================================
    // True only when the same-process DSP bridge is reachable (single binary).
    // In the split LV2 UI the weak symbols resolve to null -> controls grey out.
    bool matchBridge()
    {
       #if DAF_PLUGIN_WANT_DIRECT_ACCESS
        return multiQMatchClear != nullptr && getPluginInstancePointer() != nullptr;
       #endif
        return false;
    }
    bool matchLearningCurrent()
    {
       #if DAF_PLUGIN_WANT_DIRECT_ACCESS
        if (multiQMatchIsLearningCurrent != nullptr)
            if (void* i = getPluginInstancePointer()) return multiQMatchIsLearningCurrent(i);
       #endif
        return false;
    }
    bool matchLearningReference()
    {
       #if DAF_PLUGIN_WANT_DIRECT_ACCESS
        if (multiQMatchIsLearningReference != nullptr)
            if (void* i = getPluginInstancePointer()) return multiQMatchIsLearningReference(i);
       #endif
        return false;
    }
    bool matchHasCurrent()
    {
       #if DAF_PLUGIN_WANT_DIRECT_ACCESS
        if (multiQMatchHasCurrent != nullptr)
            if (void* i = getPluginInstancePointer()) return multiQMatchHasCurrent(i);
       #endif
        return false;
    }
    bool matchHasReference()
    {
       #if DAF_PLUGIN_WANT_DIRECT_ACCESS
        if (multiQMatchHasReference != nullptr)
            if (void* i = getPluginInstancePointer()) return multiQMatchHasReference(i);
       #endif
        return false;
    }
    bool matchHasCorrection()
    {
       #if DAF_PLUGIN_WANT_DIRECT_ACCESS
        if (multiQMatchHasCorrection != nullptr)
            if (void* i = getPluginInstancePointer()) return multiQMatchHasCorrection(i);
       #endif
        return false;
    }
    int matchFrames()
    {
       #if DAF_PLUGIN_WANT_DIRECT_ACCESS
        if (multiQMatchFrameCount != nullptr)
            if (void* i = getPluginInstancePointer()) return multiQMatchFrameCount(i);
       #endif
        return 0;
    }
    void matchStartCurrent(bool on)
    {
       #if DAF_PLUGIN_WANT_DIRECT_ACCESS
        if (multiQMatchStartLearnCurrent != nullptr)
            if (void* i = getPluginInstancePointer()) multiQMatchStartLearnCurrent(i, on);
       #else
        (void)on;
       #endif
    }
    void matchStartReference(bool on)
    {
       #if DAF_PLUGIN_WANT_DIRECT_ACCESS
        if (multiQMatchStartLearnReference != nullptr)
            if (void* i = getPluginInstancePointer()) multiQMatchStartLearnReference(i, on);
       #else
        (void)on;
       #endif
    }
    void matchCompute()
    {
       #if DAF_PLUGIN_WANT_DIRECT_ACCESS
        if (multiQMatchCompute != nullptr)
            if (void* i = getPluginInstancePointer()) multiQMatchCompute(i);
       #endif
    }
    void matchClear()
    {
       #if DAF_PLUGIN_WANT_DIRECT_ACCESS
        if (multiQMatchClear != nullptr)
            if (void* i = getPluginInstancePointer()) multiQMatchClear(i);
       #endif
    }
    // Fill `out[0..n-1]` with dB values for which: 0 current, 1 reference, 2 correction.
    // out[k] is FFT bin k (n == kMatchBins == full spectrum). Returns false if the
    // bridge is unavailable (caller skips the curve).
    bool matchGetCurve(int which, float* out, int n)
    {
       #if DAF_PLUGIN_WANT_DIRECT_ACCESS
        if (void* i = getPluginInstancePointer())
        {
            if (which == 0 && multiQMatchGetCurrentDb    != nullptr) { multiQMatchGetCurrentDb(i, out, n);    return true; }
            if (which == 1 && multiQMatchGetReferenceDb  != nullptr) { multiQMatchGetReferenceDb(i, out, n);  return true; }
            if (which == 2 && multiQMatchGetCorrectionDb != nullptr) { multiQMatchGetCorrectionDb(i, out, n); return true; }
        }
       #else
        (void)which; (void)out; (void)n;
       #endif
        return false;
    }

    // Cross-mode transfer: bake the current British / Tube / Match curve into the
    // Digital 8-band parameters, then switch EQ Type to Digital. A verbatim port
    // of MultiQ::transferCurrentEQToDigital() (MultiQ.cpp:2557) — same band
    // mapping, scale factors and fit. JUCE writes normalised APVTS values; the DAF
    // shell stores RAW values, so we write raw (clamped to each param's range).
    // mqidx bands are 0-based: JUCE "Band N" == mqidx band N-1.
    void transferCurrentEQToDigital()
    {
        const int mode = (int)std::lround(values[kParamEqType]);
        // clamp raw v to param idx's declared range, write + notify host.
        auto setRaw = [&](uint32_t idx, float v) {
            const MqParam& mp = kMqParams[idx];
            setParamNotify(idx, v < mp.min ? mp.min : (v > mp.max ? mp.max : v));
        };
        // A band the transfer turns on plays the transferred curve and nothing else: what was
        // set on it before (gain inversion, phase, pan, saturation, dynamics) goes back to its
        // default, or an inverted band would turn a cut into a boost. Its routing is Stereo:
        // the British, Tube and Match characters act on both channels in every processing
        // mode, where a Global band would follow a Left, Right, Mid or Side mode.
        constexpr float kRoutingStereo = 1.f;   // mqp::kRouting: Global, Stereo, Left, Right, Mid, Side
        auto enable = [&](int b, bool on)
        {
            setRaw(mqidx::enabled(b), on ? 1.f : 0.f);
            if (! on) return;
            setRaw(mqidx::routing(b), kRoutingStereo);
            for (int idx : { mqidx::satType(b), mqidx::invert(b), mqidx::phaseInvert(b),
                             mqidx::pan(b), mqidx::dynEnabled(b) })
                if (idx >= 0) setRaw((uint32_t)idx, kMqParams[idx].def);
        };

        if (mode == kBritishModeIndex)
        {
            // Band 1 (mqidx 0): HPF
            const bool hpfOn = values[kParamBritishHpfEnabled] > 0.5f;
            enable(0, hpfOn);
            if (hpfOn) setRaw(mqidx::freq(0), values[kParamBritishHpfFreq]);

            // Band 2 (mqidx 1): Low Shelf <- British LF (shelf, or bell if lf_bell)
            const float lfGain = values[kParamBritishLfGain];
            enable(1, std::abs(lfGain) > 0.1f);
            setRaw(mqidx::freq(1), values[kParamBritishLfFreq]);
            setRaw(mqidx::gain(1), lfGain);
            setRaw(mqidx::shape(1), values[kParamBritishLfBell] > 0.5f ? 1.f : 0.f);

            // Band 3 (mqidx 2): Parametric <- British LMF
            const float lmGain = values[kParamBritishLmGain];
            enable(2, std::abs(lmGain) > 0.1f);
            setRaw(mqidx::freq(2), values[kParamBritishLmFreq]);
            setRaw(mqidx::gain(2), lmGain);
            setRaw(mqidx::q(2), values[kParamBritishLmQ]);
            setRaw(mqidx::shape(2), 0.f);   // Peaking

            enable(3, false);               // Band 4: unused in British mapping

            // Band 5 (mqidx 4): Parametric <- British HMF
            const float hmGain = values[kParamBritishHmGain];
            enable(4, std::abs(hmGain) > 0.1f);
            setRaw(mqidx::freq(4), values[kParamBritishHmFreq]);
            setRaw(mqidx::gain(4), hmGain);
            setRaw(mqidx::q(4), values[kParamBritishHmQ]);
            setRaw(mqidx::shape(4), 0.f);   // Peaking

            enable(5, false);               // Band 6: unused

            // Band 7 (mqidx 6): High Shelf <- British HF
            const float hfGain = values[kParamBritishHfGain];
            enable(6, std::abs(hfGain) > 0.1f);
            setRaw(mqidx::freq(6), values[kParamBritishHfFreq]);
            setRaw(mqidx::gain(6), hfGain);
            setRaw(mqidx::shape(6), values[kParamBritishHfBell] > 0.5f ? 1.f : 0.f);

            // Band 8 (mqidx 7): LPF
            const bool lpfOn = values[kParamBritishLpfEnabled] > 0.5f;
            enable(7, lpfOn);
            if (lpfOn) setRaw(mqidx::freq(7), values[kParamBritishLpfFreq]);

            // Master gain = input + output trim (preserve level intent).
            setRaw(kParamMasterGain, values[kParamBritishInputGain] + values[kParamBritishOutputGain]);
        }
        else if (mode == kTubeModeIndex)
        {
            for (int b = 0; b < 8; ++b) enable(b, false);

            // The bands are read off the Tube networks (MultiQTubeTransfer.hpp): each
            // section's own curve gives its band's frequency, gain and Q.
            // Each Q is the one the band needs at this rate, so Q-Couple (which would scale
            // every Q by the band's gain) goes off with the transfer.
            const duskaudio::tubetransfer::Result t =
                duskaudio::tubetransfer::fromTube(tubeCurveParams(), digitalSampleRate());
            setRaw(kParamQCoupleMode, 0.f);
            auto place = [&](int band, const duskaudio::tubetransfer::Band& src, float shape = 0.f)
            {
                if (! src.on) return;
                enable(band, true);
                setRaw(mqidx::freq(band), src.hz);
                setRaw(mqidx::gain(band), src.gainDb);
                setRaw(mqidx::q(band), src.q);
                setRaw(mqidx::shape(band), shape);
            };
            place(1, t.lowShelf);    // Band 2: low shelf
            place(4, t.highPeak);    // Band 5: high boost
            place(6, t.highShelf);   // Band 7: high shelf
            place(2, t.midLow);      // Bands 3 / 4 / 6: the mid section
            place(3, t.midDip);
            place(5, t.midHigh);
            // Low boost and low cut together leave a dip above the shelf. It takes the first
            // band the other sections are not using (fromTube picks it): Bands 3 / 4 / 6,
            // else Band 5, else Band 7 switched to its Peaking shape.
            static constexpr int kDipBand[6] = { -1, 2, 3, 5, 4, 6 };
            if (t.lowDipSlot >= 1 && t.lowDipSlot <= 5)
                place(kDipBand[t.lowDipSlot], t.lowDip, t.lowDipSlot == 5 ? 1.f : 0.f);
            setRaw(kParamMasterGain, std::clamp(t.masterDb, -24.f, 24.f));
        }
        else if (mode == kMatchModeIndex)
        {
            if (!matchHasCorrection()) return;
            static float corr[kMatchBins];
            if (!matchGetCurve(2, corr, kMatchBins)) return;

            const double sr = digitalSampleRate();
            const float nyquist = (float)(sr * 0.5);
            const float binW = nyquist / (float)(kMatchBins - 1);
            const int minBin = std::max(1, (int)(30.0f / binW));
            const int maxBin = std::min(kMatchBins - 1, (int)(18000.0f / binW));

            for (int b = 0; b < 8; ++b) enable(b, false);

            std::vector<float> residual(corr, corr + kMatchBins);
            struct FB { float freq, gain, q; };
            std::vector<FB> fitted;

            // Peaking-EQ magnitude (dB) — identical RBJ form to the JUCE fitter.
            auto peakMagDB = [&](float fc, float gDB, float Q, float f) -> float {
                if (f <= 0.f || fc <= 0.f || Q <= 0.f) return 0.f;
                const double A = std::pow(10.0, (double)gDB / 40.0);
                const double w0 = 2.0 * 3.14159265358979323846 * fc / sr, we = 2.0 * 3.14159265358979323846 * f / sr;
                const double cw0 = std::cos(w0), sw0 = std::sin(w0), alpha = sw0 / (2.0 * Q);
                const double b0 = 1.0 + alpha * A, b1 = -2.0 * cw0, b2 = 1.0 - alpha * A;
                const double a0 = 1.0 + alpha / A, a1 = -2.0 * cw0, a2 = 1.0 - alpha / A;
                const double cw = std::cos(we), sw = std::sin(we), c2 = std::cos(2*we), s2 = std::sin(2*we);
                const double nr = b0 + b1*cw + b2*c2, ni = -(b1*sw + b2*s2);
                const double dr = a0 + a1*cw + a2*c2, di = -(a1*sw + a2*s2);
                const double dm = dr*dr + di*di;
                return dm < 1e-30 ? 0.f : (float)(10.0 * std::log10((nr*nr + ni*ni) / dm));
            };

            for (int iter = 0; iter < 6; ++iter)
            {
                int peakBin = minBin; float peakAbs = 0.f;
                for (int k = minBin; k <= maxBin; ++k)
                    if (std::abs(residual[k]) > peakAbs) { peakAbs = std::abs(residual[k]); peakBin = k; }
                const float peakFreq = peakBin * binW, peakGain = residual[peakBin];
                if (std::abs(peakGain) < 0.5f) break;

                const float half = peakAbs * 0.5f;
                int lo = peakBin, hi = peakBin;
                for (int k = peakBin - 1; k >= minBin; --k) { if (std::abs(residual[k]) < half) break; lo = k; }
                for (int k = peakBin + 1; k <= maxBin; ++k) { if (std::abs(residual[k]) < half) break; hi = k; }
                const float bwHz = (hi - lo) * binW;
                float Q = bwHz > 1.f ? peakFreq / bwHz : 2.f;
                Q = Q < 0.3f ? 0.3f : (Q > 10.f ? 10.f : Q);
                fitted.push_back({ peakFreq, peakGain, Q });
                for (int k = minBin; k <= maxBin; ++k)
                    residual[k] -= peakMagDB(peakFreq, peakGain, Q, k * binW);
            }

            std::sort(fitted.begin(), fitted.end(), [](const FB& a, const FB& b){ return a.freq < b.freq; });

            // Assign to Digital bands 2..7 (mqidx 1..6); force peaking on the
            // shelf bands (mqidx 1 and 6) so fitted bands act parametric.
            for (int i = 0; i < (int)fitted.size() && i < 6; ++i)
            {
                const int b = i + 1;
                enable(b, true);
                setRaw(mqidx::freq(b), fitted[i].freq);
                setRaw(mqidx::gain(b), fitted[i].gain);
                setRaw(mqidx::q(b), fitted[i].q);
                setRaw(mqidx::shape(b), (b == 1 || b == 6) ? 1.f : 0.f);
            }
        }
        else return;   // Digital: nothing to transfer

        setRaw(kParamEqType, (float)kDigitalModeIndex);
    }

    static int clampIdx(int i, int n) { return i < 0 ? 0 : (i >= n ? n - 1 : i); }

    // Momentary action button with an explicit enabled state (greyed when the
    // bridge is null or a precondition fails, e.g. MATCH before both spectra).
    template <class Fn>
    void matchActionButton(ImDrawList* dl, const char* id, float x0, float y0, float x1, float y1,
                           const char* label, ImU32 bg, bool enabled, Fn onClick)
    {
        const float s = sc();
        const ImVec2 b0 = panel.P(x0, y0), b1 = panel.P(x1, y1);
        ImGui::SetCursorScreenPos(b0);
        ImGui::InvisibleButton(id, ImVec2(b1.x - b0.x, b1.y - b0.y));
        const bool hov = enabled && ImGui::IsItemHovered();
        if (enabled && ImGui::IsItemClicked()) onClick();
        dl->AddRectFilled(b0, b1, enabled ? bg : IM_COL32(38, 38, 41, 255), 4.f * s);
        dl->AddRect(b0, b1, hov ? IM_COL32(200, 200, 205, 220) : IM_COL32(90, 90, 96, 200), 4.f * s, 0, 1.2f * s);
        panel.text(dl, 0.5f * (x0 + x1), y0 + 0.5f * (y1 - y0) - 6.f, 11.f,
                   enabled ? pal().white : IM_COL32(110, 110, 114, 255), label, 0, true);
    }

    //========================================================================
    // MATCH — spectrum-match learn workflow (replaces the dynamics detail panel)
    //========================================================================
    // Uses the same plot rect + log-freq/dB axes as Digital so CURRENT (blue),
    // REFERENCE (green) and CORRECTION (amber) sit on shared axes. Learn/Match/
    // Clear + Limit +/- + Apply + Smoothing wire straight to the committed bridge
    // and the kParamMatch* params. Mirrors JUCE BandDetailPanel::setupMatchControls
    // + EQGraphicDisplay::drawMatchOverlays.
    static constexpr int kMatchBins = 2049;   // == MultiQMatch::NUM_BINS (4096-pt FFT)
    void drawMatch(ImDrawList* dl)
    {
        constexpr float controlsTop = 424.f;
        constexpr float plotBottom = controlsTop - 12.f;
        const float s = sc();
        const bool bridge  = matchBridge();
        const bool learnC  = matchLearningCurrent();
        const bool learnR  = matchLearningReference();
        const bool hasC    = matchHasCurrent();
        const bool hasR    = matchHasReference();
        const bool hasCorr = matchHasCorrection();

        // curve colours (ported from EQGraphicDisplay::drawMatchOverlays)
        const ImU32 curLine = IM_COL32(0x44, 0x88, 0xcc, 0x9a), curFill = IM_COL32(0x44, 0x88, 0xcc, 0x22);
        const ImU32 refLine = IM_COL32(0x44, 0xcc, 0x88, 0x9a), refFill = IM_COL32(0x44, 0xcc, 0x88, 0x22);
        const ImU32 corLine = IM_COL32(0xff, 0xaa, 0x44, 0xe6), corFill = IM_COL32(0xff, 0xaa, 0x44, 0x40);

        // ---- plot frame + background (shared with Digital) ----
        dl->AddRectFilled(panel.P(DGX0 - 3, DGY0 - 3), panel.P(DGX1 + 3, plotBottom + 3), IM_COL32(60, 60, 63, 255), 3.f * s);
        dl->AddRectFilled(panel.P(DGX0, DGY0), panel.P(DGX1, plotBottom), IM_COL32(12, 13, 15, 255));
        dl->PushClipRect(panel.P(DGX0, DGY0), panel.P(DGX1, plotBottom), true);

        // frequency grid (verbatim from drawDigital)
        for (int i = 0; i < (int)(sizeof(kGridF) / sizeof(kGridF[0])); ++i)
        {
            const float x = DGX0 + flog((float)kGridF[i]) * (DGX1 - DGX0);
            dl->AddLine(panel.P(x, DGY0), panel.P(x, plotBottom), IM_COL32(38, 41, 45, 255), 1.f * s);

        }
        // dB grid (uses the shared digY scale so 0 dB is centred)
        {
            const int R = (int)digRangeDb(digRangeIdx);
            const int step = digGridStep();
            for (int db = -R; db <= R; db += step)
            {
                const float y = digY((float)db, plotBottom);
                dl->AddLine(panel.P(DGX0, y), panel.P(DGX1, y),
                            db == 0 ? IM_COL32(64, 68, 74, 255) : IM_COL32(30, 33, 37, 255), 1.f * s);
                char b[8]; std::snprintf(b, sizeof(b), "%+d", db);
                const float size = std::max(9.5f, 8.f / sc());
                // The lowest graduation sits above the frequency labels.
                const float ly = std::clamp(y - size * 0.5f, DGY0 + 1.f, plotBottom - size - std::max(9.f, 9.f / sc()) - 3.f);
                panel.text(dl, DGX0 + 5, ly, size, IM_COL32(150, 154, 160, 255), db == 0 ? "0" : b, -1);
            }
        }

        // ---- the three learned curves ----
        float buf[kMatchBins];
        const double sr = digitalSampleRate();
        float nyq = (float)(sr * 0.5); if (nyq < 1.f) nyq = 22050.f;
        const float binW = nyq / (float)(kMatchBins - 1);
        auto plotCurve = [&](int which, ImU32 lineCol, ImU32 fillCol, bool fromZero)
        {
            if (!matchGetCurve(which, buf, kMatchBins)) return;
            const int N = 320;
            std::vector<ImVec2> line; line.reserve(N);
            for (int i = 0; i < N; ++i)
            {
                const float lx = (float)i / (N - 1);
                const float x  = DGX0 + lx * (DGX1 - DGX0);
                const float f  = std::pow(10.f, std::log10(kFMin) + lx * (std::log10(kFMax) - std::log10(kFMin)));
                int bin = (int)(f / binW); bin = bin < 0 ? 0 : (bin > kMatchBins - 1 ? kMatchBins - 1 : bin);
                line.push_back(panel.P(x, digY(buf[bin], plotBottom)));
            }
            const float baseY = panel.P(0.f, fromZero ? digY(0.f, plotBottom) : plotBottom).y;
            // Adjacent strips share an edge. Edge anti-aliasing would draw a seam at every bin.
            const auto flags = dl->Flags;
            dl->Flags &= ~ImDrawListFlags_AntiAliasedFill;
            for (size_t i = 0; i + 1 < line.size(); ++i)
                dl->AddQuadFilled(line[i], line[i + 1],
                                  ImVec2(line[i + 1].x, baseY), ImVec2(line[i].x, baseY), fillCol);
            dl->Flags = flags;
            dl->AddPolyline(line.data(), (int)line.size(), lineCol, 0, (fromZero ? 2.2f : 1.5f) * s);
        };
        if (hasC)    plotCurve(0, curLine, curFill, false);
        if (hasR)    plotCurve(1, refLine, refFill, false);
        if (hasCorr) plotCurve(2, corLine, corFill, true);
        for (int i = 0; i < IM_ARRAYSIZE(kGridF); ++i)
        {
            const float x = DGX0 + flog(float(kGridF[i])) * (DGX1 - DGX0);
            frequencyLabel(dl, i, x, plotBottom, IM_COL32(168, 172, 178, 255));
        }
        dl->PopClipRect();

        // ---- legend (top-left of plot) ----
        auto legend = [&](float ly, ImU32 c, const char* t, bool lit)
        {
            dl->AddRectFilled(panel.P(DGX0 + 37, ly), panel.P(DGX0 + 51, ly + 8), lit ? c : IM_COL32(70, 72, 76, 255), 1.5f * s);
            panel.text(dl, DGX0 + 57, ly - 1, std::max(9.5f, 8.f / s), lit ? IM_COL32(200, 202, 206, 255) : IM_COL32(120, 122, 126, 255), t, -1);
        };
        legend(DGY0 + 10, curLine, "CURRENT",    hasC);
        legend(DGY0 + 24, refLine, "REFERENCE",  hasR);
        legend(DGY0 + 38, corLine, "CORRECTION", hasCorr);

        // ============ control chassis (replaces the dynamics detail panel) ============
        const float PY0 = controlsTop, PY1 = 662.f, DIVX = 624.f;
        dl->AddRectFilled(panel.P(DGX0, PY0), panel.P(DGX1, PY1), IM_COL32(28, 30, 34, 255), 5.f * s);
        dl->AddRect(panel.P(DGX0, PY0), panel.P(DGX1, PY1), IM_COL32(64, 66, 72, 255), 5.f * s, 0, 1.4f * s);
        dl->AddLine(panel.P(DIVX, PY0 + 12), panel.P(DIVX, PY1 - 12), IM_COL32(50, 52, 58, 255), 1.4f * s);
        panel.text(dl, 0.5f * (DGX0 + DIVX), PY0 + 12, 11.f, IM_COL32(150, 152, 156, 255), "LEARN & MATCH", 0, true);
        panel.text(dl, 0.5f * (DIVX + DGX1), PY0 + 12, 11.f, IM_COL32(150, 152, 156, 255), "CORRECTION", 0, true);

        // ---- learn / match / clear buttons ----
        matchActionButton(dl, "mqlc", 70, 452, 330, 488,
                           learnC ? "STOP" : (hasC ? "CURRENT *" : "LEARN CURRENT"),
                           learnC ? IM_COL32(0xcc, 0x44, 0x44, 255)
                                  : (hasC ? IM_COL32(0x2f, 0x52, 0x70, 255) : IM_COL32(0x2a, 0x3a, 0x4a, 255)),
                           bridge, [this, learnC] { matchStartCurrent(!learnC); });
        matchActionButton(dl, "mqlr", 344, 452, 604, 488,
                           learnR ? "STOP" : (hasR ? "REFERENCE *" : "LEARN REFERENCE"),
                           learnR ? IM_COL32(0xcc, 0x44, 0x44, 255)
                                  : (hasR ? IM_COL32(0x2e, 0x66, 0x48, 255) : IM_COL32(0x2a, 0x4a, 0x3a, 255)),
                           bridge, [this, learnR] { matchStartReference(!learnR); });

        const bool canMatch = bridge && hasC && hasR;
        matchActionButton(dl, "mqcompute", 70, 500, 330, 536, "MATCH",
                           hasCorr ? IM_COL32(0xcc, 0x88, 0x44, 255) : IM_COL32(0x5a, 0x40, 0x30, 255),
                           canMatch, [this] { matchCompute(); });
        matchActionButton(dl, "mqclear", 344, 500, 604, 536, "CLEAR",
                           IM_COL32(0x4a, 0x4a, 0x4a, 255), bridge, [this] { matchClear(); });

        // ---- live learning status ----
        char sb[48];
        if (learnC || learnR)
        {
            std::snprintf(sb, sizeof(sb), "%d frames", matchFrames());
            panel.text(dl, 74, 556, 12.f, IM_COL32(232, 224, 120, 255), sb, -1, true);
        }
        else if (!bridge)
            panel.text(dl, 74, 556, 11.f, IM_COL32(150, 152, 156, 255), "Match bridge unavailable (split UI)", -1);
        else
            panel.text(dl, 74, 556, 11.f, hasCorr ? IM_COL32(255, 170, 80, 255) : IM_COL32(140, 142, 146, 255),
                       hasCorr ? "Correction ready" : "Play audio, then Learn", -1);

        panel.text(dl, 74, 578, 10.5f, hasC ? IM_COL32(90, 150, 210, 255) : IM_COL32(112, 114, 118, 255),
                   hasC ? "Current: captured" : "Current: --", -1);
        panel.text(dl, 320, 578, 10.5f, hasR ? IM_COL32(90, 200, 150, 255) : IM_COL32(112, 114, 118, 255),
                   hasR ? "Reference: captured" : "Reference: --", -1);

        // ---- correction settings (right column) ----
        const ImU32 faceCol = IM_COL32(58, 78, 104, 255);
        panel.text(dl, 700, 452, 10.f, IM_COL32(150, 152, 156, 255), "APPLY", 0, true);
        if (panel.knob("mqapply", kParamMatchApply, -100.f, 100.f, 700, 512, 30,
                       values[kParamMatchApply], mqDef(kParamMatchApply), false, true,
                       "%.0f", "%", faceCol, false, true,
                       "Apply amount: 100% full correction, 0% bypass, negative inverts", false, 1.f, 0.f, "APPLY")
            && hasCorr)
            matchCompute();

        panel.text(dl, 840, 452, 10.f, IM_COL32(150, 152, 156, 255), "SMOOTHING", 0, true);
        if (panel.knob("mqsmooth", kParamMatchSmoothing, 1.f, 24.f, 840, 512, 30,
                       values[kParamMatchSmoothing], mqDef(kParamMatchSmoothing), false, true,
                       "%.0f", " st", faceCol, false, true,
                       "Smoothing width in semitones (12 = 1 octave)", false, 1.f, 0.f, "SMOOTHING")
            && hasCorr)
            matchCompute();

        if (panel.toggle("mqlimb", kParamMatchLimitBoost, 646, 576, 762, 600,
                         values[kParamMatchLimitBoost], "LIMIT +") && hasCorr)
            matchCompute();
        if (panel.toggle("mqlimc", kParamMatchLimitCut, 778, 576, 894, 600,
                         values[kParamMatchLimitCut], "LIMIT -") && hasCorr)
            matchCompute();
    }

    // Right-click band context menu (JUCE showBandContextMenu :1860-2012). Opened
    // with band=digCtxBand_ (>=0 over a node, -1 over empty graph). Undo/Redo are
    // omitted: DAF param edits are host-undoable, so there is no internal stack.
    void digDrawContextMenu()
    {
        ImGui::PushStyleColor(ImGuiCol_PopupBg, IM_COL32(24, 24, 26, 255));
        ImGui::PushStyleColor(ImGuiCol_Text, IM_COL32(222, 224, 228, 255));
        ImGui::PushStyleColor(ImGuiCol_HeaderHovered, IM_COL32(70, 90, 120, 255));
        if (ImGui::BeginPopup("digbandctx"))
        {
            const int  b     = digCtxBand_;
            const int  soloB = digSoloBand();
            const bool delta = digSoloDelta();
            if (b >= 0 && b < 8)
            {
                char hdr[48]; std::snprintf(hdr, sizeof(hdr), "Band %d: %s", b + 1, digBandTypeName(b));
                ImGui::TextDisabled("%s", hdr);
                ImGui::Separator();
                const bool en = values[mqidx::enabled(b)] > 0.5f;
                if (ImGui::MenuItem(en ? "Disable Band" : "Enable Band")) toggleParam(mqidx::enabled(b));
                if (ImGui::MenuItem("Reset to Default", nullptr, false, en)) digResetBand(b, true);
                ImGui::Separator();
                const bool soloOn  = (soloB == b && !delta);
                const bool deltaOn = (soloB == b && delta);
                if (ImGui::MenuItem("Solo This Band", nullptr, soloOn, en))       digSetSolo(soloOn  ? -1 : b, false);
                if (ImGui::MenuItem("Delta Solo (Listen)", nullptr, deltaOn, en)) digSetSolo(deltaOn ? -1 : b, true);
                if (soloB >= 0 && ImGui::MenuItem("Un-solo"))                      digSetSolo(-1, false);
                ImGui::Separator();
            }
            if (ImGui::MenuItem("Enable All Bands"))  for (int i = 0; i < 8; ++i) setParamNotify((uint32_t)mqidx::enabled(i), 1.f);
            if (ImGui::MenuItem("Disable All Bands")) for (int i = 0; i < 8; ++i) setParamNotify((uint32_t)mqidx::enabled(i), 0.f);
            ImGui::EndPopup();
        }
        ImGui::PopStyleColor(3);
    }

    // Free-hover readout + crosshair (JUCE :327-386): shown whenever the cursor is
    // inside the plot and no node is being dragged. Four lines: frequency, musical
    // note, cursor dB, live composite EQ response dB at that frequency.
    void digDrawHoverReadout(ImDrawList* dl)
    {
        if (dragBand_ >= 0 || ImGui::IsPopupOpen("digbandctx")) return;
        const ImVec2 mp = invP(ImGui::GetMousePos());
        if (mp.x < DGX0 || mp.x > DGX1 || mp.y < DGY0 || mp.y > DGY1) return;

        const float s = sc();
        const float freq  = digFreqFromX(mp.x);
        const float curDb = digDbFromY(mp.y);
        const float eqDb  = digitalResponseDb(freq);

        // faint crosshair
        dl->PushClipRect(panel.P(DGX0, DGY0), panel.P(DGX1, DGY1), true);
        dl->AddLine(panel.P(mp.x, DGY0), panel.P(mp.x, DGY1), IM_COL32(255, 255, 255, 32), 1.f * s);
        dl->AddLine(panel.P(DGX0, mp.y), panel.P(DGX1, mp.y), IM_COL32(255, 255, 255, 32), 1.f * s);
        dl->PopClipRect();

        char l1[24], l2[24], l3[24], l4[24];
        if (freq >= 1000.f) std::snprintf(l1, sizeof(l1), "%.2f kHz", freq / 1000.f);
        else                std::snprintf(l1, sizeof(l1), "%d Hz", (int)freq);
        freqToNoteName(l2, sizeof(l2), freq);
        std::snprintf(l3, sizeof(l3), "%s%.1f dB", curDb >= 0.f ? "+" : "", curDb);
        std::snprintf(l4, sizeof(l4), "EQ: %s%.1f dB", eqDb >= 0.f ? "+" : "", eqDb);

        const float boxW = 82.f, boxH = 58.f, padX = 7.f;
        float bx = mp.x + 14.f, by = mp.y - boxH - 6.f;
        if (bx + boxW > DGX1) bx = mp.x - boxW - 6.f;
        if (by < DGY0)        by = mp.y + 14.f;
        const ImVec2 p0 = panel.P(bx, by), p1 = panel.P(bx + boxW, by + boxH);
        dl->AddRectFilled(p0, p1, IM_COL32(16, 16, 20, 221), 4.f * s);
        dl->AddRect(p0, p1, IM_COL32(255, 255, 255, 80), 4.f * s, 0, 1.f * s);
        panel.text(dl, bx + padX, by + 5.f,  9.5f, IM_COL32(221, 221, 221, 255), l1, -1);
        panel.text(dl, bx + padX, by + 18.f, 9.5f, IM_COL32(204, 170, 119, 255), l2, -1);
        panel.text(dl, bx + padX, by + 31.f, 9.5f, IM_COL32(170, 170, 170, 255), l3, -1);
        panel.text(dl, bx + padX, by + 44.f, 9.5f, IM_COL32(136, 204, 255, 255), l4, -1);
    }

    void frequencyLabel(ImDrawList* dl, int i, float x, float bottom, ImU32 colour) const
    {
        const int hz = kGridF[i];
        if (sc() < 0.85f && hz != 20 && hz != 100 && hz != 1000 && hz != 10000 && hz != 20000)
            return;
        const float size = std::max(9.f, 9.f / sc());
        const int align = hz == 20 ? -1 : (hz == 20000 ? 1 : 0);
        panel.text(dl, x - 3.f * align, bottom - size - 2.f, size, colour, kGridFL[i], align);
    }

    void drawDigital(ImDrawList* dl)
    {
        const float s = sc();
        // ---- plot frame + background (spectrum tap not exposed by core -> dark) ----
        dl->AddRectFilled(panel.P(DGX0 - 3, DGY0 - 3), panel.P(DGX1 + 3, DGY1 + 3), IM_COL32(60, 60, 63, 255), 3.f * s);
        dl->AddRectFilled(panel.P(DGX0, DGY0), panel.P(DGX1, DGY1), IM_COL32(12, 13, 15, 255));
        dl->PushClipRect(panel.P(DGX0, DGY0), panel.P(DGX1, DGY1), true);

        // frequency grid — split into MINOR (~7% white) and MAJOR (~12% white)
        // tiers at different opacities (JUCE drawGrid :462-486). Decade lines
        // (100 / 1k / 10k / 20k) are the brighter major tier + carry the label.
        for (int i = 0; i < (int)(sizeof(kGridF) / sizeof(kGridF[0])); ++i)
        {
            const int f = kGridF[i];
            const bool major = (f == 100 || f == 1000 || f == 10000 || f == 20000);
            const float x = DGX0 + flog((float)f) * (DGX1 - DGX0);
            dl->AddLine(panel.P(x, DGY0), panel.P(x, DGY1),
                        major ? IM_COL32(255, 255, 255, 30) : IM_COL32(255, 255, 255, 16), 1.f * s);
            frequencyLabel(dl, i, x, DGY1, major ? IM_COL32(152, 152, 152, 255) : IM_COL32(120, 120, 120, 255));
        }
        // piano strip along the bottom of the plot: white/black key ticks with C
        // labels (JUCE drawPianoOverlay :569-636). MIDI 24 (C1) .. 108 (C8); black
        // keys short/dim, white keys medium, C keys full height + label. Sits just
        // above the frequency-axis labels; kept subtle so it reads behind curves.
        {
            static const bool  kBlack[12] = { false,true,false,true,false,false,true,false,true,false,true,false };
            const float stripH = 11.f, stripY = DGY1 - std::max(9.f, 9.f / s) - 4.f - stripH;
            dl->AddRectFilled(panel.P(DGX0, stripY), panel.P(DGX1, stripY + stripH), IM_COL32(0, 0, 0, 32));
            dl->AddLine(panel.P(DGX0, stripY), panel.P(DGX1, stripY), IM_COL32(255, 255, 255, 32), 0.5f * s);
            for (int midi = 24; midi <= 108; ++midi)
            {
                const float freq = 440.f * std::pow(2.f, (midi - 69) / 12.f);
                if (freq < kFMin || freq > kFMax) continue;
                const float x = DGX0 + flog(freq) * (DGX1 - DGX0);
                const int   noteInOct = midi % 12;
                if (noteInOct == 0)   // C — full-height tick + label
                {
                    dl->AddLine(panel.P(x, stripY), panel.P(x, stripY + stripH), IM_COL32(255, 255, 255, 96), 1.f * s);
                    char lb[8]; std::snprintf(lb, sizeof(lb), "C%d", (midi / 12) - 1);
                    if (s >= 0.85f) panel.text(dl, x + 2.f, stripY + 1.f, 7.5f, IM_COL32(153, 153, 153, 210), lb, -1);
                }
                else if (kBlack[noteInOct])
                    dl->AddLine(panel.P(x, stripY + stripH * 0.5f), panel.P(x, stripY + stripH), IM_COL32(255, 255, 255, 32), 0.5f * s);
                else
                    dl->AddLine(panel.P(x, stripY + stripH * 0.3f), panel.P(x, stripY + stripH), IM_COL32(255, 255, 255, 48), 0.5f * s);
            }
        }
        // dB grid — horizontal ladder (step per scale). The 0 dB line gets a soft
        // white glow underlay + brighter core (JUCE drawGrid :495-504).
        {
            const int R = (int)digRangeDb(digRangeIdx);
            const int step = digGridStep();
            for (int db = -R; db <= R; db += step)
            {
                const float y = digY((float)db);
                if (db == 0)
                {
                    dl->AddLine(panel.P(DGX0, y), panel.P(DGX1, y), IM_COL32(255, 255, 255, 14), 2.5f * s); // glow
                    dl->AddLine(panel.P(DGX0, y), panel.P(DGX1, y), IM_COL32(255, 255, 255, 64), 1.f * s);  // core
                }
                else
                    dl->AddLine(panel.P(DGX0, y), panel.P(DGX1, y), IM_COL32(255, 255, 255, 16), 1.f * s);
                char b[8]; std::snprintf(b, sizeof(b), "%+d", db);
                const float size = std::max(9.5f, 8.f / sc());
                // The lowest graduation sits above the frequency labels.
                const float ly = std::clamp(y - size * 0.5f, DGY0 + 1.f, DGY1 - size - std::max(9.f, 9.f / sc()) - 3.f);
                panel.text(dl, DGX0 + 5, ly, size, IM_COL32(150, 154, 160, 255), db == 0 ? "0" : b, -1);
            }
        }

        // live spectrum analyzer behind the response curves (dim, subtle). Gated by
        // the Analyzer ENABLE param (JUCE analyzerEnabled); pre/post, resolution,
        // smoothing, decay, peak-hold + freeze are all driven from the toolbar.
        if (values[kParamAnalyzerEnabled] > 0.5f)
            drawDigitalSpectrum(dl, DGX0, DGY0, DGX1, DGY1);

        // read + smooth the live per-band dynamic-EQ gains for the moving overlay
        updateDynGains();

        // per-band ghost curves (dim) then composite (bright)
        const double sr = digitalSampleRate();
        const int N = 300;
        auto freqAt = [](float lx) { return std::pow(10.f, std::log10(kFMin) + lx * (std::log10(kFMax) - std::log10(kFMin))); };
        for (int b = 0; b < 8; ++b)
        {
            if (values[mqidx::enabled(b)] < 0.5f) continue;
            std::vector<ImVec2> gp; gp.reserve(N);
            for (int i = 0; i < N; ++i)
            {
                const float lx = (float)i / (N - 1);
                const float db = 20.f * std::log10((float)std::max(digitalBandMag(b, freqAt(lx), sr), 1e-6));
                float y = digY(db);
                gp.push_back(panel.P(DGX0 + lx * (DGX1 - DGX0), y));
            }
            const ImU32 col = kDigitalBandCol[b];
            dl->AddPolyline(gp.data(), (int)gp.size(), (col & 0x00FFFFFF) | 0x50000000, 0, 1.2f * s);
        }
        std::vector<ImVec2> pts; pts.reserve(N);
        for (int i = 0; i < N; ++i)
        {
            const float lx = (float)i / (N - 1);
            float y = digY(digitalResponseDb(freqAt(lx)));
            pts.push_back(panel.P(DGX0 + lx * (DGX1 - DGX0), y));
        }
        dl->AddPolyline(pts.data(), (int)pts.size(), IM_COL32(236, 236, 236, 255), 0, 2.2f * s);

        // animated DYNAMIC response overlay: recompute the composite with each
        // dyn-enabled band shifted by its live dyn-gain, and draw it (orange, with
        // a translucent fill between static and dynamic) so the band visibly moves
        // as it compresses. Mirrors JUCE EQGraphicDisplay's dynamic curve.
        {
            bool anyDyn = false;
            for (int b = 0; b < 8; ++b)
                if (values[mqidx::enabled(b)] > 0.5f && values[mqidx::dynEnabled(b)] > 0.5f
                    && std::abs(smoothedDynGain_[b]) > 0.05f) { anyDyn = true; break; }
            if (anyDyn)
            {
                std::vector<ImVec2> dp; dp.reserve(N);
                for (int i = 0; i < N; ++i)
                {
                    const float lx = (float)i / (N - 1);
                    dp.push_back(panel.P(DGX0 + lx * (DGX1 - DGX0), digY(digitalResponseDbDyn(freqAt(lx)))));
                }
                for (size_t i = 0; i + 1 < dp.size(); ++i)
                    dl->AddQuadFilled(pts[i], pts[i + 1], dp[i + 1], dp[i], IM_COL32(255, 136, 68, 45));
                dl->AddPolyline(dp.data(), (int)dp.size(), IM_COL32(255, 150, 90, 235), 0, 2.0f * s);
            }
        }

        // DYN threshold (JUCE EQGraphicDisplay.cpp:226-253): a faint orange "over-
        // threshold" wash from the top of the plot down to the threshold's dB Y, a
        // solid orange line at that Y (value-driven via digY(thr)), and a right-
        // aligned "T: N dB" readout sitting on the line.
        if (values[mqidx::dynEnabled(selectedBand_)] > 0.5f)
        {
            const float thr = values[mqidx::dynThreshold(selectedBand_)];
            const float ty = digY(thr);
            if (ty > DGY0 + 1.f && ty < DGY1 - 1.f)
            {
                dl->AddRectFilled(panel.P(DGX0, DGY0), panel.P(DGX1, ty), IM_COL32(255, 136, 68, 13)); // a0.05 wash
                dl->AddLine(panel.P(DGX0, ty - 1.f), panel.P(DGX1, ty - 1.f), IM_COL32(255, 136, 68, 38), 1.f * s);   // a0.15
                dl->AddLine(panel.P(DGX0, ty + 1.f), panel.P(DGX1, ty + 1.f), IM_COL32(255, 136, 68, 38), 1.f * s);
                dl->AddLine(panel.P(DGX0, ty),        panel.P(DGX1, ty),        IM_COL32(255, 136, 68, 128), 1.2f * s); // a0.5 core
                char tb[24]; std::snprintf(tb, sizeof(tb), "T: %d dB", (int)std::lround(thr));
                panel.text(dl, DGX1 - 6, ty - 14, 10.f, IM_COL32(255, 136, 68, 255), tb, 1, true);
            }
        }
        dl->PopClipRect();

        // ---- draggable band handles ----
        const int soloB = digSoloBand();   // >=0 while a band is soloed (dim others)

        // Full-plot catch-all UNDER the handles: empty-area double-click spectrum-
        // grab + empty right-click menu. AllowOverlap so the handles (submitted
        // after) keep pointer priority; this button only fires on bare graph.
        {
            const ImVec2 bp0 = panel.P(DGX0, DGY0), bp1 = panel.P(DGX1, DGY1);
            ImGui::SetNextItemAllowOverlap();
            ImGui::SetCursorScreenPos(bp0);
            ImGui::InvisibleButton("digplotbg", ImVec2(bp1.x - bp0.x, bp1.y - bp0.y));
            if (ImGui::IsItemHovered())
            {
                if (ImGui::IsMouseDoubleClicked(0)) digSpectrumGrab(invP(ImGui::GetMousePos()));
                else if (ImGui::IsMouseClicked(1)) { digCtxBand_ = -1; ImGui::OpenPopup("digbandctx"); }
            }
        }

        for (int b = 0; b < 8; ++b)
        {
            if (values[mqidx::enabled(b)] < 0.5f) continue;
            // Node Y reflects gain only for peaking shapes (JUCE getControlPoint-
            // Position); shelves/tilt sit on 0 dB even though their gain is drag-
            // able. The DRAG, however, uses digBandDragGain (shelves + tilt too).
            const bool  showGain = digBandCarriesGain(b);
            const float gainVal  = showGain ? values[mqidx::gain(b)] : 0.f;
            const float freqVal  = values[mqidx::freq(b)];
            const bool  dynOn    = values[mqidx::dynEnabled(b)] > 0.5f;
            // Live dynamic offset (JUCE getControlPointPosition adds smoothedDynamic-
            // Gains). The node + its hit target follow the MOVED position so grabbing
            // the visible node works; the drag is relative, so the dyn bounce never
            // fights an active drag. hyStatic marks where the node rests (ghost).
            const float dynOff  = dynOn ? smoothedDynGain_[b] : 0.f;
            const float hx = DGX0 + flog(freqVal) * (DGX1 - DGX0);
            const float hyStatic = digY(gainVal);
            const float hy = digY(gainVal + dynOff);
            const ImVec2 hc = panel.P(hx, hy);
            const float hit = 11.f * s;
            char id[16]; std::snprintf(id, sizeof(id), "dh%d", b);
            ImGui::SetCursorScreenPos(ImVec2(hc.x - hit, hc.y - hit));
            ImGui::InvisibleButton(id, ImVec2(2.f * hit, 2.f * hit));
            const bool hov = ImGui::IsItemHovered(), act = ImGui::IsItemActive();

            // ---- drag begin: latch mode + start values at mouse-down (JUCE
            // mouseDown :1311-1350). Modifiers are captured ONCE here so releasing
            // a key mid-drag never switches modes. Double-click / Alt reset early.
            if (ImGui::IsItemActivated())
            {
                selectedBand_ = b;   // selecting a handle drives the detail panel
                const ImGuiIO& io = ImGui::GetIO();
                const bool cmd = io.KeyCtrl || io.KeySuper;   // Ctrl(Win/Lin) == Cmd(Mac)
                if (ImGui::IsMouseDoubleClicked(0))
                {
                    digResetBand(b, /*resetShape=*/true);     // JUCE mouseDoubleClick on node
                    digDragMode_ = DigDrag::None;
                }
                else if (io.KeyAlt && !cmd)
                {
                    digResetBand(b, /*resetShape=*/false);    // JUCE Alt reset :1311-1325
                    digDragMode_ = DigDrag::None;
                }
                else
                {
                    if (io.KeyAlt && cmd)  digDragMode_ = DigDrag::QOnly;
                    else if (cmd)          digDragMode_ = DigDrag::GainOnly;
                    else if (io.KeyShift)  digDragMode_ = DigDrag::FreqOnly;
                    else                   digDragMode_ = DigDrag::FreqGain;
                    digDragStartFreq_  = values[mqidx::freq(b)];
                    digDragStartGain_  = (mqidx::gain(b) >= 0) ? values[mqidx::gain(b)] : 0.f;
                    digDragStartQ_     = values[mqidx::q(b)];
                    digDragStartMouse_ = invP(ImGui::GetMousePos());
                    editParameter(mqidx::freq(b), true);
                    if (mqidx::gain(b) >= 0) editParameter(mqidx::gain(b), true);
                    editParameter(mqidx::q(b), true);
                    dragBand_ = b;
                }
            }
            // ---- drag move: relative deltas from mouse-down (JUCE mouseDrag
            // :1370-1435). Ctrl/Cmd held = 10x finer (checked live like JUCE).
            if (act && dragBand_ == b && digDragMode_ != DigDrag::None)
            {
                const ImGuiIO& io = ImGui::GetIO();
                const ImVec2 md = invP(ImGui::GetMousePos());
                const bool  fine = io.KeyCtrl || io.KeySuper;
                float dX = md.x - digDragStartMouse_.x;
                float dY = md.y - digDragStartMouse_.y;
                if (fine) { dX *= 0.1f; dY *= 0.1f; }
                const float plotW = DGX1 - DGX0;
                // Gain delta comes from the (possibly Warped/±60) inverse mapping so
                // the node tracks the cursor exactly. For the linear scales this is
                // identical to the old -(dY/plotH)*span; for Warped it follows the
                // sqrt axis. Fine mode scales the dB delta by 0.1 like freq/Q.
                float gainDelta = digDbFromY(md.y) - digDbFromY(digDragStartMouse_.y);
                if (fine) gainDelta *= 0.1f;
                auto setF = [&](float f) { f = f < kFMin ? kFMin : (f > kFMax ? kFMax : f);
                                           values[mqidx::freq(b)] = f; setParameterValue(mqidx::freq(b), f); };
                auto setG = [&](float g) { if (!digBandDragGain(b)) return;
                                           g = g < -24.f ? -24.f : (g > 24.f ? 24.f : g);
                                           values[mqidx::gain(b)] = g; setParameterValue(mqidx::gain(b), g); };
                auto setQ = [&](float q) { q = q < 0.1f ? 0.1f : (q > 100.f ? 100.f : q);
                                           values[mqidx::q(b)] = q; setParameterValue(mqidx::q(b), q); };
                switch (digDragMode_)
                {
                    case DigDrag::FreqGain:
                        setF(digDragStartFreq_ * std::pow(kFMax / kFMin, dX / plotW));
                        setG(digDragStartGain_ + gainDelta);
                        break;
                    case DigDrag::GainOnly:
                        setG(digDragStartGain_ + gainDelta);
                        break;
                    case DigDrag::FreqOnly:
                        setF(digDragStartFreq_ * std::pow(kFMax / kFMin, dX / plotW));
                        break;
                    case DigDrag::QOnly:
                        setQ(digDragStartQ_ * std::pow(2.f, -dY / 50.f));
                        break;
                    default: break;
                }
            }
            if (ImGui::IsItemDeactivated() && dragBand_ == b)
            {
                editParameter(mqidx::freq(b), false);
                if (mqidx::gain(b) >= 0) editParameter(mqidx::gain(b), false);
                editParameter(mqidx::q(b), false);
                dragBand_ = -1;
                digDragMode_ = DigDrag::None;
            }
            // Right-click a node -> that band's context menu (JUCE :1301-1309).
            if (hov && ImGui::IsMouseClicked(1)) { digCtxBand_ = b; selectedBand_ = b; ImGui::OpenPopup("digbandctx"); }
            // Wheel over a band handle adjusts that band's Q (JUCE
            // EQGraphicDisplay::mouseWheelMove: newQ = Q * 1.15^(wheel*3)).
            if (hov && !act)
            {
                const float wh = ImGui::GetIO().MouseWheel;
                if (wh != 0.f)
                {
                    float qv = values[mqidx::q(b)] * std::pow(1.15f, wh * 3.0f);
                    qv = qv < 0.1f ? 0.1f : (qv > 100.f ? 100.f : qv);
                    editParameter(mqidx::q(b), true);
                    values[mqidx::q(b)] = qv; setParameterValue(mqidx::q(b), qv);
                    editParameter(mqidx::q(b), false);
                    selectedBand_ = b;
                }
            }
            ImU32 col = kDigitalBandCol[b];
            const bool soloDim = (soloB >= 0 && b != soloB);
            const bool soloOn  = (soloB == b);
            if (soloDim) col = (col & 0x00FFFFFF) | 0x55000000;   // dim non-soloed nodes
            const bool sel = (b == selectedBand_);
            const ImU32 colRGB = col & 0x00FFFFFF;
            // Node radius matched to JUCE (EQGraphicDisplay.cpp:908-916): baseRadius
            // 12 px × scale (sel 1.25 / hov 1.15) × flatScale (0.85 when a mid band is
            // within 0.5 dB of 0), converted to the DAF design (×960/1050 ≈ 11 px base).
            const bool  isFlat = !mqidx::isEdge(b) && std::abs(values[mqidx::gain(b)]) < 0.5f;
            const float nodeScale = (sel ? 1.25f : ((hov || act) ? 1.15f : 1.0f)) * (isFlat ? 0.85f : 1.0f);
            const float rr     = 11.0f * nodeScale * s;
            const float ringW  = (sel ? 3.0f : ((hov || act) ? 2.5f : (isFlat ? 1.5f : 2.0f))) * s;
            const float innerR = rr - ringW;

            // ---- STALK: node -> 0 dB line (behind the node; JUCE :819-844) ----
            {
                const ImVec2 z = panel.P(hx, digY(0.f));
                const ImU32 sa = (ImU32)(sel ? 150 : (hov ? 100 : 64)) << 24;
                dl->AddLine(hc, z, colRGB | sa, (sel ? 2.4f : (hov ? 2.0f : 1.5f)) * s);
            }
            // ---- GHOST ring + tether at the static rest position while dynamics
            //      move the node (JUCE :918-934) ----
            if (dynOn && std::abs(dynOff) > 0.5f)
            {
                const ImVec2 gc = panel.P(hx, hyStatic);
                dl->AddLine(gc, hc, colRGB | 0x28000000, 1.0f * s);
                dl->AddCircle(gc, rr * 0.72f, colRGB | 0x40000000, 20, 1.5f * s);
            }
            // ---- soft outer bloom (JUCE EQGraphicDisplay.cpp:936-962): a 3-layer
            //      accent-coloured halo for the selected node, 2 layers on hover,
            //      1 faint layer when the band carries gain ----
            const bool hasGain = !mqidx::isEdge(b) && std::abs(values[mqidx::gain(b)]) > 0.1f;
            if (sel)
            {
                // JUCE radii (EQGraphicDisplay.cpp:938-946): ×2.2 / ×1.7 / ×1.3; alpha
                // kept a touch brighter than JUCE (.20/.33/.50 vs .15/.25/.4).
                dl->AddCircleFilled(hc, rr * 2.2f, colRGB | 0x33000000, 30);
                dl->AddCircleFilled(hc, rr * 1.7f, colRGB | 0x55000000, 30);
                dl->AddCircleFilled(hc, rr * 1.3f, colRGB | 0x80000000, 30);
            }
            else if (hov)
            {
                dl->AddCircleFilled(hc, rr * 1.8f, colRGB | 0x1F000000, 28);   // a0.12
                dl->AddCircleFilled(hc, rr * 1.4f, colRGB | 0x33000000, 28);   // a0.20
            }
            else if (hasGain) dl->AddCircleFilled(hc, rr * 1.5f, colRGB | 0x14000000, 28); // a0.08
            // ---- body: drop shadow, coloured ring, dark centre, rim highlights ----
            dl->AddCircleFilled(ImVec2(hc.x + 1.5f * s, hc.y + 1.5f * s), rr, IM_COL32(0, 0, 0, 110), 24);
            dl->AddCircleFilled(hc, rr, col, 24);
            dl->AddCircleFilled(hc, innerR, IM_COL32(18, 19, 23, 235), 24);
            dl->AddCircle(hc, innerR - 0.5f * s, colRGB | 0x66000000, 24, 0.9f * s);
            dl->AddCircle(hc, rr, IM_COL32(255, 255, 255, (hov || act || sel) ? 235 : 120), 24, sel ? 2.0f * s : 1.5f * s);
            if (sel)    dl->AddCircle(hc, rr + 1.0f * s, IM_COL32(255, 255, 255, 150), 24, 1.2f * s);
            if (soloOn) dl->AddCircle(hc, rr + 4.f * s, IM_COL32(255, 230, 120, 235), 24, 2.0f * s); // solo ring
            // ---- SHAPE GLYPH (or band number) inside the node (JUCE :1008-1101) ----
            digNodeGlyph(dl, b, hx, hy, innerR * 1.1f, (sel ? 2.0f : 1.5f) * s,
                         IM_COL32(236, 238, 242, sel ? 255 : 225));
            // ---- green->yellow DYNAMIC-ACTIVITY ARC around the node (JUCE :1104-1132) ----
            if (dynOn && std::abs(dynOff) > 0.5f)
            {
                const float ng = std::min(std::abs(dynOff) / 24.f, 1.f);
                const float ar = rr + 4.f * s;
                const float a0 = -1.57079633f;                    // top
                const float a1 = a0 + ng * 6.2831853f * 0.8f;     // clockwise sweep
                auto lerpCol = [](ImU32 a, ImU32 bb, float t) {
                    auto ch = [](ImU32 c, int sh) { return (float)((c >> sh) & 0xFF); };
                    const int r  = (int)(ch(a, 0)  + (ch(bb, 0)  - ch(a, 0))  * t);
                    const int gg = (int)(ch(a, 8)  + (ch(bb, 8)  - ch(a, 8))  * t);
                    const int bl = (int)(ch(a, 16) + (ch(bb, 16) - ch(a, 16)) * t);
                    return IM_COL32(r, gg, bl, 255);
                };
                const ImU32 ac = lerpCol(IM_COL32(0, 204, 102, 255), IM_COL32(255, 204, 0, 255), ng * 0.7f);
                dl->PathArcTo(hc, ar, a0, a1, 32); dl->PathStroke((ac & 0x00FFFFFF) | 0x4D000000, 0, 4.5f * s);
                dl->PathArcTo(hc, ar, a0, a1, 32); dl->PathStroke((ac & 0x00FFFFFF) | 0xE6000000, 0, 2.5f * s);
            }
            // Per-node bubble ONLY while dragging (JUCE drag tooltip); free-hover
            // over a node instead shows the 4-line readout below.
            if (act)
            {
                char bub[40];
                if (digBandDragGain(b))
                {
                    const float gv = values[mqidx::gain(b)];
                    std::snprintf(bub, sizeof(bub), values[mqidx::freq(b)] >= 1000.f ? "%.2fk  %+.1f dB" : "%.0f Hz  %+.1f dB",
                                  values[mqidx::freq(b)] >= 1000.f ? values[mqidx::freq(b)] / 1000.f : values[mqidx::freq(b)], gv);
                }
                else
                {
                    std::snprintf(bub, sizeof(bub), values[mqidx::freq(b)] >= 1000.f ? "%.2f kHz  Q %.2f" : "%.0f Hz  Q %.2f",
                                  values[mqidx::freq(b)] >= 1000.f ? values[mqidx::freq(b)] / 1000.f : values[mqidx::freq(b)], values[mqidx::q(b)]);
                }
                panel.valueBubble(hx, hy, 8.f, bub);
            }
        }

        // ---- processing-mode badge: a LEFT/RIGHT/MID/SIDE pill at the plot's
        //      top-right when processing_mode != Stereo (JUCE :259-285). ----
        {
            const int pm = (int)std::lround(values[kParamProcessingMode]);
            if (pm > 0)
            {
                static const char* kPm[5] = { "", "LEFT", "RIGHT", "MID", "SIDE" };
                const char* txt = kPm[pm < 0 ? 0 : (pm > 4 ? 4 : pm)];
                ImFont* f = panel.pickFont(11.f * s);
                const float tw = f->CalcTextSizeA(11.f * s, FLT_MAX, 0.f, txt).x / s + 12.f;
                const float bx = DGX1 - tw - 6.f, by = DGY0 + 6.f, bh = 18.f;
                const ImVec2 p0 = panel.P(bx, by), p1 = panel.P(bx + tw, by + bh);
                dl->AddRectFilled(p0, p1, IM_COL32(26, 26, 46, 204), 4.f * s);
                dl->AddRect(p0, p1, IM_COL32(255, 255, 255, 96), 4.f * s, 0, 1.f * s);
                panel.text(dl, bx + 0.5f * tw, by + 0.5f * bh - 5.5f, 11.f, IM_COL32(255, 255, 255, 221), txt, 0, true);
            }
        }

        digDrawContextMenu();
        digDrawHoverReadout(dl);

        drawEdgeMeters(dl, DGY0, DGY1);
        drawDigitalStrips(dl);
        drawDetailPanel(dl);
    }

    //========================================================================
    // IN/OUT meters flanking the Digital graph or Tube rack. Reuses the
    // same same-process bridge accessors + green->yellow->red look as British.
    //========================================================================
    void drawEdgeMeters(ImDrawList* dl, float top, float bottom)
    {
        float inL = 0, inR = 0, outL = 0, outR = 0;
       #if DAF_PLUGIN_WANT_DIRECT_ACCESS
        if (multiQGetInputPeakL != nullptr) // weak: null in the split LV2 UI
            if (void* inst = getPluginInstancePointer())
            {
                inL  = multiQGetInputPeakL(inst);  inR  = multiQGetInputPeakR(inst);
                outL = multiQGetOutputPeakL(inst); outR = multiQGetOutputPeakR(inst);
            }
       #endif
        panel.text(dl, 0.5f * (DINX0 + DINX1),  top - 11, 9.f, IM_COL32(128, 128, 136, 255), "IN",  0, true);
        panel.text(dl, 0.5f * (DOUTX0 + DOUTX1), top - 11, 9.f, IM_COL32(128, 128, 136, 255), "OUT", 0, true);
        digMeterPair(dl, DINX0, DINX1, top, bottom, inL, inR, 0);
        digMeterPair(dl, DOUTX0, DOUTX1, top, bottom, outL, outR, 2);
        // No numeric dB readout: JUCE Digital meters show only IN/OUT (top) + L/R
        // (bottom); the old readout displayed "-100" at silence and leaked into the graph.
    }

    void digMeterPair(ImDrawList* dl, float x0, float x1, float top, float bottom, float l, float r, int slotBase)
    {
        const float s = sc();
        // JUCE LEDMeter bezel (LEDMeter.cpp:312-323): fill 0x0a0a0a r4, 0x2a2a2a border.
        // Bottom 12px reserved for the L/R labels (LEDMeter.cpp:344-351).
        dl->AddRectFilled(panel.P(x0 - 2, top - 2), panel.P(x1 + 2, bottom + 2), IM_COL32(10, 10, 10, 255), 4.f * s);
        dl->AddRect(panel.P(x0 - 2, top - 2), panel.P(x1 + 2, bottom + 2), IM_COL32(42, 42, 42, 255), 4.f * s, 0, 1.f * s);
        const float labelH = 12.f, gap = 2.f;
        const float barBot = bottom - labelH;
        const float colW = (x1 - x0 - gap) * 0.5f;
        ledMeterBar(dl, x0,              x0 + colW, top, barBot, l, slotBase);
        ledMeterBar(dl, x0 + colW + gap, x1,        top, barBot, r, slotBase + 1);
        panel.text(dl, x0 + 0.5f * colW, barBot + 1.f, 8.f, IM_COL32(150, 150, 150, 160), "L", 0);
        panel.text(dl, x1 - 0.5f * colW, barBot + 1.f, 8.f, IM_COL32(150, 150, 150, 160), "R", 0);
    }

    // Discrete LED-segment meter matching the JUCE shared LEDMeter (LEDMeter.cpp:145-192):
    // 12 segments over -60..+6 dB; zones by index — 0-6 green, 7-9 yellow, 10-11 red;
    // 2px gaps; lit/unlit colors per zone; a single peak-hold segment. `slot` indexes
    // per-channel peak state (0-3 Digital/Tube in/out L/R, 4-7 British in/out L/R).
    void ledMeterBar(ImDrawList* dl, float x0, float x1, float y0, float y1, float lin, int slot)
    {
        const float s  = sc();
        const float db = 20.f * std::log10(lin > 1e-5f ? lin : 1e-5f);
        const float dt = std::min(ImGui::GetIO().DeltaTime, 0.1f);
        if (db > ledPk_[slot]) ledPk_[slot] = db; else ledPk_[slot] -= 18.f * dt;
        if (ledPk_[slot] < -60.f) ledPk_[slot] = -60.f;

        const int   N = 12;
        const float gap = 2.f * s;
        const float baseY = panel.P(0.f, y1).y, topY = panel.P(0.f, y0).y;
        const float segH  = (baseY - topY - gap * (N - 1)) / N;
        const float bx0 = panel.P(x0, 0.f).x, bx1 = panel.P(x1, 0.f).x;
        auto frac = [](float d) { float t = (d + 60.f) / 66.f; return t < 0.f ? 0.f : (t > 1.f ? 1.f : t); };
        const float lv = frac(db) * N, pk = frac(ledPk_[slot]) * N;
        for (int i = 0; i < N; ++i)
        {
            const bool green = i <= 6, yellow = i >= 7 && i <= 9;
            const ImU32 litC = green ? IM_COL32(74, 222, 128, 255) : yellow ? IM_COL32(253, 224, 71, 255) : IM_COL32(248, 113, 113, 255);
            const ImU32 dimC = green ? IM_COL32(13, 42, 18, 255)   : yellow ? IM_COL32(42, 34, 8, 255)    : IM_COL32(42, 13, 13, 255);
            const bool lit  = lv > (float)i + 0.001f;
            const bool isPk = ((int)pk == i) && ledPk_[slot] > -59.5f;
            const float ry1 = baseY - i * (segH + gap);
            const float ry0 = ry1 - segH;
            dl->AddRectFilled(ImVec2(bx0, ry0), ImVec2(bx1, ry1), (lit || isPk) ? litC : dimC, 1.f * s);
        }
    }

    // Format a frequency the JUCE way (BandDetailPanel::formatFreq): int Hz below
    // 1 kHz, 2-dec kHz to 10 kHz, 1-dec kHz above (e.g. "80 Hz", "2.00 kHz", "12.0 kHz").
    static void formatFreqShort(char* buf, size_t n, float f)
    {
        if (f >= 10000.f)     std::snprintf(buf, n, "%.1f kHz", f / 1000.f);
        else if (f >= 1000.f) std::snprintf(buf, n, "%.2f kHz", f / 1000.f);
        else                  std::snprintf(buf, n, "%.0f Hz", f);
    }

    // Band-strip frequency format, verbatim from JUCE BandStripComponent::
    // formatFrequency (:334-341): "10.00 kHz" (>=1k, 2dp), "500 Hz" (>=100, int),
    // "80.0 Hz" (<100, 1dp).
    static void formatFreqStrip(char* buf, size_t n, float f)
    {
        if (f >= 1000.f)     std::snprintf(buf, n, "%.2f kHz", f / 1000.f);
        else if (f >= 100.f) std::snprintf(buf, n, "%.0f Hz", f);
        else                 std::snprintf(buf, n, "%.1f Hz", f);
    }

    // Editable strip field: a small boxed value that types-to-edit on double-click
    // (parse via the shared inline editor, then clamp to the param range + notify the
    // host), and selects the band on a single click. Mirrors JUCE BandStripComponent's
    // double-click-to-type freq/gain/Q labels. Plain numeric entry (no "1.2k" suffix
    // — the shared editor parses with atof; values pre-fill from the current setting).
    void stripField(ImDrawList* dl, const char* id, float x0, float y0, float x1, float y1,
                    int b, uint32_t pid, int fmt, bool en)
    {
        const float s = sc();
        const ImVec2 b0 = panel.P(x0, y0), b1 = panel.P(x1, y1);
        ImGui::SetNextItemAllowOverlap();
        ImGui::SetCursorScreenPos(b0);
        ImGui::InvisibleButton(id, ImVec2(b1.x - b0.x, b1.y - b0.y));
        const bool hov = ImGui::IsItemHovered();
        const bool editing = panel.isEditingValue(id);
        if (!editing)
        {
            if (ImGui::IsItemClicked()) selectedBand_ = b;
            if (hov && ImGui::IsMouseDoubleClicked(0)) { selectedBand_ = b; panel.openValueEdit(id, values[pid]); }
        }
        dl->AddRectFilled(b0, b1, hov ? IM_COL32(40, 40, 46, 255) : IM_COL32(22, 22, 26, 255), 2.f * s);
        dl->AddRect(b0, b1, hov ? IM_COL32(130, 132, 136, 210) : IM_COL32(58, 58, 64, 180), 2.f * s, 0, 1.f * s);
        const float cx = 0.5f * (x0 + x1), cy = 0.5f * (y0 + y1);
        float typed;
        if (panel.valueEdit(id, cx, cy, 0.f, typed))
        {
            const float mn = kMqParams[pid].min, mx = kMqParams[pid].max;
            typed = typed < mn ? mn : (typed > mx ? mx : typed);
            editParameter(pid, true); values[pid] = typed; setParameterValue(pid, typed); editParameter(pid, false);
        }
        else
        {
            char vb[24]; fmtDetail(vb, sizeof(vb), fmt, values[pid]);
            panel.text(dl, cx, cy - 5.f, 9.f, en ? IM_COL32(214, 216, 220, 255) : IM_COL32(120, 122, 126, 255), vb, 0, true);
        }
    }

    // One-row band strip: full-width edge-to-edge cells. Each cell has a band-colour
    // ACCENT BAR on top, "N:Name", a small enable dot (top-right, click toggles), and
    // editable FREQ + Q fields plus a GAIN field (gain bands) or SLOPE selector (HPF/
    // LPF) — all double-click-to-type / click-to-select. Selected cell = brighter bg.
    void drawDigitalStrips(ImDrawList* dl)
    {
        const float s = sc();
        const float cw = (DSTRIP_X1 - DSTRIP_X0) / 8.f;
        const int soloB = digSoloBand();   // >=0 while a band is soloed
        for (int b = 0; b < 8; ++b)
        {
            const float x0 = DSTRIP_X0 + b * cw, x1 = x0 + cw;
            const float cx = 0.5f * (x0 + x1);
            const bool en = values[mqidx::enabled(b)] > 0.5f;
            const bool selCell = (b == selectedBand_);
            const ImU32 col = kDigitalBandCol[b];
            const ImU32 colRGB = col & 0x00FFFFFF;

            // Minimal JUCE cell (BandStripComponent): status dot + "N:Name" + a single
            // frequency value. Q/gain/slope editing lives in the bottom detail panel.
            // Selected cell = band-colour wash (a0.08) + border (a0.2).
            const ImVec2 c0 = panel.P(x0, DSTRIP_Y0), c1 = panel.P(x1, DSTRIP_Y1);
            dl->AddRectFilled(c0, c1, selCell ? (colRGB | 0x14000000) : IM_COL32(28, 28, 32, 255));
            if (selCell) dl->AddRect(c0, c1, colRGB | 0x33000000, 0, 0, 1.f * s);
            if (b > 0) dl->AddLine(panel.P(x0, DSTRIP_Y0), panel.P(x0, DSTRIP_Y1), IM_COL32(16, 16, 18, 255), 1.f * s);

            // band-colour accent bar along the TOP edge (dim when disabled)
            dl->AddRectFilled(panel.P(x0, DSTRIP_Y0), panel.P(x1, DSTRIP_Y0 + 3),
                              en ? col : (colRGB | 0x33000000));

            // whole-cell catch-all: click selects; clicking the status dot toggles enable.
            char cid[16]; std::snprintf(cid, sizeof(cid), "strip%d", b);
            ImGui::SetCursorScreenPos(c0);
            ImGui::InvisibleButton(cid, ImVec2(c1.x - c0.x, c1.y - c0.y));
            if (ImGui::IsItemClicked())
            {
                const ImVec2 md = invP(ImGui::GetMousePos());
                if (md.x <= x0 + 18 && md.y <= DSTRIP_Y0 + 24) toggleParam(mqidx::enabled(b));
                else                                           selectedBand_ = b;
            }

            // status dot (left) — JUCE enable-button 12px dia × 960/1050 ≈ r5.5
            const ImVec2 dc = panel.P(x0 + 10, DSTRIP_Y0 + 15);
            dl->AddCircleFilled(dc, 5.5f * s, en ? col : IM_COL32(64, 64, 64, 255), 18);
            dl->AddCircle(dc, 5.5f * s, IM_COL32(0, 0, 0, 150), 18, 1.f * s);

            // "N:Name" to the right of the dot
            char nm[24]; std::snprintf(nm, sizeof(nm), "%d:%s", b + 1, kDigitalBandShort[b]);
            panel.text(dl, x0 + 19, DSTRIP_Y0 + 8, 11.5f,
                       en ? IM_COL32(196, 196, 198, 255) : IM_COL32(96, 96, 100, 255), nm, -1, true);

            // single frequency value, centred beneath (JUCE strip format)
            char fb[24]; formatFreqStrip(fb, sizeof(fb), values[mqidx::freq(b)]);
            panel.text(dl, cx, DSTRIP_Y0 + 30, 13.f,
                       en ? IM_COL32(232, 232, 232, 255) : IM_COL32(110, 110, 112, 255), fb, 0);

            // Solo reflection: dim non-soloed cells, ring the soloed one gold.
            if (soloB >= 0 && b != soloB) dl->AddRectFilled(c0, c1, IM_COL32(0, 0, 0, 90));
            if (soloB == b)               dl->AddRect(c0, c1, IM_COL32(255, 230, 120, 235), 0, 0, 2.f * s);
        }
    }

    //========================================================================
    // DIGITAL — bottom band-detail panel for the SELECTED band. Mirrors the JUCE
    // BandDetailPanel: band badge + FREQ/Q/GAIN(or SLOPE) + INV/PH/SOLO/routing
    // + PAN + DYNAMICS (THRESH/ATTACK/RELEASE/RANGE/RATIO + DYN). Knob value-arcs
    // + badge use the band colour; the dynamics section dims when DYN is off.
    //========================================================================
    enum DetFmt { FMT_FREQ, FMT_GAIN, FMT_Q, FMT_MS, FMT_DB, FMT_RATIO, FMT_PAN };

    void fmtDetail(char* buf, size_t n, int fmt, float v) const
    {
        switch (fmt)
        {
            case FMT_FREQ:  formatFreqShort(buf, n, v); break;
            case FMT_GAIN:  std::snprintf(buf, n, "%+.1f dB", v); break;
            case FMT_Q:     std::snprintf(buf, n, "%.2f", v); break;
            case FMT_MS:    if (v >= 1000.f) std::snprintf(buf, n, "%.1f s", v / 1000.f);
                            else             std::snprintf(buf, n, "%.0f ms", v); break;
            case FMT_DB:    std::snprintf(buf, n, "%d dB", (int)std::lround(v)); break;
            case FMT_RATIO: std::snprintf(buf, n, "%.1f:1", v); break;
            case FMT_PAN:   { const int p = (int)std::lround(std::fabs(v) * 100.f);
                              if (p == 0) std::snprintf(buf, n, "C");
                              else std::snprintf(buf, n, "%d%s", p, v < 0.f ? "L" : "R"); } break;
            default:        std::snprintf(buf, n, "%.1f", v); break;
        }
    }

    // Band-coloured rotary. logScale drags in log space (freq/Q/attack/release/
    // ratio); linear otherwise (gain/threshold/range/pan). Value drawn inside the
    // cap (JUCE F6 style); label above; dim greys the whole knob (DYN off).
    void detailKnob(ImDrawList* dl, const char* id, float cx, float cy, float R,
                    uint32_t pid, float minV, float maxV, bool logScale,
                    ImU32 capCol, const char* label, int fmt, bool dim)
    {
        const float s = sc();
        const ImVec2 c = panel.P(cx, cy);
        const float RR = R * s;
        const float lmin = std::log10(std::max(1e-4f, minV)), lmax = std::log10(std::max(1e-4f, maxV));
        auto toT = [&](float v) {
            if (logScale) return clamp01((std::log10(std::max(minV, v)) - lmin) / (lmax - lmin));
            return clamp01((v - minV) / (maxV - minV));
        };
        auto toV = [&](float t) {
            if (logScale) return std::pow(10.f, lmin + t * (lmax - lmin));
            return minV + t * (maxV - minV);
        };
        float t = toT(values[pid]);

        // No button while the value field is open over the knob: it would take
        // every click inside the field (see DuskPanel::knob).
        const bool editing = panel.isEditingValue(id);
        bool hov = false, act = false;
        if (!editing)
        {
            ImGui::SetCursorScreenPos(ImVec2(c.x - RR, c.y - RR));
            ImGui::InvisibleButton(id, ImVec2(2.f * RR, 2.f * RR));
            hov = ImGui::IsItemHovered(); act = ImGui::IsItemActive();
        }
        const bool modKey = ImGui::GetIO().KeyCtrl || ImGui::GetIO().KeySuper;
        auto apply = [&](float tt) { const float v = toV(tt); values[pid] = v; setParameterValue(pid, v); };
        if (!editing)
        {
            if (ImGui::IsItemActivated())
            {
                if (modKey) { editParameter(pid, true); values[pid] = mqDef(pid); setParameterValue(pid, mqDef(pid)); editParameter(pid, false); t = toT(values[pid]); stepModReset_ = true; }
                else { editParameter(pid, true); stepDragT = t; stepModReset_ = false; }
            }
            if (act && !stepModReset_)
            {
                const float sp = ImGui::GetIO().KeyShift ? 0.0008f : 0.005f;
                stepDragT = clamp01(stepDragT - ImGui::GetIO().MouseDelta.y * sp);
                t = stepDragT; apply(t);
            }
            if (ImGui::IsItemDeactivated()) { if (!stepModReset_) editParameter(pid, false); stepModReset_ = false; }
            if (!modKey && (hov || act) && ImGui::IsMouseDoubleClicked(0)) { panel.openValueEdit(id, values[pid]); editParameter(pid, false); }
            // Wheel is its OWN branch (never gated by the double-click check) so a
            // scroll frame is never skipped; works even when the knob is dimmed.
            if (hov && !act) { const float wh = ImGui::GetIO().MouseWheel; if (wh != 0.f) { t = clamp01(t + wh * 0.02f); editParameter(pid, true); apply(t); editParameter(pid, false); } }
        }

        // label above
        panel.text(dl, cx, cy - R - 16.f, 11.5f,
                   dim ? IM_COL32(120, 122, 126, 255) : IM_COL32(176, 178, 182, 255), label, 0, true);

        // Flat JUCE F6 knob (F6KnobLookAndFeel.h): dark circular body + one thick
        // value arc in the band accent, ~270° sweep, NO pointer/needle, NO metallic
        // shading. Bipolar params (min<0<max — GAIN/PAN) grow the arc from the
        // 12-o'clock centre; unipolar params fill from the start.
        {
            const bool  bipolar = (minV < 0.f && maxV > 0.f);
            const float ar    = RR - 5.f * s;                          // arc ring just inside the rim
            const float aS    = duskdaf::DuskPanel::knobAngle(0.f);
            const float aE    = duskdaf::DuskPanel::knobAngle(1.f);
            const float aV    = duskdaf::DuskPanel::knobAngle(t);
            const float aMid  = duskdaf::DuskPanel::knobAngle(0.5f);
            const float thick = 4.0f * s;                              // JUCE arcThickness
            auto arc = [&](float a0, float a1, ImU32 col) {
                const int seg = 40;
                ImVec2 prev(c.x + std::sin(a0) * ar, c.y - std::cos(a0) * ar);
                for (int i = 1; i <= seg; ++i) {
                    const float a = a0 + (a1 - a0) * (float)i / seg;
                    const ImVec2 p(c.x + std::sin(a) * ar, c.y - std::cos(a) * ar);
                    dl->AddLine(prev, p, col, thick);
                    prev = p;
                }
            };
            // Flat dark body + subtle 1px ring.
            dl->AddCircleFilled(c, RR, IM_COL32(38, 39, 43, 255), 40);
            dl->AddCircle(c, RR, IM_COL32(26, 26, 29, 255), 40, 1.2f * s);
            // Inactive track (full sweep, JUCE 0xFF3a3a3e*0.6) then the value arc.
            arc(aS, aE, IM_COL32(58, 58, 62, 153));
            const ImU32 arcCol = dim ? IM_COL32(96, 98, 102, 255) : capCol;
            if (bipolar) { if (std::abs(t - 0.5f) > 0.001f) arc(aMid, aV, arcCol); }
            else         { if (t > 0.001f)                  arc(aS,  aV, arcCol); }
        }

        float typed;
        if (panel.valueEdit(id, cx, cy, R, typed))
        {
            typed = typed < minV ? minV : (typed > maxV ? maxV : typed);
            editParameter(pid, true); values[pid] = typed; setParameterValue(pid, typed); editParameter(pid, false);
        }
        else
        {
            char b[24]; fmtDetail(b, sizeof(b), fmt, values[pid]);
            panel.text(dl, cx, cy - 7.f, 12.5f,
                       dim ? IM_COL32(150, 148, 142, 200) : IM_COL32(232, 224, 216, 255), b, 0, true);
        }
    }

    // Compact click-to-cycle choice box (routing / slope) for the detail panel.
    void detailSelector(ImDrawList* dl, const char* id, float x0, float y0, float x1, float y1,
                        uint32_t pid, bool dim)
    {
        const float s = sc();
        const ImVec2 b0 = panel.P(x0, y0), b1 = panel.P(x1, y1);
        ImGui::SetCursorScreenPos(b0);
        ImGui::InvisibleButton(id, ImVec2(b1.x - b0.x, b1.y - b0.y));
        const bool hov = ImGui::IsItemHovered();
        if (!dim && ImGui::IsItemClicked()) cycleChoice(pid);
        dl->AddRectFilled(b0, b1, IM_COL32(30, 30, 34, 255), 3.f * s);
        dl->AddRect(b0, b1, hov && !dim ? IM_COL32(150, 152, 156, 220) : IM_COL32(84, 84, 90, 200), 3.f * s, 0, 1.2f * s);
        const int i = choiceIdx(pid);
        const char* lbl = kMqParams[pid].choices ? kMqParams[pid].choices[i] : "";
        panel.text(dl, 0.5f * (x0 + x1) - 3.f, y0 + 0.30f * (y1 - y0), 9.5f,
                   dim ? IM_COL32(120, 122, 126, 255) : IM_COL32(210, 212, 216, 255), lbl, 0, true);
        const ImVec2 ac = panel.P(x1 - 8.f, 0.5f * (y0 + y1));
        dl->AddTriangleFilled(ImVec2(ac.x - 3.f * s, ac.y - 2.f * s), ImVec2(ac.x + 3.f * s, ac.y - 2.f * s),
                              ImVec2(ac.x, ac.y + 2.5f * s), IM_COL32(170, 172, 176, 255));
    }

    // Phase-invert button drawing a circle-slash icon (font atlas lacks "Ø").
    template <class Fn>
    void phaseButton(ImDrawList* dl, const char* id, float x0, float y0, float x1, float y1,
                     bool on, Fn onClick)
    {
        const float s = sc();
        const ImVec2 b0 = panel.P(x0, y0), b1 = panel.P(x1, y1);
        ImGui::SetCursorScreenPos(b0);
        ImGui::InvisibleButton(id, ImVec2(b1.x - b0.x, b1.y - b0.y));
        const bool hov = ImGui::IsItemHovered();
        if (ImGui::IsItemClicked()) onClick();
        dl->AddRectFilled(b0, b1, on ? IM_COL32(60, 74, 96, 255) : IM_COL32(46, 46, 50, 255), 4.f * s);
        dl->AddRect(b0, b1, hov ? IM_COL32(200, 200, 205, 220) : IM_COL32(90, 90, 96, 200), 4.f * s, 0, 1.2f * s);
        const ImVec2 c(0.5f * (b0.x + b1.x), 0.5f * (b0.y + b1.y));
        const float r = 4.6f * s;
        const ImU32 gc = on ? pal().white : IM_COL32(180, 182, 186, 255);
        dl->AddCircle(c, r, gc, 16, 1.4f * s);
        dl->AddLine(ImVec2(c.x - r * 0.8f, c.y + r * 0.8f), ImVec2(c.x + r * 0.8f, c.y - r * 0.8f), gc, 1.4f * s);
    }

    void drawBandBadge(ImDrawList* dl, float x0, float y0, float x1, float y1, int b)
    {
        const float s = sc();
        const ImVec2 p0 = panel.P(x0, y0), p1 = panel.P(x1, y1);
        const bool en = values[mqidx::enabled(b)] > 0.5f;
        const ImU32 col = kDigitalBandCol[b];
        dl->AddRectFilled(p0, p1, en ? ((col & 0x00FFFFFF) | 0x55000000) : IM_COL32(40, 40, 44, 255), 8.f * s);
        dl->AddRect(p0, p1, en ? col : IM_COL32(70, 70, 74, 255), 8.f * s, 0, 2.f * s);
        panel.text(dl, 0.5f * (x0 + x1), 0.5f * (y0 + y1) - 16.f, 32.f,
                   en ? pal().white : IM_COL32(120, 122, 126, 255), std::to_string(b + 1).c_str(), 0, true);
    }

    void drawDetailPanel(ImDrawList* dl)
    {
        const float s = sc();
        const int b = selectedBand_;
        const ImU32 col = kDigitalBandCol[b];
        const bool edge = mqidx::isEdge(b);
        const bool dyn = values[mqidx::dynEnabled(b)] > 0.5f;

        // panel background + top divider
        dl->AddRectFilled(panel.P(DPX0 - 3, DPY0 - 3), panel.P(DPX1 + 3, DPY1 + 3), IM_COL32(26, 26, 28, 255), 4.f * s);
        dl->AddLine(panel.P(DPX0, DPY0 - 3), panel.P(DPX1, DPY0 - 3), IM_COL32(58, 58, 62, 255), 1.2f * s);

        // section backgrounds (EQ | PAN | DYNAMICS), spread across the full width
        dl->AddRectFilled(panel.P(92, DPY0 + 4), panel.P(392, DPY1 - 4), IM_COL32(34, 34, 37, 255), 4.f * s);
        dl->AddRectFilled(panel.P(398, DPY0 + 4), panel.P(486, DPY1 - 4), IM_COL32(30, 34, 40, 255), 4.f * s);
        dl->AddRectFilled(panel.P(494, DPY0 + 4), panel.P(DPX1 - 4, DPY1 - 4),
                          dyn ? IM_COL32(40, 35, 30, 255) : IM_COL32(30, 30, 33, 255), 4.f * s);
        panel.text(dl, 98,  DPY0 + 8, 9.5f, IM_COL32(120, 122, 126, 255), "EQ", -1, true);
        // JUCE: "DYNAMICS" sits BOTTOM-CENTRE under the dyn knob row (not top-left).
        panel.text(dl, 704, DPY1 - 16, 10.f, dyn ? IM_COL32(255, 136, 68, 255) : IM_COL32(96, 96, 100, 255), "DYNAMICS", 0, true);

        const float cy = DPY0 + 58.f;   // knob-row centre (panel is ~118 px tall now)
        const float R  = 34.f;          // flat F6 knobs — JUCE knobSize 75px × 960/1050

        // band badge (left) — JUCE bandIndicatorSize 65 × 960/1050 ≈ 59
        drawBandBadge(dl, 19, cy - 29, 78, cy + 29, b);

        // ---- EQ knobs ----
        detailKnob(dl, "dafreq", 128, cy, R, mqidx::freq(b), 20.f, 20000.f, true, col, "FREQ", FMT_FREQ, false);
        detailKnob(dl, "dpq",    206, cy, R, mqidx::q(b),    0.1f, 100.f,   true, col, "Q",    FMT_Q,    false);
        if (edge)
        {
            panel.text(dl, 284, cy - R - 15.f, 10.f, IM_COL32(176, 178, 182, 255), "SLOPE", 0, true);
            detailSelector(dl, "dpslope", 252, cy - 13, 316, cy + 13, (uint32_t)mqidx::slope(b), false);
        }
        else
        {
            const bool inv = values[mqidx::invert(b)] > 0.5f;
            detailKnob(dl, "dpgain", 284, cy, R, mqidx::gain(b), -24.f, 24.f, false, col,
                       inv ? "GAIN (INV)" : "GAIN", FMT_GAIN, false);
        }

        // ---- INV / PH / SOLO / routing column ----
        {
            const float bx0 = 322.f, bx1 = 390.f;
            const float bhw = 0.5f * (bx1 - bx0) - 2.f;
            const bool inv = values[mqidx::invert(b)] > 0.5f;
            const bool ph  = values[mqidx::phaseInvert(b)] > 0.5f;
            panelButton(dl, "dpinv", bx0, cy - 33, bx0 + bhw, cy - 12, "INV",
                        inv ? IM_COL32(150, 90, 40, 255) : IM_COL32(46, 46, 50, 255),
                        [this, b]{ toggleParam(mqidx::invert(b)); });
            phaseButton(dl, "dpph", bx0 + bhw + 4, cy - 33, bx1, cy - 12, ph,
                        [this, b]{ toggleParam(mqidx::phaseInvert(b)); });
            const int soloB = digSoloBand();   // real exclusive solo via the DSP bridge
            panelButton(dl, "dpsolo", bx0, cy - 8, bx1, cy + 13, "SOLO",
                        soloB == b ? IM_COL32(150, 140, 40, 255) : IM_COL32(46, 46, 50, 255),
                        [this, b, soloB]{ digSetSolo(soloB == b ? -1 : b, false); });
            detailSelector(dl, "dproute", bx0, cy + 17, bx1, cy + 34, (uint32_t)mqidx::routing(b), false);
        }

        // ---- PAN (boxed area) — neutral accent (JUCE pan knob 0xFF66aadd), not the
        //      band colour, so PAN reads as a utility control ----
        detailKnob(dl, "dppan", 442, cy, R, mqidx::pan(b), -1.f, 1.f, false,
                   IM_COL32(102, 170, 221, 255), "PAN", FMT_PAN, false);

        // ---- DYNAMICS ---- JUCE dynamics knobs use a FIXED orange arc (0xFFff8844),
        // not the band accent (BandDetailPanel.cpp:103).
        const ImU32 dynCol = IM_COL32(0xff, 0x88, 0x44, 255);
        detailKnob(dl, "dpth", 548, cy, R, mqidx::dynThreshold(b), -48.f, 0.f,   false, dynCol, "THRESH",  FMT_DB,    !dyn);
        detailKnob(dl, "dpat", 626, cy, R, mqidx::dynAttack(b),    0.1f, 500.f,  true,  dynCol, "ATTACK",  FMT_MS,    !dyn);
        detailKnob(dl, "dprl", 704, cy, R, mqidx::dynRelease(b),   10.f, 5000.f, true,  dynCol, "RELEASE", FMT_MS,    !dyn);
        detailKnob(dl, "dprg", 782, cy, R, mqidx::dynRange(b),     0.f, 24.f,    false, dynCol, "RANGE",   FMT_DB,    !dyn);
        detailKnob(dl, "dprt", 860, cy, R, mqidx::dynRatio(b),     1.f, 100.f,   true,  dynCol, "RATIO",   FMT_RATIO, !dyn);
        // JUCE DYN toggle (BandDetailPanel): label "DYN" in both states; ON fills
        // with the selected band's accent colour, OFF is neutral 0xFF353535.
        panelButton(dl, "dpdyn", 898, cy - 14, 944, cy + 14, "DYN",
                    dyn ? col : IM_COL32(53, 53, 53, 255),
                    [this, b]{ toggleParam(mqidx::dynEnabled(b)); });
    }

    // Apply a Digital factory preset (pi<0 = Init/defaults). Resets the Digital-
    // relevant params to layout defaults, then applies the preset's sparse
    // (paramIndex,value) overrides — matching the shell's loadProgram semantics.
    // Persist the three dropdown selections to the plugin (host-saved state) so the
    // dropdown survives an editor close/reopen and a project reload. Read back on
    // open in onImGuiDisplay via multiQGetUiPresets().
    void pushUiPresets()
    {
        char b[32];
        std::snprintf(b, sizeof(b), "%d,%d,%d", digPreset_, currentPreset, tubePreset_);
        setState("uiPresets", b);
    }

    void applyDigitalPreset(int pi)
    {
        auto setP = [&](uint32_t id, float v) {
            editParameter(id, true); values[id] = v; setParameterValue(id, v); editParameter(id, false); };
        for (uint32_t i = 0; i <= 81; ++i)    setP(i, kMqParams[i].def);   // 8 EQ bands
        for (uint32_t i = 138; i <= 185; ++i) setP(i, kMqParams[i].def);   // per-band dynamics
        setP(kParamMasterGain,     mqDef(kParamMasterGain));
        setP(kParamHqEnabled,      mqDef(kParamHqEnabled));
        setP(kParamProcessingMode, mqDef(kParamProcessingMode));
        setP(kParamQCoupleMode,    mqDef(kParamQCoupleMode));
        if (pi >= 0 && pi < mqprog::kNumDigitalPrograms)
        {
            const mqprog::Program& prog = mqprog::kDigitalPrograms[pi];
            for (int i = 0; i < prog.count; ++i) setP(prog.pairs[i].idx, prog.pairs[i].val);
        }
        digPreset_ = pi;
        pushUiPresets();
    }

    // Apply a Tube (passive program EQ) factory preset (pi<0 = Init/defaults). Resets the Tube
    // param group to layout defaults, then applies the preset's sparse overrides
    // (which include eq_type=Tube) — matching the shell's loadProgram semantics.
    void applyTubePreset(int pi)
    {
        auto setP = [&](uint32_t id, float v) {
            editParameter(id, true); values[id] = v; setParameterValue(id, v); editParameter(id, false); };
        for (uint32_t i = kParamTubeEqLfBoostGain; i <= kParamTubeEqMidHighPeak; ++i)
            setP(i, kMqParams[i].def);                          // reset Tube group
        for (uint32_t i : { (uint32_t)kParamTubeEqProgramIn, (uint32_t)kParamTubeEqMidIn })
            setP(i, kMqParams[i].def);                          // and its IN switches
        setP(kParamEqType, (float)kTubeModeIndex);              // keep Tube character
        if (pi >= 0 && pi < mqprog::kNumTubePrograms)
        {
            const mqprog::Program& prog = mqprog::kTubePrograms[pi];
            for (int i = 0; i < prog.count; ++i) setP(prog.pairs[i].idx, prog.pairs[i].val);
        }
        tubePreset_ = pi;
        pushUiPresets();
    }

    //========================================================================
    // Digital processing controls share the mode row with the tabs.
    //========================================================================
    void drawDigitalHeader(ImDrawList* dl)
    {
        namespace ht = headerTheme;
        const bool autoGain = values[kAutoGain] > 0.5f;
        if (rackButton(dl, "dpautog", 403, 496, ht::rowTop, ht::rowBottom, "AUTO GAIN", ht::textSize, autoGain))
            toggleParam(kAutoGain);

        ImGui::SetCursorScreenPos(panel.P(501, ht::rowTop));
        ImGui::SetNextItemWidth(90.f * sc());
        if (ImGui::BeginCombo("##pmode", mqp::kProcMode[choiceIdx(kParamProcessingMode)]))
        {
            for (int i = 0; i < kMqParams[kParamProcessingMode].numChoices; ++i)
                if (ImGui::Selectable(mqp::kProcMode[i], i == choiceIdx(kParamProcessingMode)))
                    setParamNotify(kParamProcessingMode, static_cast<float>(i));
            ImGui::EndCombo();
        }

        static const char* ranges[] = { "+/-12 dB", "+/-24 dB", "+/-30 dB", "+/-60 dB", "Warped" };
        ImGui::SetCursorScreenPos(panel.P(596, ht::rowTop));
        ImGui::SetNextItemWidth(108.f * sc());
        if (ImGui::BeginCombo("##digrange", ranges[digRangeIdx]))
        {
            for (int i = 0; i < 5; ++i)
                if (ImGui::Selectable(ranges[i], i == digRangeIdx)) digRangeIdx = i;
            ImGui::EndCombo();
        }
        char os[32];
        std::snprintf(os, sizeof(os), "Oversample: %s", mqp::kOversampling[choiceIdx(kOversampling)]);
        if (rackButton(dl, "dpos", 710, 846, ht::rowTop, ht::rowBottom, os, ht::textSize)) cycleChoice(kOversampling);
    }

    //========================================================================
    // DIGITAL — the JUCE build intentionally HIDES Q-Couple, Master, the analyzer
    // detail cluster and the limiter in Digital mode ("cleaner F6 style";
    // MultiQEditor.cpp:2142). They stay reachable via keyboard (Q, H, F) and host
    // automation. To match that clean single-row header this second toolbar is not
    // drawn; the function is retained (unused) so the layout is easy to restore.
    //========================================================================
    [[maybe_unused]] void drawDigitalToolbar(ImDrawList* dl)
    {
        const float s = sc();
        const float y0 = 92.f, y1 = 114.f;
        const ImU32 btnBg = IM_COL32(46, 46, 50, 255);

        // seat strip + faint separators between the three groups
        dl->AddRectFilled(panel.P(8, 90), panel.P(950, 116), IM_COL32(24, 24, 27, 255), 3.f * s);

        // ---- Q-Couple (9 modes) ----
        panel.text(dl, 14, y0 - 10.f, 8.f, IM_COL32(140, 142, 146, 255), "Q-COUPLE", -1, true);
        headerCombo(dl, "##qcouple", 76, y0, 214, y1, kParamQCoupleMode, mqp::kQCouple, 9);

        // ---- MASTER gain (-24..+24 dB) ----
        headerValueBox(dl, "dpmaster", 220, y0, 300, y1, "MASTER", kParamMasterGain,
                       -24.f, 24.f, false, "%+.1f", " dB", IM_COL32(96, 118, 150, 255));

        dl->AddLine(panel.P(308, 92), panel.P(308, 114), IM_COL32(52, 52, 56, 255), 1.2f * s);
        panel.text(dl, 494, y0 - 10.f, 8.f, IM_COL32(140, 142, 146, 255), "ANALYZER", 0, true);
        panel.text(dl, 883, y0 - 10.f, 8.f, IM_COL32(140, 142, 146, 255), "LIMITER", 0, true);

        // ---- Analyzer cluster ----
        const bool anaOn = values[kParamAnalyzerEnabled] > 0.5f;
        headerButton(dl, "dpana", 314, y0, 366, y1, "ANLZ",
                     anaOn ? kGreenBtn : btnBg, pal().white, [&]{ toggleParam(kParamAnalyzerEnabled); });
        // Pre/Post — JUCE toggle checked == Pre.
        const bool pre = values[kParamAnalyzerPrePost] > 0.5f;
        headerButton(dl, "dpprepost", 370, y0, 424, y1, pre ? "PRE" : "POST",
                     pre ? IM_COL32(52, 78, 120, 255) : btnBg, pal().white,
                     [&]{ toggleParam(kParamAnalyzerPrePost); });
        headerCombo(dl, "##anamode",   428, y0, 494, y1, kParamAnalyzerMode,       mqp::kPeakRms,   2);
        headerCombo(dl, "##anares",    498, y0, 588, y1, kParamAnalyzerResolution, mqp::kAnaRes,    3);
        headerCombo(dl, "##anasmooth", 592, y0, 674, y1, kParamAnalyzerSmoothing,  mqp::kAnaSmooth, 4);
        headerValueBox(dl, "dpdecay", 678, y0, 750, y1, "DEC", kParamAnalyzerDecay,
                       3.f, 60.f, false, "%.0f", "", IM_COL32(150, 130, 90, 255));
        headerButton(dl, "dafreeze", 754, y0, 810, y1, digFrozen_ ? "FROZEN" : "FREEZE",
                     digFrozen_ ? IM_COL32(40, 110, 150, 255) : btnBg, pal().white,
                     [&]{ toggleFreeze(); });

        dl->AddLine(panel.P(818, 92), panel.P(818, 114), IM_COL32(52, 52, 56, 255), 1.2f * s);

        // ---- Limiter (enable + ceiling + GR readout) ----
        const bool lim = values[kParamLimiterEnabled] > 0.5f;
        headerButton(dl, "dplim", 824, y0, 868, y1, "LIMIT",
                     lim ? IM_COL32(150, 90, 40, 255) : btnBg, pal().white,
                     [&]{ toggleParam(kParamLimiterEnabled); });
        headerValueBox(dl, "dpceil", 872, y0, 920, y1, "CEIL", kParamLimiterCeiling,
                       -1.f, 0.f, false, "%.2f", "", IM_COL32(150, 90, 40, 255));
        drawLimiterGr(dl, 924, y0, 946, y1);
    }

    // Toggle UI-local spectrum freeze; snapshots the current live trace on engage
    // (JUCE FFTAnalyzer::toggleFreeze copies smoothedMagnitudes -> frozenMagnitudes).
    void toggleFreeze()
    {
        digFrozen_ = !digFrozen_;
        if (digFrozen_) digFrozenDb_ = digSpecDb_;
    }

    // Compact toolbar numeric box: caption (left) + value (right); vertical drag to
    // adjust (Shift = fine, Ctrl/Cmd = reset-to-default), wheel steps, double-click
    // types a value (shared inline editor). Used for MASTER / DECAY / CEILING.
    void headerValueBox(ImDrawList* dl, const char* id, float x0, float y0, float x1, float y1,
                        const char* caption, uint32_t pid, float minV, float maxV, bool logScale,
                        const char* fmt, const char* suffix, ImU32 accent)
    {
        const float s = sc();
        const ImVec2 b0 = panel.P(x0, y0), b1 = panel.P(x1, y1);
        const float lmin = std::log10(std::max(1e-4f, minV)), lmax = std::log10(std::max(1e-4f, maxV));
        auto toT = [&](float v) { return logScale ? clamp01((std::log10(std::max(minV, v)) - lmin) / (lmax - lmin))
                                                  : clamp01((v - minV) / (maxV - minV)); };
        auto toV = [&](float t) { return logScale ? std::pow(10.f, lmin + t * (lmax - lmin)) : minV + t * (maxV - minV); };

        // No button while the value field is open over the box: it would take
        // every click inside the field (see DuskPanel::knob).
        const bool editing = panel.isEditingValue(id);
        bool hov = false, act = false;
        if (!editing)
        {
            ImGui::SetCursorScreenPos(b0);
            ImGui::InvisibleButton(id, ImVec2(b1.x - b0.x, b1.y - b0.y));
            hov = ImGui::IsItemHovered(); act = ImGui::IsItemActive();
        }
        const bool modKey = ImGui::GetIO().KeyCtrl || ImGui::GetIO().KeySuper;
        float t = toT(values[pid]);
        auto apply = [&](float tt) { const float v = toV(tt); values[pid] = v; setParameterValue(pid, v); };
        if (!editing)
        {
            if (ImGui::IsItemActivated())
            {
                if (modKey) { setParamNotify(pid, mqDef(pid)); stepModReset_ = true; }
                else { editParameter(pid, true); stepDragT = t; stepModReset_ = false; }
            }
            if (act && !stepModReset_)
            {
                const float sp = ImGui::GetIO().KeyShift ? 0.0008f : 0.005f;
                stepDragT = clamp01(stepDragT - ImGui::GetIO().MouseDelta.y * sp);
                t = stepDragT; apply(t);
            }
            if (ImGui::IsItemDeactivated()) { if (!stepModReset_) editParameter(pid, false); stepModReset_ = false; }
            if (!modKey && (hov || act) && ImGui::IsMouseDoubleClicked(0)) { panel.openValueEdit(id, values[pid]); editParameter(pid, false); }
            if (hov && !act) { const float wh = ImGui::GetIO().MouseWheel; if (wh != 0.f) { t = clamp01(t + wh * 0.02f); editParameter(pid, true); apply(t); editParameter(pid, false); } }
        }

        dl->AddRectFilled(b0, b1, IM_COL32(30, 30, 34, 255), 3.f * s);
        dl->AddRect(b0, b1, (hov || act) ? IM_COL32(150, 152, 156, 220) : IM_COL32(84, 84, 90, 200), 3.f * s, 0, 1.2f * s);
        // accent tick on the left edge
        dl->AddRectFilled(panel.P(x0, y0), panel.P(x0 + 3.f, y1), accent, 3.f * s);
        panel.text(dl, x0 + 8.f, y0 + 0.5f * (y1 - y0) - 5.f, 8.5f, IM_COL32(150, 152, 156, 255), caption, -1, true);

        float typed;
        const float vcx = 0.5f * (x0 + x1) + 12.f, vcy = 0.5f * (y0 + y1);
        if (panel.valueEdit(id, vcx, vcy, 0.f, typed))
        {
            typed = typed < minV ? minV : (typed > maxV ? maxV : typed);
            editParameter(pid, true); values[pid] = typed; setParameterValue(pid, typed); editParameter(pid, false);
        }
        else
        {
            char vb[24]; std::snprintf(vb, sizeof(vb), fmt, values[pid]);
            char full[32]; std::snprintf(full, sizeof(full), "%s%s", vb, suffix);
            panel.text(dl, x1 - 6.f, y0 + 0.5f * (y1 - y0) - 6.f, 10.f, IM_COL32(228, 224, 216, 255), full, 1, true);
        }
    }

    // Read (weak bridge) + smooth the limiter gain reduction, then draw a tiny
    // vertical GR bar (grows DOWN from the top as GR increases) with a "GR" cap.
    // Surfaces the limiter's live gain reduction beside the OUT meter / master area.
    void drawLimiterGr(ImDrawList* dl, float x0, float y0, float x1, float y1)
    {
        float gr = 0.f;
       #if DAF_PLUGIN_WANT_DIRECT_ACCESS
        if (multiQGetLimiterGR != nullptr)
            if (void* inst = getPluginInstancePointer()) gr = multiQGetLimiterGR(inst);
       #endif
        const float dt = std::min(std::max(ImGui::GetIO().DeltaTime, 0.f), 0.1f);
        const float sm = 1.0f - std::exp(-dt / 0.08f);
        digLimGrDb_ += (gr - digLimGrDb_) * sm;
        const float s = sc();
        const ImVec2 b0 = panel.P(x0, y0 + 8.f), b1 = panel.P(x1, y1);
        dl->AddRectFilled(b0, b1, IM_COL32(20, 20, 22, 255), 2.f * s);
        dl->AddRect(b0, b1, IM_COL32(70, 70, 74, 200), 2.f * s, 0, 1.f * s);
        const float t = std::min(digLimGrDb_ / 12.f, 1.f);   // full bar at 12 dB GR
        if (t > 0.001f)
            dl->AddRectFilled(b0, panel.P(x1, (y0 + 8.f) + t * (y1 - (y0 + 8.f))), IM_COL32(210, 140, 60, 255), 2.f * s);
        panel.text(dl, 0.5f * (x0 + x1), y0 - 2.f, 7.5f, IM_COL32(150, 130, 100, 255), "GR", 0, true);
    }

    // Small styled ImGui combo bound to a choice param (character / mode).
    // JUCE ComboBox chrome (MultiQLookAndFeel.h:283-316): dark fill 0xFF2a2a2e, thin
    // 0xFF3a3a3e border, rounded 5, gray text; popup 0xFF252528 with 0xFF3a3a40
    // highlight. ImGui draws its own caret at the right edge (JUCE's compartment).
    void pushComboStyle(float s)
    {
        ImGui::PushStyleColor(ImGuiCol_FrameBg,        IM_COL32(42, 42, 46, 255));
        ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, IM_COL32(46, 46, 50, 255));
        ImGui::PushStyleColor(ImGuiCol_FrameBgActive,  IM_COL32(46, 46, 50, 255));
        ImGui::PushStyleColor(ImGuiCol_PopupBg,        IM_COL32(37, 37, 40, 255));
        ImGui::PushStyleColor(ImGuiCol_Header,         IM_COL32(58, 58, 64, 255));
        ImGui::PushStyleColor(ImGuiCol_HeaderHovered,  IM_COL32(58, 58, 64, 255));
        ImGui::PushStyleColor(ImGuiCol_Text,           IM_COL32(208, 208, 208, 255));
        ImGui::PushStyleColor(ImGuiCol_Border,         IM_COL32(58, 58, 62, 255));
        // The combo's arrow sits on an ImGuiCol_Button box; blend all three button
        // states INTO the frame so there is no contrasting (default-blue) section on
        // the right — matching TapeMachine 2's all-black dropdown.
        ImGui::PushStyleColor(ImGuiCol_Button,         IM_COL32(42, 42, 46, 255));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered,  IM_COL32(46, 46, 50, 255));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive,   IM_COL32(46, 46, 50, 255));
        ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding,   5.f * s);
        ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 1.f);
        ImGui::PushStyleVar(ImGuiStyleVar_PopupRounding,   4.f * s);
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding,    ImVec2(7.f * s, 4.f * s));
    }
    void popComboStyle() { ImGui::PopStyleVar(4); ImGui::PopStyleColor(11); }

    void headerCombo(ImDrawList* /*dl*/, const char* id, float x0, float y0, float x1, float y1,
                     uint32_t pid, const char* const* labels, int n)
    {
        const float s = sc();
        ImGui::SetCursorScreenPos(panel.P(x0, y0));
        ImGui::SetNextItemWidth((x1 - x0) * s);
        pushComboStyle(s);
        const int cur = choiceIdx(pid);
        if (ImGui::BeginCombo(id, labels[cur]))
        {
            for (int i = 0; i < n; ++i)
                if (ImGui::Selectable(labels[i], i == cur))
                {
                    editParameter(pid, true); values[pid] = (float)i; setParameterValue(pid, (float)i); editParameter(pid, false);
                }
            ImGui::EndCombo();
        }
        popComboStyle();
        (void)y1;
    }

    //========================================================================
    // TUBE — passive tube program EQ
    //========================================================================
    // Read-only response, computed by the networks the audio path runs, voiced for
    // the host rate (MultiQTube::responseDb), so the curve is the small-signal
    // response of the sound. Recomputed only when a Tube control or the rate changes.
    static constexpr int kTubeCurveN = 300;
    static constexpr int kTubeCurveKeys = 20;   // the 18 Tube controls and the two IN switches
    struct TubeCurves
    {
        float key[kTubeCurveKeys] = {};
        double rate = 0.0;
        bool valid = false;
        float lf[kTubeCurveN], hf[kTubeCurveN], mid[kTubeCurveN], total[kTubeCurveN];
    };
    TubeCurves tubeCurves_;

    duskaudio::MultiQTube::Parameters tubeCurveParams() const
    {
        duskaudio::MultiQTube::Parameters t;
        t.lfBoostGain = values[kParamTubeEqLfBoostGain];
        t.lfBoostFreq = mqp::kLfBoostHz[choiceIdx(kParamTubeEqLfBoostFreq)];
        t.lfAttenGain = values[kParamTubeEqLfAttenGain];
        t.hfBoostGain = values[kParamTubeEqHfBoostGain];
        t.hfBoostFreq = mqp::kHfBoostHz[choiceIdx(kParamTubeEqHfBoostFreq)];
        t.hfBoostBandwidth = values[kParamTubeEqHfBoostBandwidth];
        t.hfAttenGain = values[kParamTubeEqHfAttenGain];
        t.hfAttenFreq = mqp::kHfAttenHz[choiceIdx(kParamTubeEqHfAttenFreq)];
        t.programIn = values[kParamTubeEqProgramIn] > 0.5f;
        t.midEnabled = values[kParamTubeEqMidEnabled] > 0.5f;
        t.midIn = values[kParamTubeEqMidIn] > 0.5f;
        t.midLowFreq = mqp::kMidLowHz[choiceIdx(kParamTubeEqMidLowFreq)];
        t.midLowPeak = values[kParamTubeEqMidLowPeak];
        t.midDipFreq = mqp::kMidDipHz[choiceIdx(kParamTubeEqMidDipFreq)];
        t.midDip = values[kParamTubeEqMidDip];
        t.midHighFreq = mqp::kMidHighHz[choiceIdx(kParamTubeEqMidHighFreq)];
        t.midHighPeak = values[kParamTubeEqMidHighPeak];
        t.inputGain = values[kParamTubeEqInputGain];
        t.outputGain = values[kParamTubeEqOutputGain];
        return t;
    }

    // Each section curve is that section alone, relative to the path with every Tube
    // control at rest; the total is the whole path.
    void refreshTubeCurves()
    {
        float key[kTubeCurveKeys];
        for (int i = 0; i < 18; ++i) key[i] = values[kParamTubeEqLfBoostGain + i];
        key[18] = values[kParamTubeEqProgramIn];
        key[19] = values[kParamTubeEqMidIn];
        const double rate = digitalSampleRate();
        if (tubeCurves_.valid && tubeCurves_.rate == rate
            && std::equal(key, key + kTubeCurveKeys, tubeCurves_.key))
            return;
        std::copy(key, key + kTubeCurveKeys, tubeCurves_.key);
        tubeCurves_.rate = rate;
        tubeCurves_.valid = true;

        float hz[kTubeCurveN], rest[kTubeCurveN];
        for (int i = 0; i < kTubeCurveN; ++i)
        {
            const float lx = (float)i / (kTubeCurveN - 1);
            hz[i] = std::pow(10.f, std::log10(kFMin) + lx * (std::log10(kFMax) - std::log10(kFMin)));
        }
        using Tube = duskaudio::MultiQTube;
        const Tube::Parameters full = tubeCurveParams();
        Tube::Parameters flat = full;
        flat.lfBoostGain = flat.lfAttenGain = flat.hfBoostGain = flat.hfAttenGain = 0.f;
        flat.midLowPeak = flat.midDip = flat.midHighPeak = 0.f;
        flat.inputGain = flat.outputGain = 0.f;
        flat.midEnabled = false;
        Tube::responseDb(flat, rate, hz, kTubeCurveN, rest);

        auto relative = [&](const Tube::Parameters& p, float* out)
        {
            Tube::responseDb(p, rate, hz, kTubeCurveN, out);
            for (int i = 0; i < kTubeCurveN; ++i) out[i] -= rest[i];
        };
        Tube::Parameters p = flat;
        p.lfBoostGain = full.lfBoostGain; p.lfAttenGain = full.lfAttenGain;
        relative(p, tubeCurves_.lf);
        p = flat;
        p.hfBoostGain = full.hfBoostGain; p.hfAttenGain = full.hfAttenGain;
        relative(p, tubeCurves_.hf);
        p = flat;
        p.midEnabled = full.midEnabled;
        p.midLowPeak = full.midLowPeak; p.midDip = full.midDip; p.midHighPeak = full.midHighPeak;
        relative(p, tubeCurves_.mid);
        Tube::responseDb(full, rate, hz, kTubeCurveN, tubeCurves_.total);
    }

    void drawTube(ImDrawList* dl, bool graphVisible)
    {
        const bool progIn = values[kParamTubeEqProgramIn] > 0.5f;
        const bool midOn = values[kParamTubeEqMidEnabled] > 0.5f && values[kParamTubeEqMidIn] > 0.5f;
        if (graphVisible)
            drawTubeGraph(dl, progIn, midOn);

        const float offset = graphVisible ? 0.f : kTubeGraphBand;
        drawEdgeMeters(dl, TGY0 + 2.f, kTrimStrip[3] - offset);
        const ImVec2 origin = dOrg();
        panel.setOrigin(panel.P(0.f, -offset));
        drawTubeRack(dl, progIn, midOn);
        panel.setOrigin(origin);
    }

    void drawTubeGraph(ImDrawList* dl, bool progIn, bool midOn)
    {
        const float s = sc();
        // ---- response curve area ----
        // dB scale is driven by the shared display_scale param (JUCE ties the Tube
        // graph to the same scale selector); default index 1 == +/-24 dB (was a
        // fixed +/-18). {0:+/-12, 1:+/-24, 2:+/-30, 3:+/-60, 4:Warped->+/-24}.
        static const float kScaleR[5] = { 12.f, 24.f, 30.f, 60.f, 24.f };
        int scIdx = choiceIdx(kParamDisplayScaleMode);
        const float R = kScaleR[(scIdx < 0 || scIdx > 4) ? 1 : scIdx];
        namespace th = tubeTheme;
        dl->AddRectFilled(panel.P(DGX0 - 3, TGY0 - 3), panel.P(DGX1 + 3, TGY1 + 3), th::plotFrame, 3.f * s);
        dl->AddRectFilled(panel.P(DGX0, TGY0), panel.P(DGX1, TGY1), th::plotGround);
        dl->PushClipRect(panel.P(DGX0, TGY0), panel.P(DGX1, TGY1), true);
        auto ty = [&](float db) { float d = db < -R ? -R : (db > R ? R : db); return TGY0 + (0.5f - 0.5f * d / R) * (TGY1 - TGY0); };

        // vertical freq grid; the end labels sit inside the frame instead of half under its edge
        const int nGrid = (int)(sizeof(kGridF) / sizeof(kGridF[0]));
        for (int i = 0; i < nGrid; ++i)
        {
            const float x = DGX0 + flog((float)kGridF[i]) * (DGX1 - DGX0);
            dl->AddLine(panel.P(x, TGY0), panel.P(x, TGY1), th::plotGridFreq, 1.f * s);
            frequencyLabel(dl, i, x, TGY1, th::plotFreqText);
        }
        // horizontal dB grid — step chosen from the range (JUCE drawVintageGrid).
        const float dbStep = R <= 12.f ? 3.f : (R <= 24.f ? 6.f : (R <= 30.f ? 10.f : 20.f));
        for (float db = -R; db <= R + 0.1f; db += dbStep)
        {
            const float y = ty(db);
            const bool zero = std::abs(db) < 0.1f;
            dl->AddLine(panel.P(DGX0, y), panel.P(DGX1, y), zero ? th::plotZero : th::plotGridDb, 1.f * s);
            if (std::abs(db) > R - 0.1f)
                continue;   // the frame's top and bottom: a label there is cut in half
            char b[8]; std::snprintf(b, sizeof(b), "%+d", (int)std::lround(db));
            panel.text(dl, DGX0 + 5, y - 6.f, 10.f, th::plotDbText, zero ? "0" : b, -1);
        }

        // live FFT analyzer overlay — reuses the committed spectrum bridge +
        // digital smoothing/freeze (pre/post via analyzer_pre_post). Drawn BEHIND
        // the EQ curves, dim. UI-local ANALYZER on/off; FREEZE shares digFrozen_.
        if (tubeAnalyzer_)
            drawDigitalSpectrum(dl, DGX0, TGY0, DGX1, TGY1);

        // ---- per-section colored sub-curves + combined white curve ----
        // Split the tube response into its section contributions (matching JUCE
        // TubeEQCurveDisplay's per-band curves): LF boost/atten in blue, HF
        // boost/atten in light-blue, MID in amber; combined in white on top.
        if (values[kBypass] > 0.5f)
        {
            dl->AddLine(panel.P(DGX0, ty(0.f)), panel.P(DGX1, ty(0.f)), th::curveTotal, 2.4f * s);
        }
        else
        {
            const int N = kTubeCurveN;
            refreshTubeCurves();
            auto section = [&](ImU32 col, float thick, const float* db)
            {
                std::vector<ImVec2> pts; pts.reserve(N);
                for (int i = 0; i < N; ++i)
                {
                    const float lx = (float)i / (N - 1);
                    pts.push_back(panel.P(DGX0 + lx * (DGX1 - DGX0), ty(db[i])));
                }
                dl->AddPolyline(pts.data(), (int)pts.size(), col, 0, thick * s);
            };
            const float lfB = values[kParamTubeEqLfBoostGain], lfA = values[kParamTubeEqLfAttenGain];
            const float hfB = values[kParamTubeEqHfBoostGain], hfA = values[kParamTubeEqHfAttenGain];
            // A unit with its IN switch off has no section curve: its knobs do nothing.
            const bool  midAny = values[kParamTubeEqMidLowPeak] > 0.01f || values[kParamTubeEqMidDip] > 0.01f
                              || values[kParamTubeEqMidHighPeak] > 0.01f;
            if (progIn && (lfB > 0.1f || lfA > 0.1f))
                section(th::curveLow, 1.6f, tubeCurves_.lf);
            if (progIn && (hfB > 0.1f || hfA > 0.1f))
                section(th::curveHigh, 1.6f, tubeCurves_.hf);
            if (midOn && midAny)
                section(th::curveMid, 1.6f, tubeCurves_.mid);
            section(th::curveTotal, 2.4f, tubeCurves_.total);
        }

        dl->PopClipRect();

        // small READ-ONLY note (curve is DSP-driven; not draggable). Kept small,
        // top-centre so it clears the HUD toggles and the frozen badge.
        panel.text(dl, 0.5f * (DGX0 + DGX1), TGY0 + 4.f, 8.5f, th::plotNote, "READ-ONLY", 0, true);

        // analyzer HUD toggles (top-left interior, clear of the dB label column).
        headerButton(dl, "tbanlz", DGX0 + 34, TGY0 + 4, DGX0 + 96, TGY0 + 20, "ANALYZER",
                     tubeAnalyzer_ ? kGreenBtn : th::hudOff, pal().white, [&]{ tubeAnalyzer_ = !tubeAnalyzer_; });
        headerButton(dl, "tbfrz", DGX0 + 100, TGY0 + 4, DGX0 + 168, TGY0 + 20, digFrozen_ ? "FROZEN" : "FREEZE",
                     digFrozen_ ? th::hudFrozen : th::hudOff, pal().white, [&]{ toggleFreeze(); });
    }

    void drawTubeRack(ImDrawList* dl, bool progIn, bool midOn)
    {
        namespace th = tubeTheme;
        const float s = sc();
        // ---- the two units ----
        // Each unit is a rack faceplate laid out as the reference unit's face: the program EQ
        // above, the mid-range EQ below, in signal order. This plug-in's own trims (input,
        // drive, output) sit on a plain strip beside them. Controls carry their printed
        // scales; the exact value shows in the bubble while a control is hovered.
        tubePlate(dl, kProgramPlate);
        tubePlate(dl, kMidPlate);
        dl->AddRectFilled(panel.P(kTrimStrip[0], kTrimStrip[1]), panel.P(kTrimStrip[2], kTrimStrip[3]), th::strip, 3.f * s);
        dl->AddRect(panel.P(kTrimStrip[0], kTrimStrip[1]), panel.P(kTrimStrip[2], kTrimStrip[3]), th::stripRim, 3.f * s, 0, 1.2f * s);

        static const char* const kSkirt10[] = { "0", "1", "2", "3", "4", "5", "6", "7", "8", "9", "10" };
        static const char* const kCps[]     = { "20", "30", "60", "100" };
        static const char* const kKcs[]     = { "3", "4", "5", "8", "10", "12", "16" };
        static const char* const kAttSel[]  = { "5", "10", "20" };
        static const char* const kLowPk[]   = { "200", "300", "500", "700", "1000" };
        static const char* const kDip[]     = { "200", "300", "500", "700", "1", "1.5", "2", "3", "4", "5", "7" };
        static const char* const kHighPk[]  = { "1.5", "2", "3", "4", "5" };
        static const TubeSwitchTyping kCpsTyping   { kCps,    mqp::kLfBoostHz, 4 };
        static const TubeSwitchTyping kKcsTyping   { kKcs,    mqp::kHfBoostHz, 7 };
        static const TubeSwitchTyping kAttSelTyping{ kAttSel, mqp::kHfAttenHz, 3 };
        static const TubeSwitchTyping kLowPkTyping { kLowPk,  mqp::kMidLowHz,  5 };
        static const TubeSwitchTyping kDipTyping   { kDip,    mqp::kMidDipHz,  11 };
        static const TubeSwitchTyping kHighPkTyping{ kHighPk, mqp::kMidHighHz, 5 };

        // --- program EQ: low frequency, high frequency, high attenuation ---
        {
            // The program amplifier remains in the path when its EQ network is out.
            const ImU32 leg = progIn ? th::legend : th::legendDim;
            const float ky = 310.f, sy = 404.f, legendY = 450.f;   // knob row, switch row, legends
            // Two lines: at the legend size one line runs into the low boost's scale.
            panel.text(dl, 135.f, 313.f, kTubeLegendSize, th::legend, "PROGRAM", 0, true);
            panel.text(dl, 135.f, 333.f, kTubeLegendSize, th::legend, "EQUALIZER", 0, true);
            tubeLamp(dl, 135.f, 380.f, values[kBypass] <= 0.5f);
            panel.text(dl, 135.f, 397.f, kTubeLegendSize, th::legend, "POWER", 0, true);
            // IN, as on the unit: off takes the network out of the path and leaves the
            // amplifier in, so the knobs and switches do nothing until it is back.
            tubeToggle(dl, "tprgin", 205.f, 414.f, "IN", progIn, true, [this] { toggleParam(kParamTubeEqProgramIn); });

            tubeKnob(dl, "tlfb", kParamTubeEqLfBoostGain, 255.f, ky, kTubeMainR, "BOOST", kSkirt10, 11, 1.f, progIn);
            tubeKnob(dl, "tlfa", kParamTubeEqLfAttenGain, 365.f, ky, kTubeMainR, "ATTEN", kSkirt10, 11, 1.f, progIn);
            tubeSwitch(dl, "tlff", kParamTubeEqLfBoostFreq, 310.f, sy, kTubeSwitchR, "CPS", kCpsTyping, progIn);
            panel.text(dl, 310.f, legendY, kTubeLegendSize, leg, "LOW FREQUENCY", 0);

            // Bandwidth runs 0 (sharp) to 10 (broad) on the units; the parameter is 0..1.
            tubeKnob(dl, "thbw", kParamTubeEqHfBoostBandwidth, 438.f, sy, kTubeBwR, nullptr, kSkirt10, 11, 10.f, progIn);
            panel.text(dl, 438.f - 54.f, sy + 22.f, kTubeNumeralSize, leg, "SHARP", 0);
            panel.text(dl, 438.f + 54.f, sy + 22.f, kTubeNumeralSize, leg, "BROAD", 0);
            panel.text(dl, 438.f, legendY, kTubeLegendSize, leg, "BANDWIDTH", 0);

            tubeKnob(dl, "thb", kParamTubeEqHfBoostGain, 511.f, ky, kTubeMainR, "BOOST", kSkirt10, 11, 1.f, progIn);
            tubeKnob(dl, "tha", kParamTubeEqHfAttenGain, 621.f, ky, kTubeMainR, "ATTEN", kSkirt10, 11, 1.f, progIn);
            tubeSwitch(dl, "thbf", kParamTubeEqHfBoostFreq, 566.f, sy, kTubeSwitchR, "KCS", kKcsTyping, progIn);
            panel.text(dl, 566.f, legendY, kTubeLegendSize, leg, "HIGH FREQUENCY", 0);

            tubeSwitch(dl, "thaf", kParamTubeEqHfAttenFreq, 709.f, 302.f, kTubeSelR, "ATTEN SEL", kAttSelTyping, progIn,
                       0.f, TubeSwitchLook::arrowhead);
        }

        // --- mid-range EQ: low peak, dip, high peak ---
        {
            // IN, as on the unit, takes its network out and leaves the amplifier in. POWER puts
            // the whole unit in the path or takes it out (out, it is as if it were not there);
            // its lamp shows it, as the unit's does.
            const bool midPower = values[kParamTubeEqMidEnabled] > 0.5f;
            const float y = 560.f;
            tubeToggle(dl, "tmidin", 108.f, 566.f, "IN", values[kParamTubeEqMidIn] > 0.5f, midPower,
                       [this] { toggleParam(kParamTubeEqMidIn); });
            tubeSwitch(dl, "tmlf", kParamTubeEqMidLowFreq, 180.f, y, kTubeSwitchR, nullptr, kLowPkTyping, midOn);
            tubeKnob(dl, "tmlp", kParamTubeEqMidLowPeak, 282.f, y, kTubeMainR, "PEAK", kSkirt10, 11, 1.f, midOn);
            tubeSwitch(dl, "tmdf", kParamTubeEqMidDipFreq, 395.f, y, kTubeSwitchR, nullptr, kDipTyping, midOn, 40.f);
            tubeKnob(dl, "tmd",  kParamTubeEqMidDip, 501.f, y, kTubeMainR, "DIP", kSkirt10, 11, 1.f, midOn);
            tubeSwitch(dl, "tmhf", kParamTubeEqMidHighFreq, 596.f, y, kTubeSwitchR, nullptr, kHighPkTyping, midOn);
            tubeKnob(dl, "tmhp", kParamTubeEqMidHighPeak, 691.f, y, kTubeMainR, "PEAK", kSkirt10, 11, 1.f, midOn);
            tubeLamp(dl, 784.f, 520.f, midPower && values[kBypass] <= 0.5f);
            tubeToggle(dl, "tmidpw", 784.f, 590.f, "POWER", midPower, true, [this] { toggleParam(kParamTubeEqMidEnabled); });
            const ImU32 ink = midOn ? th::legend : th::legendDim;
            panel.text(dl, 180.f, 603.f, kTubeLegendSize, ink, "Hz", 0);
            panel.text(dl, 395.f, 603.f, kTubeLegendSize, ink, "Hz / kHz", 0);
            panel.text(dl, 596.f, 603.f, kTubeLegendSize, ink, "kHz", 0);
            panel.text(dl, 0.5f * (kMidPlate[0] + kMidPlate[2]), 630.f, kTubeLegendSize,
                       midPower ? th::legend : th::legendDim, "MID-RANGE EQUALIZER", 0, true);
        }

        // --- this plug-in's trims: input, drive, output ---
        {
            static const char* const kTrim[] = { "-12", "0", "+12" };
            static const char* const kDrive[] = { "0", "50", "100" };
            const float cx = 0.5f * (kTrimStrip[0] + kTrimStrip[2]);
            tubeKnob(dl, "tin",  kParamTubeEqInputGain,  cx, 306.f, kTubeTrimR, "INPUT",  kTrim, 3, 1.f, true, TubeKnobLook::nub);
            tubeKnob(dl, "tdrv", kParamTubeEqTubeDrive,  cx, 447.f, kTubeTrimR, "DRIVE",  kDrive, 3, 100.f, true, TubeKnobLook::nub);
            tubeKnob(dl, "tout", kParamTubeEqOutputGain, cx, 588.f, kTubeTrimR, "OUTPUT", kTrim, 3, 1.f, true, TubeKnobLook::nub);
        }
    }

    // Labels printed around a control, one per position, spread across the knob's sweep.
    void tubeSkirt(ImDrawList* dl, float cx, float cy, float radius, const char* const* labels, int n,
                   ImU32 col, bool continuous = false) const
    {
        const float size = std::max(kTubeNumeralSize, 9.f / sc());
        for (int i = 0; i < n; ++i)
        {
            const float t = n > 1 ? (float)i / (float)(n - 1) : 0.5f;
            const float a = tubeAngle(t);
            const float x = cx + std::sin(a) * radius, y = cy - std::cos(a) * radius;
            if (continuous && n == 11 && sc() < 0.85f && i % 2 != 0)
                dl->AddLine(panel.P(x, y), panel.P(x - 3.f * std::sin(a), y + 3.f * std::cos(a)), col, sc());
            else
                panel.text(dl, x, y - 0.5f * size, size, col, labels[i], 0);
        }
    }

    // ---- Tube face: faceplates and control bodies ----
    // The shared knob widget runs every gesture (drag, Shift fine, wheel, typed entry,
    // reset) and the value bubble; the Tube face draws the bodies itself, in a draw-list
    // channel under the widget, after the widget has taken this frame's input (so a body
    // never lags its value and never covers the typed-entry field).

    enum class TubeKnobLook { fluted, nub };
    enum class TubeSwitchLook { lever, arrowhead };

    static float tubeAngle(float t) { return (-135.f + 270.f * t) * 3.14159265f / 180.f; }

    // Paint a circular bevel under a fixed upper-left light (six segments: a hex nut). Keep
    // the rim's antialias coverage when tinting its vertices, including at small zoom.
    static void tubeDisc(ImDrawList* dl, ImVec2 c, float r, ImU32 light, ImU32 dark, int segments = 40)
    {
        const int first = dl->VtxBuffer.Size;
        dl->AddCircleFilled(c, r, IM_COL32_WHITE, segments);
        const ImVec2 reach(r * 0.55f, r * 0.82f);
        ImGui::ShadeVertsLinearColorGradientKeepAlpha(dl, first, dl->VtxBuffer.Size,
                                                      c - reach, c + reach, light, dark);
    }

    // A rack faceplate: rim, the lit top edge, rack-ear slots at both ends, a screw in each
    // corner.
    void tubePlate(ImDrawList* dl, const float* r)
    {
        namespace th = tubeTheme;
        const float s = sc();
        const ImVec2 a = panel.P(r[0], r[1]), b = panel.P(r[2], r[3]);
        dl->AddRectFilled(a, b, th::plate, 3.f * s);
        dl->AddRectFilledMultiColor(a + ImVec2(s, s), b - ImVec2(s, s),
                                    th::sheenTopLeft, th::sheenTopRight, th::sheenBottomRight, th::sheenBottomLeft);
        dl->AddLine(ImVec2(a.x + 3.f * s, a.y + 1.2f * s), ImVec2(b.x - 3.f * s, a.y + 1.2f * s), th::plateBevel, 1.2f * s);
        dl->AddRect(a, b, th::plateRim, 3.f * s, 0, 1.4f * s);
        const float h = r[3] - r[1];
        for (float x : { r[0], r[2] })
            for (float y : { r[1] + 0.3f * h, r[3] - 0.3f * h })
                dl->AddRectFilled(panel.P(x - 9.f, y - 5.f), panel.P(x + 9.f, y + 5.f), th::rackEar, 5.f * s);
        for (float x : { r[0] + 24.f, r[2] - 24.f })
            for (float y : { r[1] + 20.f, r[3] - 20.f })
                tubeScrew(dl, x, y);
    }

    void tubeScrew(ImDrawList* dl, float cx, float cy)
    {
        namespace th = tubeTheme;
        const float s = sc();
        const ImVec2 c = panel.P(cx, cy);
        const float r = 5.5f * s;
        dl->AddCircleFilled(ImVec2(c.x + 0.8f * s, c.y + 1.2f * s), r, th::knobShadow, 20);
        tubeDisc(dl, c, r, th::screwSlot, th::screwHead);
        tubeDisc(dl, c, r * 0.83f, th::chromeLight, th::screwShade);
        const float a = std::fmod(cx * 0.37f + cy * 0.11f, 3.14159265f);   // slots left at odd angles
        const ImVec2 d(std::cos(a) * r * 0.78f, std::sin(a) * r * 0.78f);
        dl->AddLine(ImVec2(c.x - d.x, c.y - d.y), ImVec2(c.x + d.x, c.y + d.y), th::screwSlot, 1.6f * s);
    }

    // A pilot lamp in a chrome bezel: lit while its unit runs.
    void tubeLamp(ImDrawList* dl, float cx, float cy, bool lit)
    {
        namespace th = tubeTheme;
        const float s = sc();
        const ImVec2 c = panel.P(cx, cy);
        if (lit)
            dl->AddCircleFilled(c, 14.f * s, th::lampGlow, 40);
        tubeDisc(dl, c, 10.8f * s, th::chromeLight, th::knobBody);
        tubeDisc(dl, c, 8.6f * s, th::knobBody, th::chromeShade);
        tubeDisc(dl, c, 7.6f * s, lit ? th::rubyLight : th::lampDark, lit ? th::rubyShade : th::knobBody);
        if (lit)
            tubeDisc(dl, c + ImVec2(0.6f * s, 1.2f * s), 4.7f * s, th::lampLit, th::rubyShade);
        dl->AddCircleFilled(c - ImVec2(2.6f * s, 3.3f * s), 1.6f * s, lit ? th::lampHot : th::knobSheen, 16);
    }

    // A black fluted knob (boost, atten, peak, dip, bandwidth): the skirt, six flutes that
    // turn with it, a domed cap, and a white line on the skirt at the value.
    void tubeFluted(ImDrawList* dl, float cx, float cy, float r, float t)
    {
        namespace th = tubeTheme;
        const float s = sc();
        const ImVec2 c = panel.P(cx, cy);
        const float R = r * s, a = tubeAngle(t);
        for (int i = 4; i > 0; --i)
            dl->AddCircleFilled(c + ImVec2(1.4f, 2.f) * (s * i), R + 0.5f * s * i, th::knobPenumbra, 48);
        dl->AddCircleFilled(c + ImVec2(1.6f * s, 2.6f * s), R, th::knobShadow, 48);
        tubeDisc(dl, c, R, th::capLight, th::bakeliteDark);
        // The sloped skirt catches a broad reflection at eleven o'clock.
        // Its highlight stays on the chassis light as the grip turns.
        constexpr int facets = 72;
        const ImVec2 uv = ImGui::GetFontTexUvWhitePixel();
        dl->PrimReserve(facets * 3, facets * 3);
        ImVec2 lastPoint;
        ImU32 lastColour = 0;
        for (int i = 0; i <= facets; ++i)
        {
            const float angle = (2.f * 3.14159265f) * (i % facets) / float(facets);
            const ImVec2 normal(std::sin(angle), -std::cos(angle));
            const float lit = std::max(0.f, -0.46f * normal.x - 0.89f * normal.y);
            const float gloss = lit * lit * lit;
            const int tone = 15 + int(38.f * lit + 125.f * gloss * gloss);
            const ImU32 colour = IM_COL32(tone + 3, tone + 2, tone, 255);
            const ImVec2 point = c + normal * (R - 0.7f * s);
            if (i > 0)
            {
                dl->PrimVtx(c, uv, th::knobCap);
                dl->PrimVtx(lastPoint, uv, lastColour);
                dl->PrimVtx(point, uv, colour);
            }
            lastPoint = point;
            lastColour = colour;
        }
        const ImVec2 top = c - ImVec2(0.8f * s, 1.8f * s);

        // A lobed grip rises from a round skirt. Each facet turns with the
        // control and reflects the same stationary light as the cap and rim.
        auto gripPoint = [&](int i) {
            const float angle = 2.f * 3.14159265f * float(i % facets) / facets;
            const float radius = R * (0.74f + 0.050f * std::cos(6.f * angle));
            return ImVec2(std::sin(a + angle) * radius, -std::cos(a + angle) * radius);
        };
        dl->PrimReserve(6 * facets, 4 * facets);
        ImVec2 prev = gripPoint(0);
        for (int i = 1; i <= facets; ++i)
        {
            const ImVec2 next = gripPoint(i);
            const ImVec2 tangent = next - prev;
            const float reflection = std::max(0.f, (0.82f * tangent.x - 0.57f * tangent.y)
                                                     / std::hypot(tangent.x, tangent.y));
            const int tone = 18 + int(67.f * reflection * reflection);
            // Share the inner edge with the solid cap. Mesh primitives avoid
            // antialiased seams where the neighbouring facets meet.
            dl->PrimQuadUV(c + prev, c + next, top + next * 0.72f, top + prev * 0.72f,
                           uv, uv, uv, uv, IM_COL32(tone + 2, tone + 1, tone, 255));
            prev = next;
        }
        tubeDisc(dl, top, R * 0.61f, th::bakeliteDark, th::bakeliteLight);
        tubeDisc(dl, top, R * 0.55f, th::bakeliteLight, th::bakeliteDark);
        tubeDisc(dl, top, R * 0.495f, th::capLight, th::knobCap);
        const ImVec2 d(std::sin(a), -std::cos(a));
        dl->AddLine(c + d * (0.77f * R), c + d * (0.98f * R), th::pointer, 2.3f * s);
    }

    // A small round knob with a nub at its value: this plug-in's own trims.
    void tubeNub(ImDrawList* dl, float cx, float cy, float r, float t)
    {
        namespace th = tubeTheme;
        const float s = sc();
        const ImVec2 c = panel.P(cx, cy);
        const float R = r * s, a = tubeAngle(t);
        const ImVec2 d(std::sin(a), -std::cos(a)), n(-d.y, d.x);
        dl->AddCircleFilled(ImVec2(c.x + 1.2f * s, c.y + 2.f * s), R, th::knobShadow, 40);
        dl->AddTriangleFilled(ImVec2(c.x + d.x * R * 1.22f, c.y + d.y * R * 1.22f),
                              ImVec2(c.x + d.x * R * 0.7f + n.x * R * 0.32f, c.y + d.y * R * 0.7f + n.y * R * 0.32f),
                              ImVec2(c.x + d.x * R * 0.7f - n.x * R * 0.32f, c.y + d.y * R * 0.7f - n.y * R * 0.32f),
                              th::knobBody);
        tubeDisc(dl, c, R, th::chromeShade, th::bakeliteDark);
        tubeDisc(dl, c, R * 0.86f, th::capLight, th::knobBody);
        dl->AddLine(ImVec2(c.x + d.x * R * 0.35f, c.y + d.y * R * 0.35f),
                    ImVec2(c.x + d.x * R * 1.1f, c.y + d.y * R * 1.1f), th::pointer, 2.f * s);
    }

    // A bar-shaped selector (the frequency switches): a black bar across a round hub, the end
    // that points marked with a white line.
    void tubeLever(ImDrawList* dl, float cx, float cy, float r, float t)
    {
        namespace th = tubeTheme;
        const float s = sc();
        const ImVec2 c = panel.P(cx, cy);
        const float R = r * s, a = tubeAngle(t);
        const ImVec2 d(std::sin(a), -std::cos(a)), n(-d.y, d.x);
        auto bar = [&](ImVec2 o, float front, float back, float half, ImU32 col)
        {
            dl->AddQuadFilled(ImVec2(o.x + d.x * front + n.x * half, o.y + d.y * front + n.y * half),
                              ImVec2(o.x + d.x * front - n.x * half, o.y + d.y * front - n.y * half),
                              ImVec2(o.x - d.x * back - n.x * half, o.y - d.y * back - n.y * half),
                              ImVec2(o.x - d.x * back + n.x * half, o.y - d.y * back + n.y * half), col);
        };
        const ImVec2 shade(c.x + 1.5f * s, c.y + 2.5f * s);
        dl->AddCircleFilled(shade, R * 0.62f, th::knobShadow, 32);
        bar(shade, R * 1.14f, R * 0.95f, R * 0.36f, th::knobShadow);
        tubeDisc(dl, c, R * 0.76f, th::chromeShade, th::knobBody);
        bar(c, R * 1.14f, R * 0.95f, R * 0.36f, th::knobBody);
        const int first = dl->VtxBuffer.Size;
        bar(c - ImVec2(s, s), R * 1.09f, R * 0.91f, R * 0.30f, IM_COL32_WHITE);
        ImGui::ShadeVertsLinearColorGradientKeepAlpha(dl, first, dl->VtxBuffer.Size,
            c - ImVec2(R, R), c + ImVec2(R, R), th::bakeliteLight, th::knobCap);
        dl->AddLine(ImVec2(c.x + d.x * R * 0.55f, c.y + d.y * R * 0.55f),
                    ImVec2(c.x + d.x * R * 1.0f, c.y + d.y * R * 1.0f), th::pointer, 2.f * s);
    }

    // The attenuation select's knob: a round body drawn out to a point.
    void tubeArrowhead(ImDrawList* dl, float cx, float cy, float r, float t)
    {
        namespace th = tubeTheme;
        const float s = sc();
        const ImVec2 c = panel.P(cx, cy);
        const float R = r * s, a = tubeAngle(t);
        const ImVec2 d(std::sin(a), -std::cos(a)), n(-d.y, d.x);
        auto head = [&](ImVec2 o, ImU32 col)
        {
            dl->AddTriangleFilled(ImVec2(o.x + d.x * R * 1.25f, o.y + d.y * R * 1.25f),
                                  ImVec2(o.x + n.x * R * 0.62f - d.x * R * 0.05f, o.y + n.y * R * 0.62f - d.y * R * 0.05f),
                                  ImVec2(o.x - n.x * R * 0.62f - d.x * R * 0.05f, o.y - n.y * R * 0.62f - d.y * R * 0.05f), col);
            dl->AddCircleFilled(o, R * 0.72f, col, 32);
        };
        head(ImVec2(c.x + 1.2f * s, c.y + 2.f * s), th::knobShadow);
        head(c, th::knobBody);
        dl->AddCircleFilled(c, R * 0.46f, th::knobFlute, 28);
        dl->AddCircleFilled(ImVec2(c.x - R * 0.12f, c.y - R * 0.14f), R * 0.28f, th::knobSheen, 20);
        dl->AddLine(ImVec2(c.x + d.x * R * 0.5f, c.y + d.y * R * 0.5f),
                    ImVec2(c.x + d.x * R * 1.15f, c.y + d.y * R * 1.15f), th::pointer, 1.8f * s);
    }

    // A continuous control with its printed scale. dispMul scales the value the bubble and
    // typed entry show (Bandwidth: 0..1 shown as 0..10; Drive: 0..1 shown in percent).
    void tubeKnob(ImDrawList* dl, const char* id, uint32_t pid, float cx, float cy, float r,
                  const char* legend, const char* const* scale, int n, float dispMul = 1.f, bool active = true,
                  TubeKnobLook look = TubeKnobLook::fluted)
    {
        namespace th = tubeTheme;
        const MqParam& mp = kMqParams[pid];
        const float skirt = r + kTubeScaleGap;
        const ImU32 print = look == TubeKnobLook::nub ? th::stripText : (active ? th::legend : th::legendDim);
        if (legend) panel.text(dl, cx, cy - skirt - 26.f, kTubeLegendSize, print, legend, 0, true);
        tubeSkirt(dl, cx, cy, skirt, scale, n, print, true);
        const char* fmt = dispMul >= 100.f ? "%.0f" : "%.1f";
        const char* suffix = pid == kParamTubeEqTubeDrive ? "%" : (mp.unit[0] ? " dB" : "");
        dl->ChannelsSplit(2);
        dl->ChannelsSetCurrent(1);
        panel.knob(id, pid, mp.min, mp.max, cx, cy, r, values[pid], mp.def,
                   false, false, fmt, suffix, 0, true, false, nullptr, false, dispMul, 0.f);
        dl->ChannelsSetCurrent(0);
        const float t = mp.max > mp.min ? (values[pid] - mp.min) / (mp.max - mp.min) : 0.f;
        if (look == TubeKnobLook::nub) tubeNub(dl, cx, cy, r, t);
        else                           tubeFluted(dl, cx, cy, r, t);
        dl->ChannelsMerge();
    }

    // A rotary switch with its positions printed around it. The bubble shows the exact
    // frequency of the position it is on, and typing a printed position or a frequency
    // turns the switch (see parseTubeSwitch).
    void tubeSwitch(ImDrawList* dl, const char* id, uint32_t pid, float cx, float cy, float r,
                    const char* legend, const TubeSwitchTyping& sw, bool active, float numeralRadius = 0.f,
                    TubeSwitchLook look = TubeSwitchLook::lever)
    {
        namespace th = tubeTheme;
        const MqParam& mp = kMqParams[pid];
        const float skirt = numeralRadius > 0.f ? numeralRadius : r + 14.f;
        const ImU32 print = active ? th::legend : th::legendDim;
        if (legend) panel.text(dl, cx, cy - skirt - 26.f, kTubeLegendSize, print, legend, 0, true);
        tubeSkirt(dl, cx, cy, skirt, sw.printed, sw.n, print);
        const char* label = mp.choices ? mp.choices[choiceIdx(pid)] : "";
        dl->ChannelsSplit(2);
        dl->ChannelsSetCurrent(1);
        panel.knob(id, pid, mp.min, mp.max, cx, cy, r, values[pid], mp.def,
                   true, false, "%.0f", "", 0, true, false, nullptr, false, 1.f, 0.f,
                   nullptr, false, label, false, 0.f, 0.f, false, false, 9.5f, false, false,
                   nullptr, nullptr, const_cast<TubeSwitchTyping*>(&sw), false, parseTubeSwitch);
        dl->ChannelsSetCurrent(0);
        const float t = mp.max > mp.min ? (values[pid] - mp.min) / (mp.max - mp.min) : 0.f;
        if (look == TubeSwitchLook::arrowhead) tubeArrowhead(dl, cx, cy, r, t);
        else                                   tubeLever(dl, cx, cy, r, t);
        dl->ChannelsMerge();
    }

    // A chrome bat-handle toggle (the units' IN switches, the mid-range unit's POWER): lever
    // up is on. `active` false dims its legend (a switch of a unit that is out); it still
    // switches.
    template <class Fn>
    void tubeToggle(ImDrawList* dl, const char* id, float cx, float cy, const char* label, bool on, bool active, Fn onClick)
    {
        namespace th = tubeTheme;
        const float s = sc();
        const ImVec2 b0 = panel.P(cx - 14.f, cy - 26.f), b1 = panel.P(cx + 14.f, cy + 26.f);
        ImGui::SetCursorScreenPos(b0);
        // The pointer turns it over on press, as a toggle does; keyboard navigation reaches it
        // (Space or Enter turns it over), as it reached the menu these switches replaced. Its
        // focus ring is drawn below, in place of ImGui's cursor.
        ImGui::PushStyleColor(ImGuiCol_NavCursor, headerTheme::noNavCursor);
        const bool turned = ImGui::InvisibleButton(id, b1 - b0, ImGuiButtonFlags_EnableNav | ImGuiButtonFlags_PressedOnClick);
        ImGui::PopStyleColor();
        if (turned) onClick();
        const bool hov = ImGui::IsItemHovered();
        const bool focused = ImGui::IsItemFocused() && ImGui::GetIO().NavVisible;
        const ImVec2 c = panel.P(cx, cy);
        const ImVec2 tip(c.x, c.y + (on ? -19.f : 19.f) * s);
        const ImVec2 shade(1.f * s, 1.6f * s);   // cast down and right, as every part's
        dl->AddCircleFilled(c + shade, 9.f * s, th::knobShadow, 6);
        tubeDisc(dl, c, 9.f * s, th::chrome, th::chromeShade, 6);              // hex nut
        tubeDisc(dl, c, 5.5f * s, th::chromeLight, th::chromeShade);
        dl->AddLine(c + shade, tip + shade, th::knobShadow, 5.f * s);
        dl->AddLine(c, tip, th::chromeShade, 5.f * s);                         // lever
        dl->AddLine(ImVec2(c.x - 0.8f * s, c.y), ImVec2(tip.x - 0.8f * s, tip.y), th::chrome, 2.4f * s);
        tubeDisc(dl, tip, 3.8f * s, th::chromeLight, th::chromeShade);         // its rounded end
        if (hov || focused) dl->AddCircle(c, 13.f * s, focused ? th::focus : th::hover, 24, (focused ? 1.6f : 1.2f) * s);
        if (label) panel.text(dl, cx, cy - 44.f, kTubeLegendSize, active ? th::legend : th::legendDim, label, 0, true);
    }

    template <class Fn>
    void headerButton(ImDrawList* dl, const char* id, float x0, float y0, float x1, float y1,
                      const char* label, ImU32 bg, ImU32 fg, Fn onClick)
    {
        const ImVec2 b0 = panel.P(x0, y0), b1 = panel.P(x1, y1);
        ImGui::SetCursorScreenPos(b0);
        ImGui::InvisibleButton(id, ImVec2(b1.x - b0.x, b1.y - b0.y));
        const bool hov = ImGui::IsItemHovered();
        if (ImGui::IsItemClicked()) onClick();
        // JUCE drawToggleButton chrome (MultiQLookAndFeel.h:219-281): radius 5, thin
        // 0xFF3a3a3e border (0xFF4a4a50 on hover).
        dl->AddRectFilled(b0, b1, bg, 5.0f * sc());
        dl->AddRect(b0, b1, hov ? IM_COL32(74, 74, 80, 220) : IM_COL32(58, 58, 62, 200), 5.0f * sc(), 0, 1.0f * sc());
        panel.text(dl, 0.5f * (x0 + x1), y0 + 0.5f * (y1 - y0) - 6.f, 10.5f, fg, label, 0, true);
    }

    void cycleParam(uint32_t id, int n)
    {
        float nv = values[id] + 1.0f; if (nv > n - 1 + 0.5f) nv = 0.0f;
        editParameter(id, true); values[id] = nv; setParameterValue(id, nv); editParameter(id, false);
    }
    void toggleParam(uint32_t id)
    {
        float nv = values[id] > 0.5f ? 0.0f : 1.0f;
        editParameter(id, true); values[id] = nv; setParameterValue(id, nv); editParameter(id, false);
    }

    // Apply a British factory preset (mqprog::kBritishPrograms). Mirrors the shell's
    // loadProgram + applyDigitalPreset: reset the British param group to layout
    // defaults, then apply the preset's sparse (paramIndex,value) overrides (which
    // include eq_type=British, so the character stays selected).
    void applyPreset(int idx)
    {
        if (idx < 0 || idx >= mqprog::kNumBritishPrograms) return;
        auto setP = [&](uint32_t id, float v) {
            editParameter(id, true); values[id] = v; setParameterValue(id, v); editParameter(id, false); };
        for (uint32_t i = kParamBritishHpfFreq; i <= kParamBritishOutputGain; ++i)
            setP(i, kMqParams[i].def);                              // reset British group
        setP(kParamEqType, (float)kBritishModeIndex);              // keep British character
        const mqprog::Program& prog = mqprog::kBritishPrograms[idx];
        for (int i = 0; i < prog.count; ++i) setP(prog.pairs[i].idx, prog.pairs[i].val);
        currentPreset = idx;
        pushUiPresets();
    }

    //========================================================================
    // response graph + spectrum
    //========================================================================
    // Multi-Q's British audio path IS duskaudio::FourKEQDSP (see MultiQDSP.cpp),
    // so the curve is drawn by that core's own helper. It used to draw the
    // pre-#155 parallel model (bandK/voicedMidQ/bellQ summed into one complex
    // response) while the core ran the calibrated series topology, so curve and
    // sound had silently diverged in British mode.
    //
    // Multi-Q's British parameter ranges are WIDER than the calibration anchors,
    // and the values below are passed through raw on purpose. The anchor tables
    // interpolate inside their domain and hold the endpoint outside it, so the
    // overshoot is a dead zone. Measured against the anchors (bit-identical
    // results at both ends of each pair):
    //
    //   gains  +/-20 exposed vs +/-15 calibrated   dead above 15 dB
    //   Q      0.4-4.0        vs 0.5-3.0           dead below 0.5, above 3.0
    //   LF f   30-480         vs 30-450            dead above 450 Hz
    //   HPF    20-500         vs 16-350            dead above 350 Hz
    //   LPF    3000-20000     vs 3000-15201        dead above 15201 Hz
    //
    // This is NOT a drawing bug and must not be "fixed" here: MultiQPlugin.cpp
    // hands britishEQ the same raw control values, so the AUDIO clamps at the
    // same anchors. Rescaling or re-domaining them for the curve alone would
    // re-open exactly the curve-vs-sound divergence #160 closed. Narrowing the
    // exposed ranges instead would change the normalised-to-real mapping of
    // shipped host parameters and silently move every saved session and
    // automation lane, so it is a deliberate product decision, not a cleanup.
    duskaudio::FourKEQDSP::CurveControls curveControls() const
    {
        duskaudio::FourKEQDSP::CurveControls c;
        c.baseSampleRate = getSampleRate() > 0.0 ? getSampleRate() : 48000.0;
        c.oversampling = values[kOversampling];
        c.black        = values[kEqType] > 0.5f;
        c.hpfEnabled   = values[kHpfEnabled] > 0.5f;
        c.lpfEnabled   = values[kLpfEnabled] > 0.5f;
        c.hpfFreq      = values[kHpfFreq];
        c.lpfFreq      = values[kLpfFreq];
        c.lfGain = values[kLfGain]; c.lfFreq = values[kLfFreq]; c.lfBell = values[kLfBell];
        c.lmGain = values[kLmGain]; c.lmFreq = values[kLmFreq]; c.lmQ    = values[kLmQ];
        c.hmGain = values[kHmGain]; c.hmFreq = values[kHmFreq]; c.hmQ    = values[kHmQ];
        c.hfGain = values[kHfGain]; c.hfFreq = values[kHfFreq]; c.hfBell = values[kHfBell];
        // Live here, unlike 4K EQ's retired slot: MultiQDSP routes British
        // through the same FourKEQDSP and forwards this knob via
        // britishEQ.setSaturation(), so the insertion loss really does move
        // from -0.11 dB to -1.21 dB across the range.
        c.saturation = values[kSaturation];
        return c;
    }

    static constexpr const char* kRangeLabels[5] = { "+/-6 dB", "+/-12 dB", "+/-18 dB", "+/-30 dB", "Warped" };
    float graphRangeDb() const { static const float R[4] = { 6.f, 12.f, 18.f, 30.f }; return graphRangeIdx < 4 ? R[graphRangeIdx] : 18.f; }
    float dbToNy(float db) const
    {
        if (graphRangeIdx == 4)
        {
            const float m = 24.0f;
            float d = db < -m ? -m : (db > m ? m : db);
            const float tt = (d >= 0.f ? 1.f : -1.f) * std::sqrt(std::abs(d) / m);
            return 0.5f - 0.5f * tt;
        }
        const float r = graphRangeDb();
        float d = db < -r ? -r : (db > r ? r : db);
        return 0.5f - 0.5f * (d / r);
    }

    void drawCredits(ImDrawList* dl, float winW, float winH, bool blockAction)
    {
        dl->AddRectFilled(ImVec2(0, 0), ImVec2(winW, winH), IM_COL32(0, 0, 0, 205));

        const float s = sc();
        constexpr std::size_t nameColumns = 3;
        const float LN = 21.f * s, LH = 26.f * s, GAP = 12.f * s;
        const float titleH = 40.f * s, subH = 30.f * s, footH = 62.f * s, padY = 30.f * s;
        const auto& tiers = duskdaf::patreonTiers();
        const auto rowsFor = [&](std::size_t count) {
            return (count + nameColumns - 1) / nameColumns;
        };
        float tierContentH = 0.f;
        for (const auto& t : tiers)
            if (!t.names.empty())
                tierContentH += LH + (float)rowsFor(t.names.size()) * LN + GAP;
        float contentH = titleH + subH + footH;
        contentH += tierContentH;

        const float cardW = 480.f * s;
        float cardH = contentH + 2.f * padY;
        if (cardH > winH * 0.95f) cardH = winH * 0.95f;
        const ImVec2 cc(winW * 0.5f, winH * 0.5f);
        const ImVec2 c0(cc.x - cardW * 0.5f, cc.y - cardH * 0.5f), c1(cc.x + cardW * 0.5f, cc.y + cardH * 0.5f);
        dl->AddRectFilled(c0, c1, IM_COL32(26, 27, 30, 255), 8.f * s);
        dl->AddRect(c0, c1, IM_COL32(90, 92, 98, 255), 8.f * s, 0, 1.5f * s);

        auto textAt = [&](float xCenter, float yPx, float sz, ImU32 col,
                          const char* txt, bool bold, float fitWidth) {
            float fsz = sz * s;
            ImFont* f = panel.pickFont(fsz);
            ImVec2 ts = f->CalcTextSizeA(fsz, FLT_MAX, 0.f, txt);
            for (int pass = 0; fitWidth > 0.f && ts.x > fitWidth && pass < 4; ++pass)
            {
                fsz *= 0.995f * fitWidth / ts.x;
                f = panel.pickFont(fsz);
                ts = f->CalcTextSizeA(fsz, FLT_MAX, 0.f, txt);
            }
            const float px = std::floor(xCenter - ts.x * 0.5f + 0.5f), py = std::floor(yPx + 0.5f);
            dl->AddText(f, fsz, ImVec2(px, py), col, txt);
            (void)bold;
        };
        auto ctext = [&](float yPx, float sz, ImU32 col, const char* txt, bool bold) {
            textAt(cc.x, yPx, sz, col, txt, bold, 0.f);
        };

        float y = c0.y + padY;
        ctext(y, 24.f, IM_COL32(238, 236, 228, 255), "SUPPORTERS", true); y += titleH;
        ctext(y, 13.f, IM_COL32(160, 162, 166, 255), "Thank you to our Patreon supporters", false); y += subH;

        const float listTop = y;
        const float listBottom = c1.y - footH;
        const float visibleListH = std::max(0.f, listBottom - listTop);
        const float maxScroll = std::max(0.f, tierContentH + padY - visibleListH);
        const ImVec2 mouse = ImGui::GetMousePos();
        const bool mouseOverList = mouse.x >= c0.x && mouse.x < c1.x
                                && mouse.y >= listTop && mouse.y < listBottom;
        if (!blockAction && mouseOverList && ImGui::GetIO().MouseWheel != 0.f)
            creditsScroll -= ImGui::GetIO().MouseWheel * 42.f * s;
        creditsScroll = std::max(0.f, std::min(creditsScroll, maxScroll));
        y -= creditsScroll;
        dl->PushClipRect(ImVec2(c0.x, listTop), ImVec2(c1.x, listBottom), true);

        for (const auto& tier : tiers)
        {
            if (tier.names.empty()) continue;
            ctext(y, 15.f, IM_COL32(150, 172, 214, 255), tier.title, true); y += LH;
            const float namesLeft = c0.x + 18.f * s;
            const float columnWidth = (cardW - 36.f * s) / (float)nameColumns;
            for (std::size_t i = 0; i < tier.names.size(); ++i)
            {
                const float columnCenter = namesLeft + ((float)(i % nameColumns) + 0.5f) * columnWidth;
                const float rowY = y + (float)(i / nameColumns) * LN;
                textAt(columnCenter, rowY, 15.f, IM_COL32(220, 220, 216, 255),
                       tier.names[i], false, columnWidth - 8.f * s);
            }
            y += (float)rowsFor(tier.names.size()) * LN;
            y += GAP;
        }
        dl->PopClipRect();
        if (maxScroll > 0.f)
        {
            const float trackTop = listTop + 4.f * s;
            const float trackBottom = listBottom - 4.f * s;
            const float trackH = trackBottom - trackTop;
            const float thumbH = std::max(24.f * s,
                trackH * visibleListH / (tierContentH + padY));
            const float thumbY = trackTop + (trackH - thumbH) * creditsScroll / maxScroll;
            const float scrollX = c1.x - 7.f * s;
            dl->AddRectFilled(ImVec2(scrollX, trackTop), ImVec2(scrollX + 2.f * s, trackBottom),
                              IM_COL32(70, 72, 78, 180), 1.f * s);
            dl->AddRectFilled(ImVec2(scrollX - 1.f * s, thumbY),
                              ImVec2(scrollX + 3.f * s, thumbY + thumbH),
                              IM_COL32(150, 152, 158, 220), 2.f * s);
        }
        static const char* const actionLabel = "Open crash log folder";
        ImFont* const actionFont = panel.pickFont(12.f * s);
        const ImVec2 actionSize = actionFont->CalcTextSizeA(12.f * s, FLT_MAX, 0.f, actionLabel);
        const ImVec2 actionPos(cc.x - 0.5f * actionSize.x, c1.y - 49.f * s);
        const ImVec2 actionHitMin(actionPos.x - 5.f * s, actionPos.y - 3.f * s);
        const ImVec2 actionHitMax(actionHitMin.x + actionSize.x + 10.f * s,
                                  actionHitMin.y + actionSize.y + 6.f * s);
        const bool actionHovered = !blockAction
                                && mouse.x >= actionHitMin.x && mouse.x < actionHitMax.x
                                && mouse.y >= actionHitMin.y && mouse.y < actionHitMax.y;
        const bool mouseReleased = ImGui::IsMouseReleased(0);
        if (creditsActionPressOwned && !ImGui::IsMouseDown(0) && !mouseReleased)
            creditsActionPressOwned = false;
        if (actionHovered && ImGui::IsMouseClicked(0))
            creditsActionPressOwned = true;
        const bool actionPressOwned = creditsActionPressOwned;
        const bool actionClicked = actionPressOwned && actionHovered && mouseReleased;
        if (mouseReleased)
            creditsActionPressOwned = false;
        const ImU32 actionColor = actionHovered ? IM_COL32(218, 178, 126, 255)
                                                : IM_COL32(184, 144, 96, 255);
        if (actionHovered) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        dl->AddText(actionFont, 12.f * s, actionPos, actionColor, actionLabel);
        dl->AddLine(ImVec2(actionPos.x, actionPos.y + actionSize.y + 1.f * s),
                    ImVec2(actionPos.x + actionSize.x, actionPos.y + actionSize.y + 1.f * s),
                    actionColor, 1.f * s);
        ctext(c1.y - 22.f * s, 11.f, IM_COL32(140, 142, 148, 255), "click anywhere else to close", false);

        if (actionClicked) DuskCrashLog::openLogFolder();
        else if (!blockAction && ImGui::IsKeyPressed(ImGuiKey_Escape))
        {
            showCredits = false;
            creditsActionPressOwned = false;
        }
        else if (!creditsArmed) { if (!ImGui::IsMouseDown(0)) creditsArmed = true; }
        else if (!blockAction && mouseReleased && !mouseOverList
                 && !actionPressOwned && !actionHovered && !ImGui::IsAnyItemActive())
            showCredits = false;
    }

    void drawGraph(ImDrawList* dl)
    {
        dl->AddRectFilled(panel.P(GX0 - 3, GY0 - 3), panel.P(GX1 + 3, GY1 + 3), IM_COL32(60, 60, 63, 255), 3.0f * sc());
        dl->AddRectFilled(panel.P(GX0, GY0), panel.P(GX1, GY1), IM_COL32(14, 16, 18, 255));
        dl->PushClipRect(panel.P(GX0, GY0), panel.P(GX1, GY1), true);

        for (int i = 0; i < (int)(sizeof(kGridF) / sizeof(kGridF[0])); ++i)
        {
            const float lx = flog(kGridF[i]);
            const float x = GX0 + lx * (GX1 - GX0);
            dl->AddLine(panel.P(x, GY0), panel.P(x, GY1), IM_COL32(40, 43, 47, 255), 1.0f * sc());
            // This shallow plot reserves the left edge for its five dB graduations.
            if (kGridF[i] == 100 || kGridF[i] == 1000 || kGridF[i] == 10000)
                frequencyLabel(dl, i, x, GY1, IM_COL32(146, 150, 156, 255));
        }
        {
            const float R = graphRangeDb();
            const float ticks[5] = { -R, -0.5f * R, 0.f, 0.5f * R, R };
            for (int i = 0; i < 5; ++i)
            {
                const float db = ticks[i];
                const float y = GY0 + dbToNy(db) * (GY1 - GY0);
                dl->AddLine(panel.P(GX0, y), panel.P(GX1, y),
                            db == 0.f ? IM_COL32(64, 68, 74, 255) : IM_COL32(34, 36, 40, 255), 1.0f * sc());
                char b[8]; std::snprintf(b, sizeof(b), "%+d", (int)db);
                const float size = std::max(11.f, 8.f / sc());
                const float ly = std::clamp(y - size * 0.5f, GY0 + 1.f, GY1 - size - 1.f);
                panel.text(dl, GX0 + 5, ly, size, IM_COL32(150, 154, 160, 255), db == 0 ? "0" : b, -1);
            }
        }

        if (showFft)
            drawSpectrum(dl, GX0, GY0, GX1, GY1);
        const int N = 240;
        std::vector<ImVec2> pts; pts.reserve(N);
        // Design the curve's sections ONCE, then evaluate per point: everything
        // except the magnitude lookup is identical at all N frequencies.
        const auto curve = duskaudio::FourKEQDSP::designCurve(curveControls());
        for (int i = 0; i < N; ++i)
        {
            const float lx = (float)i / (N - 1);
            const float freq = std::pow(10.0f, std::log10(kFMin) + lx * (std::log10(kFMax) - std::log10(kFMin)));
            float ny = dbToNy(duskaudio::FourKEQDSP::curveDbAt(curve, freq));
            ny = ny < 0 ? 0 : (ny > 1 ? 1 : ny);
            pts.push_back(panel.P(GX0 + lx * (GX1 - GX0), GY0 + ny * (GY1 - GY0)));
        }
        dl->AddPolyline(pts.data(), (int)pts.size(), IM_COL32(236, 236, 236, 255), 0, 2.0f * sc());

        dl->PopClipRect();

        // Vertical-scale selector, top-right of the graph.
        const float rangeWidth = std::max(74.f * sc(), ImGui::CalcTextSize("+/-30 dB").x + 2.f * ImGui::GetStyle().FramePadding.x);
        ImGui::SetCursorScreenPos(panel.P(GX1 - 4.f, GY0 + 4.f) - ImVec2(rangeWidth, 0.f));
        ImGui::SetNextItemWidth(rangeWidth);
        ImGui::PushStyleColor(ImGuiCol_FrameBg, IM_COL32(30, 32, 36, 210));
        ImGui::PushStyleColor(ImGuiCol_PopupBg, IM_COL32(24, 24, 26, 255));
        ImGui::PushStyleColor(ImGuiCol_Header, IM_COL32(70, 90, 120, 255));
        ImGui::PushStyleColor(ImGuiCol_Text, IM_COL32(206, 208, 212, 255));
        if (ImGui::BeginCombo("##graphrange", kRangeLabels[graphRangeIdx], ImGuiComboFlags_NoArrowButton))
        {
            for (int i = 0; i < 5; ++i)
                if (ImGui::Selectable(kRangeLabels[i], i == graphRangeIdx))
                    graphRangeIdx = i;
            ImGui::EndCombo();
        }
        ImGui::PopStyleColor(4);
    }

    // Live post-processing spectrum, drawn as a dim filled polyline BEHIND the
    // response curve. Snapshots the DSP's lock-free analyzer ring (SpectrumRing:
    // ACQUIRE write-index, copy N newest slots, torn frames self-drop), windows +
    // FFTs on the UI thread (shared duskdaf::RealFFT), smooths in dB across frames,
    // and maps log-freq X to the plot rect. Mirrors FourKEQUI::drawSpectrum.
    void drawSpectrum(ImDrawList* dl, float x0, float y0, float x1, float y1)
    {
       #if DAF_PLUGIN_WANT_DIRECT_ACCESS
        const duskaudio::SpectrumRing* ring = nullptr;
        if (multiQGetOutputSpectrum != nullptr)
            if (void* inst = getPluginInstancePointer())
                ring = multiQGetOutputSpectrum(inst);
        if (ring == nullptr) return;

        float buf[kFftSize]; ring->snapshot(buf, kFftSize);
        float mag[kFftSize / 2 + 1]; fft.magnitude(buf, mag);
        // Analyzer ballistics: FAST attack (rise almost instantly to a new peak),
        // SLOW release (fall gently). This is what kills the per-bin jitter that a
        // symmetric time-constant produces on broadband material. Mirrors the JUCE
        // FFTAnalyzer asymmetric temporal smoothing (attack coeff << release coeff).
        const float dt = std::min(std::max(ImGui::GetIO().DeltaTime, 0.f), 0.1f);
        const float atkCoeff = 1.0f - std::exp(-dt * 45.0f);   // ~22 ms attack
        const float relCoeff = 1.0f - std::exp(-dt / 0.40f);   // ~400 ms release
        // Rings fill at the DSP base rate; map bins with the host rate so the
        // spectrum lines up with the log-frequency response curve at any rate.
        const double sr = getSampleRate();
        const float binHz = (float)((sr > 1.0 ? sr : 48000.0) / kFftSize);
        const int half = kFftSize / 2;
        constexpr float kSpecTop = -6.0f, kSpecBot = -84.0f; // dBFS window shown
        // SPATIAL smoothing: triangular-weighted average across +/-2 neighbour bins
        // (weight = 1 - |j|/(W+1)), the same kernel JUCE FFTAnalyzer uses. This is
        // what tames broadband per-bin variance so the trace doesn't crawl.
        constexpr int kW = 2;
        float raw[kFftSize / 2 + 1];
        for (int k = 0; k <= half; ++k) raw[k] = 20.0f * std::log10(mag[k] > 1e-7f ? mag[k] : 1e-7f);
        std::vector<ImVec2> curve; curve.reserve((size_t)half);
        for (int k = 1; k <= half; ++k)
        {
            const float freq = (float)k * binHz;
            float sum = 0.0f, wsum = 0.0f;
            for (int j = -kW; j <= kW; ++j)
            {
                const int idx = k + j;
                if (idx >= 0 && idx <= half)
                {
                    const float w = 1.0f - std::abs((float)j) / (float)(kW + 1);
                    sum += raw[idx] * w; wsum += w;
                }
            }
            const float db = wsum > 0.0f ? sum / wsum : raw[k];
            float& sdb = specDb[(size_t)k];
            sdb += (db - sdb) * (db > sdb ? atkCoeff : relCoeff);
            if (freq < kFMin || freq > kFMax) continue;
            float ny = (kSpecTop - specDb[(size_t)k]) / (kSpecTop - kSpecBot);
            ny = ny < 0 ? 0 : (ny > 1 ? 1 : ny);
            curve.push_back(panel.P(x0 + flog(freq) * (x1 - x0), y0 + ny * (y1 - y0)));
        }
        if (curve.size() >= 2)
        {
            const float baseY = panel.P(x0, y1).y;
            for (size_t i = 0; i + 1 < curve.size(); ++i)
                dl->AddQuadFilled(curve[i], curve[i + 1],
                                  ImVec2(curve[i + 1].x, baseY), ImVec2(curve[i].x, baseY),
                                  IM_COL32(70, 110, 140, 40));
            dl->AddPolyline(curve.data(), (int)curve.size(), IM_COL32(96, 150, 190, 115), 0, 1.1f * sc());
        }
       #else
        (void)dl; (void)x0; (void)y0; (void)x1; (void)y1;
       #endif
    }

    // Digital analyzer FFT size from the resolution param. High (8192) is CAPPED at
    // 4096 because the core SpectrumRing holds 4096 samples (shared class; not worth
    // enlarging just for this). Low=2048, Medium/High=4096.
    int digResolutionFftSize() const
    {
        switch (choiceIdx(kParamAnalyzerResolution))
        {
            case 0:  return 2048;   // Low
            default: return 4096;   // Medium / High (High capped at ring size)
        }
    }

    // Live analyzer for the Digital graph. Selects the PRE-EQ or POST ring by the
    // pre/post param, FFTs on the UI thread at the resolution FFT size, applies the
    // param-driven spatial + temporal smoothing and decay ballistic (Peak vs RMS),
    // maintains a slow-decay peak-hold line, and overlays a frozen snapshot + badge.
    // Separate from British's drawSpectrum so that skin stays byte-for-byte unchanged.
    void drawDigitalSpectrum(ImDrawList* dl, float x0, float y0, float x1, float y1)
    {
       #if DAF_PLUGIN_WANT_DIRECT_ACCESS
        const bool pre = values[kParamAnalyzerPrePost] > 0.5f;
        const duskaudio::SpectrumRing* ring = nullptr;
        if (void* inst = getPluginInstancePointer())
        {
            if (pre) { if (multiQGetInputSpectrum  != nullptr) ring = multiQGetInputSpectrum(inst); }
            else     { if (multiQGetOutputSpectrum != nullptr) ring = multiQGetOutputSpectrum(inst); }
        }
        if (ring == nullptr) return;

        // (re)size the analyzer FFT + buffers when the resolution changes.
        const int fftN = digResolutionFftSize();
        if (fftN != digFftSize_)
        {
            digFftSize_ = fftN;
            digFft_.prepare(fftN);
            digSpecDb_.assign((size_t)(fftN / 2 + 1), -120.0f);
            digPeakDb_.assign((size_t)(fftN / 2 + 1), -120.0f);
            digFrozenDb_.assign((size_t)(fftN / 2 + 1), -120.0f);
        }

        // fixed stack buffers (max 4096-pt FFT) — no per-frame heap churn.
        float buf[4096]; float mag[2049];
        ring->snapshot(buf, fftN);
        digFft_.magnitude(buf, mag);

        const double sr = getSampleRate();
        const float binHz = (float)((sr > 1.0 ? sr : 48000.0) / fftN);
        const int half = fftN / 2;
        constexpr float kSpecTop = -6.0f, kSpecBot = -84.0f;

        // smoothing param -> temporal coeff + spatial ±width (FFTAnalyzer tables).
        const int smoothIdx = choiceIdx(kParamAnalyzerSmoothing);
        static const float kTemporal[4] = { 0.0f, 0.7f, 0.85f, 0.93f };
        static const int   kSpatial[4]  = { 0, 1, 2, 4 };
        const float cT = kTemporal[smoothIdx < 0 ? 0 : (smoothIdx > 3 ? 3 : smoothIdx)];
        const int   kW = kSpatial[smoothIdx < 0 ? 0 : (smoothIdx > 3 ? 3 : smoothIdx)];
        const bool  rms   = choiceIdx(kParamAnalyzerMode) == 1;
        const float decay = values[kParamAnalyzerDecay];                       // dB/s
        const float dt    = std::min(std::max(ImGui::GetIO().DeltaTime, 0.f), 0.1f);
        const float dDb   = decay * dt;                                        // max fall this frame

        float raw[2049];
        for (int k = 0; k <= half; ++k) raw[k] = 20.0f * std::log10(mag[k] > 1e-7f ? mag[k] : 1e-7f);

        std::vector<ImVec2> curve, peak, frozen;
        curve.reserve((size_t)half);
        for (int k = 1; k <= half; ++k)
        {
            // spatial triangular smoothing over ±kW bins (weight = 1 - |j|/(kW+1)).
            float target;
            if (kW > 0)
            {
                float sum = 0.f, wsum = 0.f;
                for (int j = -kW; j <= kW; ++j)
                {
                    const int idx = k + j;
                    if (idx >= 0 && idx <= half)
                    {
                        const float w = 1.0f - std::abs((float)j) / (float)(kW + 1);
                        sum += raw[(size_t)idx] * w; wsum += w;
                    }
                }
                target = wsum > 0.f ? sum / wsum : raw[(size_t)k];
            }
            else target = raw[(size_t)k];

            // temporal ballistic. Peak: fast attack, release limited to `decay` dB/s.
            // RMS: symmetric exponential average (slower, steadier) — matches JUCE.
            float& cur = digSpecDb_[(size_t)k];
            const float prev = cur;
            if (rms)
                cur = 0.9f * cur + 0.1f * target;
            else if (target > cur)
                cur += (target - cur) * (1.0f - cT * 0.5f);
            else
            {
                const float smoothed = cur + (target - cur) * (1.0f - cT);
                cur = std::max(smoothed, prev - dDb);   // don't fall faster than `decay`
            }

            // peak-hold: instant rise, slow (decay dB/s) fall.
            float& ph = digPeakDb_[(size_t)k];
            if (cur > ph) ph = cur; else ph = std::max(cur, ph - dDb);

            const float freq = (float)k * binHz;
            if (freq < kFMin || freq > kFMax) continue;
            const float px = x0 + flog(freq) * (x1 - x0);
            auto toY = [&](float db) { float ny = (kSpecTop - db) / (kSpecTop - kSpecBot); ny = ny < 0 ? 0 : (ny > 1 ? 1 : ny); return y0 + ny * (y1 - y0); };
            curve.push_back(panel.P(px, toY(cur)));
            peak.push_back(panel.P(px, toY(ph)));
            if (digFrozen_) frozen.push_back(panel.P(px, toY(digFrozenDb_[(size_t)k])));
        }

        // main trace (filled) — pre in a warmer tint, post in the familiar blue.
        if (curve.size() >= 2)
        {
            const ImU32 fill = pre ? IM_COL32(150, 110, 70, 40) : IM_COL32(70, 110, 140, 40);
            const ImU32 line = pre ? IM_COL32(190, 150, 96, 130) : IM_COL32(96, 150, 190, 130);
            const float baseY = panel.P(x0, y1).y;
            for (size_t i = 0; i + 1 < curve.size(); ++i)
                dl->AddQuadFilled(curve[i], curve[i + 1], ImVec2(curve[i + 1].x, baseY), ImVec2(curve[i].x, baseY), fill);
            dl->AddPolyline(curve.data(), (int)curve.size(), line, 0, 1.1f * sc());
        }
        // peak-hold line (thin yellow).
        if (peak.size() >= 2)
            dl->AddPolyline(peak.data(), (int)peak.size(), IM_COL32(230, 220, 110, 150), 0, 1.0f * sc());
        // frozen overlay (cyan) + FROZEN badge.
        if (digFrozen_ && frozen.size() >= 2)
        {
            dl->AddPolyline(frozen.data(), (int)frozen.size(), IM_COL32(102, 204, 255, 180), 0, 1.5f * sc());
            const ImVec2 p0 = panel.P(x1 - 66.f, y0 + 6.f), p1 = panel.P(x1 - 6.f, y0 + 22.f);
            dl->AddRectFilled(p0, p1, IM_COL32(20, 60, 90, 220), 3.f * sc());
            dl->AddRect(p0, p1, IM_COL32(102, 204, 255, 220), 3.f * sc(), 0, 1.f * sc());
            panel.text(dl, x1 - 36.f, y0 + 8.f, 9.f, IM_COL32(180, 230, 255, 255), "FROZEN", 0, true);
        }
       #else
        (void)dl; (void)x0; (void)y0; (void)x1; (void)y1;
       #endif
    }

    static float flog(float f) { return (std::log10(f) - std::log10(kFMin)) / (std::log10(kFMax) - std::log10(kFMin)); }

    //========================================================================
    // channel-strip columns
    //========================================================================
    void drawColumns(ImDrawList* dl)
    {
        dl->AddRectFilled(panel.P(COL[0], cY(220)), panel.P(COL[6], cY(662)), kPanel, 4.0f * sc());
        const char* names[6] = { "FILTERS", "LF", "LMF", "HMF", "HF", "MASTER" };
        for (int i = 0; i < 6; ++i)
        {
            const float cx = 0.5f * (COL[i] + COL[i + 1]);
            if (i > 0) dl->AddLine(panel.P(COL[i], cY(224)), panel.P(COL[i], cY(658)), IM_COL32(20, 20, 22, 255), 1.4f * sc());
            panel.text(dl, cx, cY(232), 12, IM_COL32(210, 210, 214, 255), names[i], 0, true);
        }

        // FILTERS — British-style stepped HPF & LPF, then input trim.
        static const char* const HPFL[7] = { "OUT", "20", "70", "120", "200", "300", "350" };
        static const float        HPFF[7] = { 20.f, 20.f, 70.f, 120.f, 200.f, 300.f, 350.f };
        static const char* const LPFL[7] = { "OUT", "12", "8", "5", "4", "3.5", "3" };
        static const float        LPFF[7] = { 12000.f, 12000.f, 8000.f, 5000.f, 4000.f, 3500.f, 3000.f };
        const float fcx = 0.5f * (COL[0] + COL[1]);
        steppedFilterKnob(dl, "hpfknob", fcx, cY(314), 28.f, kHpfEnabled, kHpfFreq, HPFL, HPFF, false, "Hz");
        steppedFilterKnob(dl, "lpfknob", fcx, cY(452), 28.f, kLpfEnabled, kLpfFreq, LPFL, LPFF, true,  "kHz");
        colMetalKnob(dl, "input", kInputGain, -12.f, 12.f, fcx, cY(568), 26, "INPUT", MK_GAIN_V, MK_GAIN_L, 5, "%.1f", " dB");

        // Shared GAIN and Q detent tables.
        static const float GT[11] = { 0.f, .1f, .2f, .3f, .4f, .5f, .6f, .7f, .8f, .9f, 1.f };
        static const float GV[11] = { -15.f, -12.f, -9.f, -6.f, -3.f, 0.f, 3.f, 6.f, 9.f, 12.f, 15.f };
        static const char* const GL[11] = { "-15", "12", "9", "6", "3", "0", "3", "6", "9", "12", "+15" };
        static const float QT[5] = { 0.f, .25f, .5f, .75f, 1.f };
        static const float QV[5] = { 3.f, 2.f, 1.5f, 1.f, .5f };
        static const char* const QL[5] = { "3", "2", "1.5", "1", ".5" };
        static const float FT7[7] = { 0.f, 1.f/6, 2.f/6, 3.f/6, 4.f/6, 5.f/6, 1.f };

        // LF band
        {
            const float lcx = 0.5f * (COL[1] + COL[2]);
            static const float FT[7] = { 0.f, 1.f/6, 2.f/6, 3.f/6, 4.f/6, 5.f/6, 1.f };
            static const float FV[7] = { 30.f, 50.f, 100.f, 200.f, 300.f, 400.f, 450.f };
            static const char* const FL[7] = { "30", "50", "100", "200", "300", "400", "450" };
            consoleDetentKnob(dl, "lfg", lcx, cY(314), 28.f, kLfGain, GT, GV, GL, 11, C_LF_BROWN, "dB", "%.1f dB");
            consoleDetentKnob(dl, "lff", lcx, cY(452), 28.f, kLfFreq, FT, FV, FL, 7, C_LF_BROWN, "Hz", "%.0f Hz");
            metalButton(dl, "lfbell", lcx - 32.f, cY(560), lcx + 32.f, cY(584), kLfBell, "BELL", "SHELF");
        }
        // LMF band
        {
            const float mcx = 0.5f * (COL[2] + COL[3]);
            static const float MFV[7] = { 200.f, 300.f, 800.f, 1000.f, 1500.f, 2000.f, 2500.f };
            static const char* const MFL[7] = { ".2", ".3", ".8", "1", "1.5", "2", "2.5" };
            consoleDetentKnob(dl, "lmg", mcx, cY(314), 28.f, kLmGain, GT, GV, GL, 11, C_LMF_BLUE, "dB", "%.1f dB");
            consoleDetentKnob(dl, "lmf", mcx, cY(452), 28.f, kLmFreq, FT7, MFV, MFL, 7, C_LMF_BLUE, "kHz", "%.0f Hz");
            consoleDetentKnob(dl, "lmq", mcx, cY(590), 28.f, kLmQ, QT, QV, QL, 5, C_LMF_BLUE, "", "Q %.2f");
            bandwidthIcons(dl, mcx, cY(590) + 40.f);
        }
        // HMF band
        {
            const float hcx = 0.5f * (COL[3] + COL[4]);
            static const float HFV[7] = { 600.f, 800.f, 1500.f, 3000.f, 4500.f, 6000.f, 7000.f };
            static const char* const HFL[7] = { ".6", ".8", "1.5", "3", "4.5", "6", "7" };
            consoleDetentKnob(dl, "hmg", hcx, cY(314), 28.f, kHmGain, GT, GV, GL, 11, C_HMF_GREEN, "dB", "%.1f dB");
            consoleDetentKnob(dl, "hmf", hcx, cY(452), 28.f, kHmFreq, FT7, HFV, HFL, 7, C_HMF_GREEN, "kHz", "%.0f Hz");
            consoleDetentKnob(dl, "hmq", hcx, cY(590), 28.f, kHmQ, QT, QV, QL, 5, C_HMF_GREEN, "", "Q %.2f");
            bandwidthIcons(dl, hcx, cY(590) + 40.f);
        }
        // HF band
        {
            const float hcx = 0.5f * (COL[4] + COL[5]);
            static const float XFV[7] = { 1500.f, 2000.f, 5000.f, 8000.f, 10000.f, 14000.f, 16000.f };
            static const char* const XFL[7] = { "1.5", "2", "5", "8", "10", "14", "16" };
            consoleDetentKnob(dl, "hfg", hcx, cY(314), 28.f, kHfGain, GT, GV, GL, 11, C_HF_RED, "dB", "%.1f dB");
            consoleDetentKnob(dl, "hff", hcx, cY(452), 28.f, kHfFreq, FT7, XFV, XFL, 7, C_HF_RED, "kHz", "%.0f Hz");
            metalButton(dl, "hfbell", hcx - 32.f, cY(560), hcx + 32.f, cY(584), kHfBell, "BELL", "SHELF");
        }

        // MASTER
        const float mcx = 0.5f * (COL[5] + COL[6]);
        panelButton(dl, "autogain", mcx - 40, cY(300), mcx + 40, cY(324), "AUTO GAIN",
                    values[kAutoGain] > 0.5f ? kGreenBtn : IM_COL32(50, 50, 54, 255),
                    [&]{ toggleParam(kAutoGain); });
        colMetalKnob(dl, "drive", kSaturation, 0.f, 100.f, mcx, cY(430), 26, "DRIVE", MK_DRIVE_V, MK_DRIVE_L, 5, "%.0f", "");
        colMetalKnob(dl, "outg", kOutputGain, -12.f, 12.f, mcx, cY(556), 26, "OUTPUT", MK_GAIN_V, MK_GAIN_L, 5, "%.1f", " dB");
        // NOTE: FourKEQ's M/S toggle is omitted here (no clean Multi-Q equivalent).
    }

    // knob + name label below + min/max tick labels at the dial ends.
    void colKnob(ImDrawList* dl, const char* id, uint32_t param, float minV, float maxV,
                 float cx, float cy, float r, ImU32 face, const char* name,
                 const char* lmin, const char* lmax, const char* fmt, const char* suffix)
    {
        panel.knob(id, param, minV, maxV, cx, cy, r, values[param], mqDef(param),
                   false, false, fmt, suffix, face);
        const float a0 = duskdaf::DuskPanel::knobAngle(0.0f), a1 = duskdaf::DuskPanel::knobAngle(1.0f);
        panel.text(dl, cx + std::sin(a0) * (r + 14), cy - std::cos(a0) * (r + 14) - 5, 9.5f, IM_COL32(170, 172, 176, 255), lmin, 1);
        panel.text(dl, cx + std::sin(a1) * (r + 14), cy - std::cos(a1) * (r + 14) - 5, 9.5f, IM_COL32(170, 172, 176, 255), lmax, -1);
        panel.text(dl, cx, cy + r + 8, 11.0f, IM_COL32(206, 208, 212, 255), name, 0, true);
    }

    void colMetalKnob(ImDrawList* dl, const char* id, uint32_t param, float minV, float maxV,
                      float cx, float cy, float r, const char* name,
                      const float* TV, const char* const* TL, int nT,
                      const char* fmt, const char* suffix)
    {
        const float range = maxV - minV;
        float t = range > 0.f ? (values[param] - minV) / range : 0.f;
        t = t < 0.f ? 0.f : (t > 1.f ? 1.f : t);
        drawMetalKnobBody(dl, panel.P(cx, cy), r * sc(), t,
                          IM_COL32(150, 152, 156, 255), IM_COL32(30, 30, 33, 255));
        for (int i = 0; i < nT; ++i)
        {
            const float tt = range > 0.f ? (TV[i] - minV) / range : 0.f;
            const float a = duskdaf::DuskPanel::knobAngle(tt);
            const float dx = std::sin(a), dy = -std::cos(a);
            dl->AddCircleFilled(panel.P(cx + dx * (r + 9.f), cy + dy * (r + 9.f)), 1.6f * sc(), IM_COL32(150, 152, 156, 255), 8);
            const int align = dx < -0.25f ? 1 : (dx > 0.25f ? -1 : 0);
            panel.text(dl, cx + dx * (r + 20.f), cy + dy * (r + 20.f) - 5.f, 10.5f, IM_COL32(206, 208, 212, 255), TL[i], align, true);
        }
        panel.text(dl, cx, cy + r + 10.f, 11.0f, IM_COL32(206, 208, 212, 255), name, 0, true);
        panel.knob(id, param, minV, maxV, cx, cy, r, values[param], mqDef(param),
                   false, false, fmt, suffix, 0, /*bodyless*/true);
    }

    template <class Fn>
    void panelButton(ImDrawList* dl, const char* id, float x0, float y0, float x1, float y1,
                     const char* label, ImU32 bg, Fn onClick)
    {
        const ImVec2 b0 = panel.P(x0, y0), b1 = panel.P(x1, y1);
        ImGui::SetCursorScreenPos(b0);
        ImGui::InvisibleButton(id, ImVec2(b1.x - b0.x, b1.y - b0.y));
        const bool hov = ImGui::IsItemHovered();
        if (ImGui::IsItemClicked()) onClick();
        dl->AddRectFilled(b0, b1, bg, 4.0f * sc());
        dl->AddRect(b0, b1, hov ? IM_COL32(200, 200, 205, 220) : IM_COL32(90, 90, 96, 200), 4.0f * sc(), 0, 1.2f * sc());
        panel.text(dl, 0.5f * (x0 + x1), y0 + 0.30f * (y1 - y0), 10.0f, pal().white, label, 0, true);
    }

    //========================================================================
    // British-style stepped filter rotary (HPF & LPF)
    //========================================================================
    static float stepLT(int i) { static const float t[7] = {0.f, 1.f/6, 2.f/6, 3.f/6, 4.f/6, 5.f/6, 1.f}; return t[i]; }

    void stepPosToState(const float* F, float t, bool& en, float& f) const
    {
        if (t < 0.06f) { en = false; f = 0.f; return; }
        en = true;
        if (t <= stepLT(1)) { f = F[1]; return; }
        for (int i = 1; i <= 5; ++i)
            if (t <= stepLT(i + 1)) { const float a = (t - stepLT(i)) / (stepLT(i + 1) - stepLT(i)); f = F[i] + (F[i + 1] - F[i]) * a; return; }
        f = F[6];
    }
    float stepStateToPos(const float* F, bool en, float freq) const
    {
        if (!en) return 0.f;
        float lo = F[1], hi = F[1];
        for (int i = 2; i <= 6; ++i) { lo = std::min(lo, F[i]); hi = std::max(hi, F[i]); }
        const float fr = freq < lo ? lo : (freq > hi ? hi : freq);
        for (int i = 1; i <= 5; ++i)
            if ((fr - F[i]) * (fr - F[i + 1]) <= 0.f)
            {
                const float d = F[i + 1] - F[i];
                const float a = d != 0.f ? (fr - F[i]) / d : 0.f;
                return stepLT(i) + (stepLT(i + 1) - stepLT(i)) * a;
            }
        return 1.f;
    }
    void stepApply(uint32_t enId, uint32_t freqId, const float* F, float t)
    {
        bool en; float f; stepPosToState(F, t, en, f);
        values[enId] = en ? 1.f : 0.f; setParameterValue(enId, values[enId]);
        if (en) { values[freqId] = f; setParameterValue(freqId, f); }
    }

    void steppedFilterKnob(ImDrawList* dl, const char* id, float cx, float cy, float R,
                           uint32_t enId, uint32_t freqId, const char* const* labels,
                           const float* F, bool lowpass, const char* unit)
    {
        const float s = sc();
        const ImVec2 c = panel.P(cx, cy);
        const float RR = R * s;
        auto c01 = [](float v) { return v < 0.f ? 0.f : (v > 1.f ? 1.f : v); };

        const bool en = values[enId] > 0.5f;
        float t = stepStateToPos(F, en, values[freqId]);

        // No button while the value field is open over the knob: it would take
        // every click inside the field (see DuskPanel::knob).
        const bool editing = panel.isEditingValue(id);
        bool hov = false, act = false;
        if (!editing)
        {
            ImGui::SetCursorScreenPos(ImVec2(c.x - RR, c.y - RR));
            ImGui::InvisibleButton(id, ImVec2(2.f * RR, 2.f * RR));
            hov = ImGui::IsItemHovered(); act = ImGui::IsItemActive();
        }
        const bool modKey = ImGui::GetIO().KeyCtrl || ImGui::GetIO().KeySuper;
        if (!editing)
        {
            if (ImGui::IsItemActivated())
            {
                if (modKey)
                { editParameter(enId, true); stepApply(enId, freqId, F, 0.f); editParameter(enId, false); t = 0.f; stepModReset_ = true; }
                else { editParameter(enId, true); editParameter(freqId, true); stepDragT = t; stepModReset_ = false; }
            }
            if (act && !stepModReset_)
            {
                const float sp = ImGui::GetIO().KeyShift ? 0.0008f : 0.005f;
                stepDragT = c01(stepDragT - ImGui::GetIO().MouseDelta.y * sp);
                t = stepDragT; stepApply(enId, freqId, F, t);
            }
            if (ImGui::IsItemDeactivated()) { if (!stepModReset_) { editParameter(enId, false); editParameter(freqId, false); } stepModReset_ = false; }
            if (!modKey && (hov || act) && ImGui::IsMouseDoubleClicked(0))
            { panel.openValueEdit(id, values[freqId]); editParameter(enId, false); editParameter(freqId, false); }
            if (hov && !act)   // independent wheel branch (never skipped)
            {
                const float wh = ImGui::GetIO().MouseWheel;
                if (wh != 0.f)
                {
                    t = c01(t + wh * 0.02f);
                    editParameter(enId, true); editParameter(freqId, true);
                    stepApply(enId, freqId, F, t);
                    editParameter(freqId, false); editParameter(enId, false);
                }
            }
        }

        for (int i = 0; i < 7; ++i)
        {
            const float a = duskdaf::DuskPanel::knobAngle(stepLT(i));
            const float dx = std::sin(a), dy = -std::cos(a);
            dl->AddCircleFilled(panel.P(cx + dx * (R + 9.f), cy + dy * (R + 9.f)), 1.7f * s, IM_COL32(150, 152, 156, 255), 8);
            const int align = dx < -0.25f ? 1 : (dx > 0.25f ? -1 : 0);
            panel.text(dl, cx + dx * (R + 20.f), cy + dy * (R + 20.f) - 5.f, 11.f, IM_COL32(206, 208, 212, 255), labels[i], align, true);
        }

        drawMetalKnobBody(dl, c, RR, t, IM_COL32(150, 152, 156, 255), IM_COL32(30, 30, 33, 255));

        const float iy = cy + R + 22.f;
        if (lowpass)
        {
            ImVec2 ic[4] = { panel.P(cx + 4.f, iy - 3.f), panel.P(cx + 11.f, iy - 3.f), panel.P(cx + 18.f, iy), panel.P(cx + 23.f, iy + 6.f) };
            dl->AddPolyline(ic, 4, IM_COL32(196, 198, 202, 255), 0, 1.4f * s);
            panel.text(dl, cx - 4.f, iy - 9.f, 12.f, IM_COL32(210, 212, 216, 255), unit, 1, true);
        }
        else
        {
            ImVec2 ic[4] = { panel.P(cx - 22.f, iy + 6.f), panel.P(cx - 17.f, iy), panel.P(cx - 10.f, iy - 3.f), panel.P(cx + 4.f, iy - 3.f) };
            dl->AddPolyline(ic, 4, IM_COL32(196, 198, 202, 255), 0, 1.4f * s);
            panel.text(dl, cx + 8.f, iy - 9.f, 12.f, IM_COL32(210, 212, 216, 255), unit, -1, true);
        }

        float typed;
        if (panel.valueEdit(id, cx, cy, R, typed))
        {
            float lo = F[1], hi = F[1];
            for (int i = 2; i <= 6; ++i) { lo = std::min(lo, F[i]); hi = std::max(hi, F[i]); }
            typed = typed < lo ? lo : (typed > hi ? hi : typed);
            editParameter(enId, true); editParameter(freqId, true);
            values[enId] = 1.f;    setParameterValue(enId, 1.f);
            values[freqId] = typed; setParameterValue(freqId, typed);
            editParameter(freqId, false); editParameter(enId, false);
        }
        else if ((hov || act) && !editing)
        {
            char buf[24];
            if (!en) std::snprintf(buf, sizeof(buf), "OUT");
            else if (values[freqId] >= 1000.f) std::snprintf(buf, sizeof(buf), "%.1f kHz", values[freqId] / 1000.f);
            else std::snprintf(buf, sizeof(buf), "%.0f Hz", values[freqId]);
            panel.valueBubble(cx, cy, R, buf);
        }
    }

    void drawMetalKnobBody(ImDrawList* dl, ImVec2 c, float RR, float t, ImU32 capCol, ImU32 pointerCol)
    {
        const float s = sc();
        dl->AddCircleFilled(c, RR, IM_COL32(18, 18, 20, 255), 48);
        dl->AddCircleFilled(c, RR * 0.95f, IM_COL32(88, 90, 94, 255), 48);
        for (int i = 0; i < 20; ++i)
        {
            const float a = (float)i / 20.f * 2.f * duskdaf::DuskPanel::kPi;
            const ImVec2 d(std::sin(a), -std::cos(a));
            dl->AddLine(ImVec2(c.x + d.x * RR * 0.80f, c.y + d.y * RR * 0.80f),
                        ImVec2(c.x + d.x * RR * 0.93f, c.y + d.y * RR * 0.93f), IM_COL32(40, 40, 43, 160), 1.3f * s);
        }
        const float capR = RR * 0.74f;
        dl->AddCircleFilled(c, capR, capCol, 44);
        dl->PushClipRect(ImVec2(c.x - capR, c.y - capR), ImVec2(c.x + capR, c.y + capR), true);
        dl->AddCircleFilled(ImVec2(c.x, c.y + capR * 0.64f), capR * 0.82f, IM_COL32(0, 0, 0, 20), 40);
        dl->AddCircleFilled(ImVec2(c.x, c.y - capR * 0.60f), capR * 0.85f, IM_COL32(255, 255, 255, 13), 40);
        dl->AddCircleFilled(ImVec2(c.x, c.y - capR * 0.72f), capR * 0.55f, IM_COL32(255, 255, 255, 17), 40);
        dl->PopClipRect();
        dl->AddCircle(c, capR, IM_COL32(20, 20, 22, 255), 44, 1.4f * s);
        const float a = duskdaf::DuskPanel::knobAngle(t);
        const ImVec2 pd(std::sin(a), -std::cos(a));
        dl->AddLine(ImVec2(c.x + pd.x * capR * 0.12f, c.y + pd.y * capR * 0.12f),
                    ImVec2(c.x + pd.x * capR * 0.92f, c.y + pd.y * capR * 0.92f), pointerCol, 3.4f * s);
    }

    //========================================================================
    // British-style console band knob (continuous over (t,value) breakpoints)
    //========================================================================
    void consoleDetentKnob(ImDrawList* dl, const char* id, float cx, float cy, float R,
                           uint32_t paramId, const float* T, const float* V,
                           const char* const* labels, int n, ImU32 capCol,
                           const char* unit, const char* fmt)
    {
        const float s = sc();
        const ImVec2 c = panel.P(cx, cy);
        const float RR = R * s;
        auto c01 = [](float v) { return v < 0.f ? 0.f : (v > 1.f ? 1.f : v); };

        float t = duskdaf::knobDetentValueToPos(T, V, n, values[paramId]);

        // No button while the value field is open over the knob: it would take
        // every click inside the field (see DuskPanel::knob).
        const bool editing = panel.isEditingValue(id);
        bool hov = false, act = false;
        if (!editing)
        {
            ImGui::SetCursorScreenPos(ImVec2(c.x - RR, c.y - RR));
            ImGui::InvisibleButton(id, ImVec2(2.f * RR, 2.f * RR));
            hov = ImGui::IsItemHovered(); act = ImGui::IsItemActive();
        }
        const bool modKey = ImGui::GetIO().KeyCtrl || ImGui::GetIO().KeySuper;
        auto setFromT = [&](float tt) { const float nv = duskdaf::knobDetentPosToValue(T, V, n, tt); values[paramId] = nv; setParameterValue(paramId, nv); };
        auto resetDefault = [&] { editParameter(paramId, true); values[paramId] = mqDef(paramId); setParameterValue(paramId, mqDef(paramId)); editParameter(paramId, false); t = duskdaf::knobDetentValueToPos(T, V, n, values[paramId]); };
        if (!editing)
        {
            if (ImGui::IsItemActivated())
            {
                if (modKey) { resetDefault(); stepModReset_ = true; }
                else { editParameter(paramId, true); stepDragT = t; stepModReset_ = false; }
            }
            if (act && !stepModReset_)
            {
                const float sp = ImGui::GetIO().KeyShift ? 0.0008f : 0.005f;
                stepDragT = c01(stepDragT - ImGui::GetIO().MouseDelta.y * sp);
                t = stepDragT; setFromT(t);
            }
            if (ImGui::IsItemDeactivated()) { if (!stepModReset_) editParameter(paramId, false); stepModReset_ = false; }
            if (!modKey && (hov || act) && ImGui::IsMouseDoubleClicked(0))
            { panel.openValueEdit(id, values[paramId]); editParameter(paramId, false); }
            if (hov && !act)   // independent wheel branch (never skipped)
            {
                const float wh = ImGui::GetIO().MouseWheel;
                if (wh != 0.f) { t = c01(t + wh * 0.02f); editParameter(paramId, true); setFromT(t); editParameter(paramId, false); }
            }
        }

        {
            duskdaf::KnobRingStyle ring;
            ring.dotMarks = true;
            ring.markOuter = 9.0f;
            ring.labelOffset = 20.0f;
            for (int i = 0; i < n; ++i)
                duskdaf::drawKnobRingMark(panel, dl, cx, cy, R, T[i], labels[i], ring);
        }

        drawMetalKnobBody(dl, c, RR, t, capCol, IM_COL32(245, 245, 245, 255));
        panel.text(dl, cx, cy + R + 16.f, 12.f, IM_COL32(210, 212, 216, 255), unit, 0, true);

        float typed;
        if (panel.valueEdit(id, cx, cy, R, typed))
        {
            float lo = V[0], hi = V[0];
            for (int i = 1; i < n; ++i) { lo = std::min(lo, V[i]); hi = std::max(hi, V[i]); }
            typed = typed < lo ? lo : (typed > hi ? hi : typed);
            editParameter(paramId, true); values[paramId] = typed; setParameterValue(paramId, typed); editParameter(paramId, false);
        }
        else if ((hov || act) && !editing)
        {
            char buf[24]; std::snprintf(buf, sizeof(buf), fmt, values[paramId]);
            panel.valueBubble(cx, cy, R, buf);
        }
    }

    void bandwidthIcons(ImDrawList* dl, float cx, float iy)
    {
        const float s = sc();
        const ImU32 col = IM_COL32(150, 152, 156, 255);
        ImVec2 nar[5] = { panel.P(cx - 24.f, iy + 5.f), panel.P(cx - 20.f, iy + 5.f), panel.P(cx - 16.f, iy - 6.f), panel.P(cx - 12.f, iy + 5.f), panel.P(cx - 8.f, iy + 5.f) };
        dl->AddPolyline(nar, 5, col, 0, 1.4f * s);
        ImVec2 wid[6] = { panel.P(cx + 8.f, iy + 5.f), panel.P(cx + 12.f, iy + 5.f), panel.P(cx + 15.f, iy - 4.f), panel.P(cx + 19.f, iy - 4.f), panel.P(cx + 22.f, iy + 5.f), panel.P(cx + 26.f, iy + 5.f) };
        dl->AddPolyline(wid, 6, col, 0, 1.4f * s);
    }

    void metalButton(ImDrawList* dl, const char* id, float x0, float y0, float x1, float y1,
                     uint32_t paramId, const char* onLabel, const char* offLabel)
    {
        const bool on = values[paramId] > 0.5f;
        const float s = sc();
        const ImVec2 b0 = panel.P(x0, y0), b1 = panel.P(x1, y1);
        ImGui::SetCursorScreenPos(b0);
        ImGui::InvisibleButton(id, ImVec2(b1.x - b0.x, b1.y - b0.y));
        if (ImGui::IsItemClicked()) toggleParam(paramId);
        dl->AddRectFilled(b0, b1, IM_COL32(18, 18, 20, 255), 5.f * s);
        const ImVec2 f0(b0.x + 1.6f * s, b0.y + 1.6f * s), f1(b1.x - 1.6f * s, b1.y - 1.6f * s);
        const ImU32 top = on ? IM_COL32(120, 122, 126, 255) : IM_COL32(182, 184, 188, 255);
        const ImU32 bot = on ? IM_COL32(150, 152, 156, 255) : IM_COL32(138, 140, 144, 255);
        dl->AddRectFilledMultiColor(f0, f1, top, top, bot, bot);
        dl->AddLine(ImVec2(f0.x, f0.y), ImVec2(f1.x, f0.y), IM_COL32(255, 255, 255, on ? 40 : 150), 1.2f * s);
        dl->AddLine(ImVec2(f0.x, f1.y), ImVec2(f1.x, f1.y), IM_COL32(0, 0, 0, on ? 120 : 60), 1.2f * s);
        panel.text(dl, 0.5f * (x0 + x1), y0 + 0.30f * (y1 - y0), 11.f, IM_COL32(34, 34, 38, 255), on ? onLabel : offLabel, 0, true);
    }

    //========================================================================
    // edge meters (INPUT left, OUTPUT right) — real in/out peak levels read off
    // the live DSP instance through the same-process bridge (MultiQAccess.hpp).
    //========================================================================
    void drawMeters(ImDrawList* dl)
    {
        float inL = 0, inR = 0, outL = 0, outR = 0;
       #if DAF_PLUGIN_WANT_DIRECT_ACCESS
        if (multiQGetInputPeakL != nullptr) // weak: null in the split LV2 UI
            if (void* inst = getPluginInstancePointer())
            {
                inL  = multiQGetInputPeakL(inst);  inR  = multiQGetInputPeakR(inst);
                outL = multiQGetOutputPeakL(inst); outR = multiQGetOutputPeakR(inst);
            }
       #endif
        panel.text(dl, 0.5f * (INX0 + INX1), cY(MET_LBL_Y), 10.f, IM_COL32(160, 162, 166, 255), "IN", 0, true);
        panel.text(dl, 0.5f * (OUTX0 + OUTX1), cY(MET_LBL_Y), 10.f, IM_COL32(160, 162, 166, 255), "OUT", 0, true);
        meterPair(dl, INX0, INX1, inL, inR, 4);
        meterPair(dl, OUTX0, OUTX1, outL, outR, 6);

        meterPkIn_  = std::max(meterPkIn_,  std::max(inL, inR));
        meterPkOut_ = std::max(meterPkOut_, std::max(outL, outR));
        meterTimer_ += ImGui::GetIO().DeltaTime;
        if (meterTimer_ >= 0.15f)
        {
            meterTimer_ = 0.f;
            meterDbIn_  = 20.0f * std::log10(meterPkIn_  > 1e-5f ? meterPkIn_  : 1e-5f);
            meterDbOut_ = 20.0f * std::log10(meterPkOut_ > 1e-5f ? meterPkOut_ : 1e-5f);
            meterPkIn_ = meterPkOut_ = 0.f;
        }
        char b[16];
        std::snprintf(b, sizeof(b), "%.1f", meterDbIn_);
        panel.text(dl, 0.5f * (INX0 + INX1), cY(MET_Y1) + 5, 11.f, IM_COL32(160, 162, 166, 255), b, 0);
        std::snprintf(b, sizeof(b), "%.1f", meterDbOut_);
        panel.text(dl, 0.5f * (OUTX0 + OUTX1), cY(MET_Y1) + 5, 11.f, IM_COL32(160, 162, 166, 255), b, 0);
    }

    void meterPair(ImDrawList* dl, float x0, float x1, float l, float r, int slotBase)
    {
        const float y0 = cY(MET_Y0), y1 = cY(MET_Y1);
        dl->AddRectFilled(panel.P(x0 - 2, y0 - 2), panel.P(x1 + 2, y1 + 2), IM_COL32(60, 60, 63, 255), 2.0f * sc());
        dl->AddRectFilled(panel.P(x0, y0), panel.P(x1, y1), IM_COL32(10, 11, 13, 255));
        const float mid = 0.5f * (x0 + x1);
        ledMeterBar(dl, x0 + 1, mid - 0.5f, y0, y1, l, slotBase);       // British: slots 4-7
        ledMeterBar(dl, mid + 0.5f, x1 - 1, y0, y1, r, slotBase + 1);
    }

    duskdaf::DuskPanel panel;
    duskdaf::DuskImGuiTextInputFocus textInputFocus;
    duskdaf::RealFFT fft;
    std::vector<float> specDb;
    duskdaf::CrispFontSet fontSet;
    ImFont* labelFont = nullptr;
    float meterPkIn_ = 0.f, meterPkOut_ = 0.f;
    float meterDbIn_ = -60.f, meterDbOut_ = -60.f;
    float meterTimer_ = 0.f;
    float values[kParamCount] = {};
    int currentPreset = -1;
    bool britishGraphVisible_ = true;
    bool tubeGraphVisible_ = true;
    float lastDesignHeight_ = kDesignH;
    float windowHeightScale_ = 1.f;
    uint observedWindowHeight_ = 0;
    bool showCredits = false;
    bool creditsArmed = false;
    bool creditsActionPressOwned = false;
    float creditsScroll = 0.f;
    bool showFft = true;
    int  graphRangeIdx = 2;
    int  digRangeIdx = 1;      // Digital plot range idx into {±12,±24,±30,±60,Warped}; default ±24
    int  dragBand_ = -1;       // Digital: band whose handle is being dragged
    int  selectedBand_ = 4;    // Digital: selected band for the detail panel (default Mid)
    bool abIsA_ = true;        // A/B compare: which bank is live (shared Digital+British)
    bool abInit_ = false;      // banks seeded from current state on first A/B use
    float abBankA_[kParamCount] = {};   // snapshot A (all automatable params)
    float abBankB_[kParamCount] = {};   // snapshot B
    bool tubeAnalyzer_ = true; // Tube view: FFT analyzer overlay on/off (UI-local)
    int  digPreset_ = -1;      // Digital: selected factory preset index (-1 = Init/none)
    int  tubePreset_ = -1;     // Tube: selected factory preset index (-1 = Init/none)
    bool uiPresetsSynced_ = false; // one-shot: restore dropdown selection from plugin state on open
    bool gripCursorSet = false;    // NWSE cursor currently pushed to the window

    // Digital analyzer state (own FFT + buffers, kept separate from British `fft`/
    // `specDb` so the two skins never fight over the FFT size). digFrozen_ + snapshot
    // are UI-local (JUCE freezes on the 'F' key; here it's a FREEZE toggle button).
    duskdaf::RealFFT   digFft_;
    int                digFftSize_ = 4096;   // current analyzer FFT size (2048/4096; High capped at 4096 = ring size)
    std::vector<float> digSpecDb_, digPeakDb_, digFrozenDb_;
    bool               digFrozen_ = false;   // UI-local spectrum freeze
    float              digLimGrDb_ = 0.f;     // smoothed limiter gain-reduction readout (dB)

    // Digital graph-interaction drag latch (JUCE EQGraphicDisplay drag model): the
    // modifier-selected mode + drag-start values are captured at mouse-down so
    // releasing a modifier mid-drag never switches modes.
    enum class DigDrag { None, FreqGain, GainOnly, FreqOnly, QOnly };
    DigDrag digDragMode_ = DigDrag::None;
    float   digDragStartFreq_ = 0.f, digDragStartGain_ = 0.f, digDragStartQ_ = 0.71f;
    ImVec2  digDragStartMouse_ { 0.f, 0.f };   // design coords at mouse-down
    int     digCtxBand_ = -1;  // band whose right-click context menu is open (-1 = empty)
    float smoothedDynGain_[8] = {}; // Digital: smoothed live per-band dyn-EQ gain (dB)
    // LED-segment meter hold state: peak-hold dB + clip-hold timer per channel.
    // Slots 0-3 = Digital in L/R + out L/R; 4-7 = British in L/R + out L/R.
    float ledPk_[8]   = { -60.f, -60.f, -60.f, -60.f, -60.f, -60.f, -60.f, -60.f };
    float ledClip_[8] = {};
    // Digital meter numeric readout (0.15 s peak-hold, like British drawMeters).
    float digMtRdIn_ = 0.f, digMtRdOut_ = 0.f, digMtRdTimer_ = 0.f;
    float digMtDbIn_ = -60.f, digMtDbOut_ = -60.f;
    float ctlDstTop_ = 220.0f, ctlScaleY_ = 1.0f;
    float stepDragT = 0.0f;
    bool  stepModReset_ = false;

    DAF_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(MultiQUI)
};

UI* createUI() { return new MultiQUI(); }

END_NAMESPACE_DAF
