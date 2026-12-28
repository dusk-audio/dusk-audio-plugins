// Copyright (C) 2026 Dusk Audio - GNU GPL v3.0 or later (see repository LICENSE).
// Third-party components in the built plugins (DAF - ISC; Dear ImGui - MIT; and
// others) are attributed in plugins/shared-daf/THIRD_PARTY_LICENSES.md.
//
// DeEsserUI.cpp - Dear ImGui UI for De-Esser.
//
// Layout (1040 x 640 design space, uniformly scaled):
//   header row     the fleet-standard nameplate / preset / brand band
//   graph card     log-frequency graph: the input analyser, the ESS and HI bands
//                  with a handle on each band edge (drag to set the frequency),
//                  the full cut and the cut right now
//   ESS BAND card  FREQUENCY, THRESHOLD, DEPTH, LISTEN
//   HI BAND card   IN, FREQUENCY, DEPTH, LISTEN
//   DETECTOR card  the body and sibilance band levels against THRESHOLD (drag
//                  the marker), ATTACK and the DETECT light
//   METERS card    input, gain reduction (ESS and HI bands), output
//
// Every control is a host parameter. The editor keeps them in host units
// (values[]); the knobs turn in a 0..1 travel, log-tapered for the frequencies
// and ATTACK, converted at the ParamHost boundary.

#include "DafUI.hpp"
#include "DeEsserAccess.hpp"
#include "DeEsserDSP.hpp"
#include "DeEsserParams.hpp"
#include "DeEsserPreset.hpp"
#include "DeEsserVersion.hpp"
#include "DuskImGuiFont.hpp"
#include "DuskImGuiTextInput.hpp"
#include "DuskImGuiWidgets.hpp"
#include "DuskKnobRing.hpp"
#include "DuskLedMeter.hpp"
#include "DuskLogFreqAxis.hpp"
#include "DuskSupportersOverlay.hpp"
#include "DuskUserPresetStore.hpp"
#include "util/CrashLog.hpp"
#include "DeEsserFontRegular.inc"
#include "DeEsserFontSemiBold.inc"

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <locale>
#include <string>
#include <vector>

START_NAMESPACE_DAF

namespace
{
    using duskaudio::DeEsserDSP;
    namespace de = duskaudio::deesser;

    constexpr float kDesignW = 1040.0f;
    constexpr float kDesignH = 640.0f;
    constexpr float kPi = duskdaf::DuskPanel::kPi;

    // Palette: the graphite chassis of the other Dusk DAF effects, amber for
    // what the plugin does (the sibilance band, the cut, an active listen),
    // warm silver for what comes in, white for the HI band.
    constexpr ImU32 kColHeader     = IM_COL32(14, 14, 15, 255);
    constexpr ImU32 kColCard       = IM_COL32(27, 27, 29, 255);
    constexpr ImU32 kColCardEdge   = IM_COL32(58, 57, 55, 255);
    constexpr ImU32 kColInset      = IM_COL32(14, 14, 15, 255);
    constexpr ImU32 kColGrid       = IM_COL32(40, 40, 42, 255);
    constexpr ImU32 kColGridMinor  = IM_COL32(26, 26, 28, 255);
    constexpr ImU32 kColWhite      = IM_COL32(241, 238, 226, 255);
    constexpr ImU32 kColWhiteDim   = IM_COL32(194, 190, 180, 255);
    constexpr ImU32 kColLabel      = IM_COL32(164, 160, 151, 255);
    constexpr ImU32 kColSilver     = IM_COL32(208, 202, 190, 215);
    constexpr ImU32 kColSilverDim  = IM_COL32(164, 160, 151, 255);
    constexpr ImU32 kColSilverFill = IM_COL32(190, 184, 170, 30);
    constexpr ImU32 kColAmber      = IM_COL32(255, 158, 48, 255);
    constexpr ImU32 kColAmberDim   = IM_COL32(255, 158, 48, 130);
    constexpr ImU32 kColAmberFill  = IM_COL32(255, 150, 40, 56);
    constexpr ImU32 kColAmberBand  = IM_COL32(255, 150, 40, 20);
    constexpr ImU32 kColAmberDeep  = IM_COL32(70, 44, 16, 255);
    constexpr ImU32 kColHiBand     = IM_COL32(241, 238, 226, 12);
    constexpr ImU32 kColInk        = IM_COL32(24, 18, 10, 255);
    constexpr ImU32 kColBtn        = IM_COL32(40, 40, 42, 255);
    constexpr ImU32 kColBtnHot     = IM_COL32(56, 55, 53, 255);
    constexpr ImU32 kColBtnEdge    = IM_COL32(84, 82, 78, 255);
    constexpr ImU32 kColTrack      = IM_COL32(50, 49, 47, 255);

    // Graph plot. The side gutters carry the dB labels.
    constexpr float GX0 = 28.0f, GX1 = 1012.0f, GY0 = 64.0f, GY1 = 352.0f;
    constexpr float FX0 = GX0 + 36.0f, FX1 = GX1 - 36.0f;
    constexpr float kCurveY0 = GY0 + 34.0f;      // 0 dB of the cut axis
    constexpr float kCurveY1 = GY1 - 28.0f;      // kCurveMinDb
    constexpr float kCurveMinDb = -15.0f;
    constexpr float kRtaMinDb = -80.0f;
    constexpr int   kCurvePoints = 480;
    constexpr int   kFftSize = 4096;
    constexpr float kPillW = 78.0f, kPillY0 = GY0 + 6.0f, kPillY1 = GY0 + 26.0f;
    constexpr float kHandleHitPx = 9.0f;
    // The axis titles share the pills' row, one at each end.
    constexpr const char* kCutTitle = "CUT dB";
    constexpr const char* kInputTitle = "INPUT dBFS";
    constexpr float kAxisTitleSize = 12.0f, kAxisTitleInset = 10.0f;
    constexpr float kPillGap = 6.0f, kTitleClear = 10.0f;   // pill to pill, pill to title

    // Lower row of cards.
    constexpr float kRowY0 = 372.0f, kRowY1 = 628.0f;
    constexpr float kKnobY = 482.0f;
    constexpr float kListenY0 = 572.0f, kListenY1 = 598.0f;
    constexpr float kBarY0 = 424.0f, kBarY1 = 584.0f;   // detector bars and meters
    constexpr float kBarMinDb = de::kThresholdMinDb;    // the detector scale is THRESHOLD's range
    constexpr float kMeterFloorDb = -100.0f;
    constexpr float kKnobRingGap = 5.5f;

    // The knob ring's angles: DuskPanel::knobAngle measures from 12 o'clock,
    // ImDrawList::PathArcTo from +x.
    float arcAngle(float t) { return duskdaf::DuskPanel::knobAngle(t) - 0.5f * kPi; }

    // Knob travel (0..1) and host value. Frequencies and ATTACK turn on a log
    // scale, the dB controls linearly.
    bool isLogParam(uint32_t i) { return i == kParamEssFreq || i == kParamHiFreq || i == kParamAttack; }

    float knobFromHost(uint32_t i, float v)
    {
        if (i >= (uint32_t)kParamCount) return 0.0f;
        const DeParam& d = kDeParams[i];
        v = std::clamp(v, d.min, d.max);
        const float t = isLogParam(i) ? std::log(v / d.min) / std::log(d.max / d.min)
                                      : (v - d.min) / (d.max - d.min);
        return std::clamp(t, 0.0f, 1.0f);
    }

    float hostFromKnob(uint32_t i, float t)
    {
        if (i >= (uint32_t)kParamCount) return 0.0f;
        const DeParam& d = kDeParams[i];
        t = std::clamp(t, 0.0f, 1.0f);
        const float v = isLogParam(i) ? d.min * std::pow(d.max / d.min, t) : d.min + t * (d.max - d.min);
        return std::clamp(v, d.min, d.max);
    }

    float knobToDisplay(float t, uint32_t i, void*) { return hostFromKnob(i, t); }
    float displayToKnob(float v, uint32_t i, void*) { return knobFromHost(i, v); }

    void formatHz(float hz, char* buf, size_t n, bool compact)
    {
        if (hz < 1000.0f)
            std::snprintf(buf, n, compact ? "%.0f" : "%.0f Hz", (double)hz);
        else if (hz < 10000.0f)
            std::snprintf(buf, n, compact ? "%.2fk" : "%.2f kHz", (double)hz * 1.0e-3);
        else
            std::snprintf(buf, n, compact ? "%.1fk" : "%.1f kHz", (double)hz * 1.0e-3);
    }

    void formatValue(uint32_t i, float v, char* buf, size_t n)
    {
        switch (i)
        {
        case kParamEssFreq:
        case kParamHiFreq:  formatHz(v, buf, n, false); break;
        case kParamAttack:  std::snprintf(buf, n, v < 10.0f ? "%.2f ms" : "%.1f ms", (double)v); break;
        default:            std::snprintf(buf, n, "%.1f dB", (double)v); break;
        }
    }

    // A value that falls back toward a floor at a fixed rate and jumps up at once.
    float fallToward(float current, float target, float dt, float dbPerSecond = 40.0f)
    {
        return target >= current ? target : std::max(target, current - dbPerSecond * dt);
    }
}

class DeEsserUI : public UI, public duskdaf::ParamHost
{
public:
    //--- duskdaf::ParamHost --------------------------------------------------------
    // DuskPanel::knob reports knob travel (0..1). Every other write in this
    // editor goes through sendParam() in host units.
    void beginEdit(uint32_t idx) override
    {
        openKnobEdit = (int)idx;
        editParameter(idx, true);
    }
    void endEdit(uint32_t idx) override
    {
        if (openKnobEdit == (int)idx)
            openKnobEdit = -1;
        editParameter(idx, false);
    }
    void setParam(uint32_t idx, float travel) override
    {
        if (idx >= kParamCount || !std::isfinite(travel))
            return;
        sendParam(idx, hostFromKnob(idx, travel));
    }

    DeEsserUI()
        : UI(DAF_UI_DEFAULT_WIDTH, DAF_UI_DEFAULT_HEIGHT)
    {
        supportersOverlay.setActionLink("Open crash log folder",
                                        [] { DuskCrashLog::openLogFolder(); });
        for (uint32_t i = 0; i < kParamCount; ++i)
            values[i] = kDeParams[i].def;
        setGeometryConstraints((uint32_t)kDesignW, (uint32_t)kDesignH, true);

        static constexpr float kLabelSizes[] =
            { 11.0f, 12.0f, 14.0f, 16.0f, 18.0f, 20.0f, 24.0f, 28.0f, 32.0f, 48.0f };
        static constexpr float kRegularSizes[] =
            { 11.0f, 12.0f, 14.0f, 16.0f, 18.0f, 20.0f, 24.0f, 28.0f, 32.0f, 48.0f };

        GLint maxTextureSize = 0;
        glGetIntegerv(GL_MAX_TEXTURE_SIZE, &maxTextureSize);
        if (const char* const forced = std::getenv("DUSK_GL_MAX_TEXTURE"))
        {
            const int v = std::atoi(forced);
            if (v > 0) maxTextureSize = (GLint)v;
        }

        const duskdaf::EmbeddedFontRequest fontRequests[2] = {
            { kDeFontSemiBold, kDeFontSemiBold_len, kLabelSizes,
              (int)(sizeof(kLabelSizes) / sizeof(kLabelSizes[0])) },
            { kDeFontRegular, kDeFontRegular_len, kRegularSizes,
              (int)(sizeof(kRegularSizes) / sizeof(kRegularSizes[0])) },
        };
        duskdaf::CrispFontSet fontSets[2];
        duskdaf::loadEmbeddedCrispFontSets(fontRequests, 2, fontSets, 1.0f, (int)maxTextureSize);
        labelFonts   = fontSets[0];
        regularFonts = fontSets[1];
        labelFont = labelFonts.pick(12.5f * getScaleFactor());
        panel.setFontSet(labelFonts);

        fft.prepare(kFftSize);
        fftIn.assign((size_t)kFftSize, 0.0f);
        binDb.assign((size_t)kFftSize / 2 + 1, 0.0f);
        rta.assign((size_t)(FX1 - FX0) + 1, kRtaMinDb);
        fullCurve.assign((size_t)kCurvePoints, 0.0f);
        liveCurve.assign((size_t)kCurvePoints, 0.0f);
        scanUserPresets();
    }

    // An editor closed while a knob, a handle or the THRESHOLD marker is held
    // never sees the button come up: close the host gesture here, or the host
    // leaves the parameter in touch / write.
    ~DeEsserUI() override
    {
        if (openGesture >= 0)
            editParameter((uint32_t)openGesture, false);
        if (openKnobEdit >= 0)
            editParameter((uint32_t)openKnobEdit, false);
    }

protected:
    //--- host -> UI ----------------------------------------------------------------
    void parameterChanged(uint32_t index, float value) override
    {
        if (index >= kParamCount || deIsOutputParam(index) || !std::isfinite(value))
            return;
        values[index] = deNormalizeParamValue(index, value);
        if (deIsPresetParam(index))
            syncPresetSelection();
    }

    void programLoaded(uint32_t index) override
    {
        if (index >= (uint32_t)kDeNumFactoryPresets)
            return;
        // The plugin applied the defaults itself; the host does not deliver
        // parameterChanged for a program change.
        for (uint32_t i = 0; i < kParamCount; ++i)
            if (deIsPresetParam(i))
                values[i] = kDeParams[i].def;
        currentPreset = (int)index;
        currentUserName.clear();
        currentUserPath.clear();
    }

    //--- frame ---------------------------------------------------------------------
    void onImGuiDisplay() override
    {
        const float winW = (float)getWidth();
        const float winH = (float)getHeight();
        s   = std::min(winW / kDesignW, winH / kDesignH);
        org = ImVec2(0.5f * (winW - kDesignW * s), 0.5f * (winH - kDesignH * s));
        panel.begin(s, org, labelFont, this);

        pullEngineState();

        // ImGui owns the text in tooltips, menus and inline editors. Give those
        // the same readable, scaled body face as the drawn panel labels.
        ImFont* bodyFont = regularFonts.pick(14.0f * s);
        if (bodyFont != nullptr) ImGui::PushFont(bodyFont);
        ImGui::PushStyleColor(ImGuiCol_Text, kColWhite);
        ImGui::PushStyleColor(ImGuiCol_PopupBg, kColInset);
        ImGui::PushStyleColor(ImGuiCol_Border, kColCardEdge);
        ImGui::PushStyleColor(ImGuiCol_Header, kColAmberDeep);
        ImGui::PushStyleColor(ImGuiCol_HeaderHovered, IM_COL32(118, 74, 26, 255));
        ImGui::PushStyleColor(ImGuiCol_HeaderActive, IM_COL32(100, 62, 22, 255));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
        ImGui::SetNextWindowPos(ImVec2(0, 0));
        ImGui::SetNextWindowSize(ImVec2(winW, winH));
        ImGui::Begin("DeEsser", nullptr,
                     ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                     ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoCollapse |
                     ImGuiWindowFlags_NoScrollbar |
                     ImGuiWindowFlags_NoScrollWithMouse |
                     ImGuiWindowFlags_NoBackground);
        ImGui::PopStyleVar(2);
        // Zero padding belongs only to the absolute-positioned root panel;
        // popovers need room around their text and controls.
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(10.0f * s, 8.0f * s));
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(6.0f * s, 4.0f * s));
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(8.0f * s, 6.0f * s));

        ImDrawList* dl = ImGui::GetWindowDrawList();
        dl->AddRectFilled(ImVec2(0, 0), ImVec2(winW, winH), IM_COL32(8, 8, 8, 255));
        drawChassis(dl);

        const bool modalOpen = showSupporters;
        if (modalOpen)
            ImGui::BeginDisabled();
        drawHeader(dl);
        drawGraphCard(dl);
        drawEssCard(dl);
        drawHiCard(dl);
        drawDetectorCard(dl);
        drawMetersCard(dl);
        if (values[kParamBypass] >= 0.5f)
        {
            dl->AddRectFilled(P(0, 50), P(kDesignW, kDesignH), IM_COL32(0, 0, 0, 120));
            duskdaf::spacedText(panel, dl, 0.5f * kDesignW, 196.0f, 22.0f,
                                IM_COL32(230, 226, 214, 210), "BYPASSED", 0, 0.2f);
        }
        if (modalOpen)
            ImGui::EndDisabled();
        // Every frame, open or not: after a click closes it, it still blocks the face for a double-click time.
        duskdaf::drawSupportersOverlay(panel, dl, kDesignW, kDesignH, showSupporters,
                                       "De-Esser", DE_VERSION_STRING, &supportersOverlay);

        const duskdaf::ResizeGripState grip = panel.resizeGrip(dl, winW, winH, kDesignW, kDesignH);

        ImGui::PopStyleVar(3);
        ImGui::End();
        ImGui::PopStyleColor(6);
        if (bodyFont != nullptr) ImGui::PopFont();
        textInputFocus.update(*this);

        if (grip.hot != gripCursorSet)
        {
            gripCursorSet = grip.hot;
            setCursor(gripCursorSet ? DGL_NAMESPACE::kMouseCursorUpLeftDownRight
                                    : DGL_NAMESPACE::kMouseCursorArrow);
        }
        if (grip.resized)
            setSize(grip.width, grip.height);
    }

private:
    //--- engine access -------------------------------------------------------------
    const DeEsserDSP* dsp() const
    {
       #if DAF_PLUGIN_WANT_DIRECT_ACCESS
        if (deEsserGetDSP != nullptr)
            if (void* const inst = getPluginInstancePointer())
                return deEsserGetDSP(inst);
       #endif
        return nullptr;
    }

    double hostRate() const
    {
        const double sr = getSampleRate();
        return sr > 1.0 ? sr : 48000.0;
    }

    // Once per frame: meters, detector levels, the gate and the analyser. A
    // host that has stopped calling the plugin leaves the engine's held values
    // frozen, so the readings fall back to rest once the input tap stands still.
    void pullEngineState()
    {
        const float dt = std::clamp(ImGui::GetIO().DeltaTime, 0.0f, 0.1f);
        const DeEsserDSP* const d = dsp();
        bool running = false;
        if (d != nullptr)
        {
            const uint32_t count = d->inputTap().writeCount();
            if (count != tapCountSeen)
            {
                tapCountSeen = count;
                tapStillSeconds = 0.0f;
            }
            else
                tapStillSeconds += dt;
            running = tapStillSeconds < 0.25f;
        }

        if (!running)
        {
            inMeter.update(kMeterFloorDb, kMeterFloorDb, dt, meterStyle);
            outMeter.update(kMeterFloorDb, kMeterFloorDb, dt, meterStyle);
            essLevelDb = fallToward(essLevelDb, kMeterFloorDb, dt);
            bodyLevelDb = fallToward(bodyLevelDb, kMeterFloorDb, dt);
            gateShown = std::max(0.0f, gateShown - 4.0f * dt);
            detecting = false;
            for (float& v : rta) v = std::max(kRtaMinDb, v - 40.0f * dt);
            return;
        }

        inMeter.update(d->inputPeakDb(0), d->inputPeakDb(1), dt, meterStyle);
        outMeter.update(d->outputPeakDb(0), d->outputPeakDb(1), dt, meterStyle);
        essLevelDb = fallToward(essLevelDb, d->essLevelDb(), dt);
        bodyLevelDb = fallToward(bodyLevelDb, d->bodyLevelDb(), dt);
        gateShown = d->gateAmount();
        detecting = d->triggered();
        updateRta(*d, dt);
    }

    // Input spectrum -> one dB value per pixel column, then the analyser
    // ballistics (fast up, 40 dB/s down).
    void updateRta(const DeEsserDSP& d, float dt)
    {
        d.inputTap().snapshot(fftIn.data(), kFftSize);
        fft.magnitude(fftIn.data(), binDb.data());
        const int half = kFftSize / 2;
        // x2 undoes the Hann window's coherent gain: a sine reads its peak level.
        for (float& m : binDb)
            m = 20.0f * std::log10(std::max(2.0f * m, 1.0e-9f));

        const int cols = (int)rta.size();
        const float colSpan = 1.0f / (float)(cols - 1);
        const float binHz = (float)(hostRate() / kFftSize);
        const float fall = 40.0f * dt;
        for (int c = 0; c < cols; ++c)
        {
            // The bins inside the column: half a pixel either side of its centre.
            const float fLo = axis.fromNorm(((float)c - 0.5f) * colSpan);
            const float fHi = axis.fromNorm(((float)c + 0.5f) * colSpan);
            const int k0 = std::max(1, (int)std::ceil(fLo / binHz));
            const int k1 = std::min(half, (int)std::floor(fHi / binHz));
            float target = kRtaMinDb;
            if (k0 <= k1)
            {
                // The loudest bin, so a narrow peak keeps its level.
                target = binDb[(size_t)k0];
                for (int k = k0 + 1; k <= k1; ++k)
                    target = std::max(target, binDb[(size_t)k]);
            }
            else if (k0 <= half)
            {
                // No bin in the column (the low end, where a bin spans several
                // pixels): a straight line between the bins either side, on
                // the log axis the graph draws.
                const float pos = std::max(axis.fromNorm((float)c * colSpan) / binHz, 1.0f);
                const int a = std::clamp((int)pos, 1, half - 1);
                const float t = std::clamp(std::log(pos / (float)a) / std::log((float)(a + 1) / (float)a),
                                           0.0f, 1.0f);
                target = binDb[(size_t)a] + t * (binDb[(size_t)a + 1] - binDb[(size_t)a]);
            }
            // (A column above Nyquist, at a host rate under 40 kHz, stays at the floor.)
            target = std::max(kRtaMinDb, target);
            float& v = rta[(size_t)c];
            if (target > v) v += 0.6f * (target - v);
            else            v = std::max(target, v - fall);
        }
    }

    //--- helpers -------------------------------------------------------------------
    ImVec2 P(float x, float y) const { return ImVec2(org.x + x * s, org.y + y * s); }
    ImVec2 mouseDesign() const
    {
        const ImVec2 m = ImGui::GetIO().MousePos;
        return ImVec2((m.x - org.x) / s, (m.y - org.y) / s);
    }

    // Pointer motion this frame in design px. The activation frame measures
    // from the press, which can share a frame with motion before it.
    ImVec2 dragDelta() const
    {
        const ImGuiIO& io = ImGui::GetIO();
        const ImVec2 d = ImGui::IsItemActivated()
            ? ImVec2(io.MousePos.x - io.MouseClickedPos[0].x, io.MousePos.y - io.MouseClickedPos[0].y)
            : io.MouseDelta;
        return ImVec2(d.x / s, d.y / s);
    }

    static void tooltip(const char* txt)
    {
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip))
            ImGui::SetTooltip("%s", txt);
    }

    void text(ImDrawList* dl, float x, float y, float size, ImU32 col,
              const char* txt, int align, bool bold = false) const
    {
        panel.text(dl, x, y, size, col, txt, align, bold);
    }

    void spaced(ImDrawList* dl, float x, float y, float size, ImU32 col,
                const char* txt, int align, float tracking = 0.14f) const
    {
        duskdaf::spacedText(panel, dl, x, y, size, col, txt, align, tracking);
    }

    void regularText(ImDrawList* dl, float x, float y, float size, ImU32 col,
                     const char* txt, int align = -1) const
    {
        const float px = size * s;
        ImFont* font = regularFonts.pick(px);
        if (font == nullptr) { text(dl, x, y, size, col, txt, align); return; }
        const ImVec2 ts = font->CalcTextSizeA(px, FLT_MAX, 0.0f, txt);
        ImVec2 pos = P(x, y);
        if (align == 0) pos.x -= 0.5f * ts.x;
        if (align == 1) pos.x -= ts.x;
        pos.x = std::floor(pos.x + 0.5f);
        pos.y = std::floor(pos.y + 0.5f);
        dl->AddText(font, px, pos, col, txt);
    }

    static ImU32 fade(ImU32 c, float amount) { return duskdaf::scaleAlpha(c, amount); }

    // Fills between a trace (screen space, x ascending) and a horizontal line
    // as one strip of quads sharing their edges. A concave-polygon fill of the
    // same shape degenerates wherever the trace lies on the line, and quads
    // need no triangulation.
    static void fillToLine(ImDrawList* dl, const ImVec2* pts, int n, float lineY, ImU32 col)
    {
        if (n < 2) return;
        dl->PrimReserve((n - 1) * 6, n * 2);
        const ImVec2 uv = dl->_Data->TexUvWhitePixel;
        const unsigned base = dl->_VtxCurrentIdx;   // after PrimReserve, which may start a new vertex block
        for (int i = 0; i < n; ++i)
        {
            dl->PrimWriteVtx(ImVec2(pts[i].x, lineY), uv, col);
            dl->PrimWriteVtx(pts[i], uv, col);
        }
        for (int i = 0; i + 1 < n; ++i)
        {
            const unsigned a = base + 2u * (unsigned)i;
            dl->PrimWriteIdx((ImDrawIdx)a);
            dl->PrimWriteIdx((ImDrawIdx)(a + 1));
            dl->PrimWriteIdx((ImDrawIdx)(a + 3));
            dl->PrimWriteIdx((ImDrawIdx)a);
            dl->PrimWriteIdx((ImDrawIdx)(a + 3));
            dl->PrimWriteIdx((ImDrawIdx)(a + 2));
        }
    }

    void card(ImDrawList* dl, float x0, float y0, float x1, float y1) const
    {
        dl->AddRectFilled(P(x0, y0), P(x1, y1), kColCard, 6.0f * s);
        dl->AddRect(P(x0, y0), P(x1, y1), kColCardEdge, 6.0f * s, 0, 1.0f * s);
    }

    void sectionTitle(ImDrawList* dl, float x, float y, const char* title) const
    {
        spaced(dl, x, y, 13.0f, kColWhiteDim, title, -1, 0.12f);
    }

    // Rectangular button. `lit` paints it in litCol; returns clicked.
    bool button(ImDrawList* dl, const char* id, float x0, float y0, float x1, float y1,
                const char* label, bool lit, ImU32 litCol, const char* tip = nullptr,
                float textSize = 12.0f)
    {
        const ImVec2 b0 = P(x0, y0), b1 = P(x1, y1);
        ImGui::SetCursorScreenPos(b0);
        ImGui::InvisibleButton(id, ImVec2(b1.x - b0.x, b1.y - b0.y));
        const bool hov = ImGui::IsItemHovered();
        const bool held = ImGui::IsItemActive();
        const bool clicked = ImGui::IsItemClicked();
        if (tip != nullptr) tooltip(tip);

        const ImU32 bg = lit ? litCol : (hov || held ? kColBtnHot : kColBtn);
        dl->AddRectFilled(b0, b1, bg, 4.0f * s);
        dl->AddRect(b0, b1, lit ? fade(litCol, 0.7f) : kColBtnEdge, 4.0f * s, 0, 1.0f * s);
        const ImU32 ink = lit ? kColInk : (hov ? kColWhite : kColWhiteDim);
        spaced(dl, 0.5f * (x0 + x1), 0.5f * (y0 + y1 - textSize) - 0.5f, textSize, ink, label, 0, 0.10f);
        return clicked;
    }

    bool chevron(ImDrawList* dl, const char* id, float cx, float cy, float halfH, bool left)
    {
        const ImVec2 b0 = P(cx - 9.5f, cy - halfH);
        const ImVec2 b1 = P(cx + 9.5f, cy + halfH);
        ImGui::SetCursorScreenPos(b0);
        ImGui::InvisibleButton(id, ImVec2(b1.x - b0.x, b1.y - b0.y));
        const bool hov = ImGui::IsItemHovered();
        dl->AddRectFilled(b0, b1, hov ? kColBtnHot : kColBtn, 2.0f * s);
        dl->AddRect(b0, b1, kColBtnEdge, 2.0f * s, 0, 1.0f * s);
        const ImVec2 c = P(cx, cy);
        const float  d = 4.3f * s;
        const ImU32 ink = hov ? kColWhite : kColWhiteDim;
        if (left)
            dl->AddTriangleFilled(ImVec2(c.x + d * 0.5f, c.y - d), ImVec2(c.x + d * 0.5f, c.y + d),
                                  ImVec2(c.x - d * 0.7f, c.y), ink);
        else
            dl->AddTriangleFilled(ImVec2(c.x - d * 0.5f, c.y - d), ImVec2(c.x - d * 0.5f, c.y + d),
                                  ImVec2(c.x + d * 0.7f, c.y), ink);
        return ImGui::IsItemClicked();
    }

    bool textButton(ImDrawList* dl, const char* id, float x0, float y0, float x1, float y1,
                    const char* label)
    {
        const ImVec2 b0 = P(x0, y0), b1 = P(x1, y1);
        ImGui::SetCursorScreenPos(b0);
        ImGui::InvisibleButton(id, ImVec2(b1.x - b0.x, b1.y - b0.y));
        const bool hov = ImGui::IsItemHovered();
        dl->AddRectFilled(b0, b1, hov ? kColBtnHot : kColBtn, 2.0f * s);
        dl->AddRect(b0, b1, kColBtnEdge, 2.0f * s, 0, 1.0f * s);
        constexpr float kTxt = 13.0f;
        text(dl, 0.5f * (x0 + x1), 0.5f * (y0 + y1 - kTxt), kTxt,
             hov ? kColWhite : kColWhiteDim, label, 0, true);
        return ImGui::IsItemClicked();
    }

    void drawChassis(ImDrawList* dl) const
    {
        dl->AddRectFilledMultiColor(P(0, 0), P(kDesignW, kDesignH),
                                    IM_COL32(34, 34, 35, 255), IM_COL32(30, 30, 31, 255),
                                    IM_COL32(20, 20, 21, 255), IM_COL32(22, 22, 23, 255));
    }

    //--- header (fleet-standard row) ------------------------------------------------
    void drawHeader(ImDrawList* dl)
    {
        dl->AddRectFilled(P(0, 0), P(kDesignW, 48), kColHeader);
        dl->AddRectFilledMultiColor(P(0, 0), P(kDesignW, 4),
                                    IM_COL32(205, 203, 197, 255), IM_COL32(205, 203, 197, 255),
                                    IM_COL32(91, 91, 91, 255), IM_COL32(91, 91, 91, 255));
        dl->AddLine(P(0, 48), P(kDesignW, 48), IM_COL32(91, 90, 88, 255), 1.2f * s);
        dl->AddLine(P(0, 49), P(kDesignW, 49), IM_COL32(0, 0, 0, 160), 1.0f * s);

        constexpr float kHdrCy = 24.0f;
        constexpr float kPlateX0 = 28.0f, kPlateX1 = 318.0f;
        constexpr float kPlateY0 = 8.0f, kPlateY1 = 40.0f;
        dl->AddRectFilledMultiColor(P(kPlateX0, kPlateY0), P(kPlateX1, kPlateY1),
                                    IM_COL32(37, 37, 38, 255), IM_COL32(29, 29, 30, 255),
                                    IM_COL32(16, 16, 17, 255), IM_COL32(19, 19, 20, 255));
        dl->AddRect(P(kPlateX0, kPlateY0), P(kPlateX1, kPlateY1),
                    IM_COL32(185, 184, 180, 220), 3.5f * s, 0, 1.2f * s);
        dl->AddLine(P(40, 37), P(308, 37), fade(kColAmber, 0.8f), 1.2f * s);

        text(dl, 42, 10.0f, 24.0f, kColWhite, "DE-ESSER", -1, true);
        text(dl, 202, 14.0f, 20.0f, kColWhite, "DE-1", 0, true);
        regularText(dl, 306, 20.0f, 14.0f, kColWhiteDim, "v" DE_VERSION_STRING, 1);
        text(dl, kDesignW - 87.0f, 12.0f, 22.0f, kColWhite, "DUSK AUDIO", 0, true);

        ImGui::SetCursorScreenPos(P(kPlateX0, kPlateY0));
        if (ImGui::InvisibleButton("##titlecredits",
                                   ImVec2((kPlateX1 - kPlateX0) * s, (kPlateY1 - kPlateY0) * s)))
        {
            supportersOverlay.resetInteraction();
            showSupporters = true;
        }

        constexpr float kBandY0 = kHdrCy - 12.5f, kBandY1 = kHdrCy + 12.5f;
        constexpr float kBandH  = kBandY1 - kBandY0;
        if (chevron(dl, "##presetprev", 350.5f, kHdrCy, 0.5f * kBandH, true))
            stepPreset(-1);
        if (chevron(dl, "##presetnext", 569.5f, kHdrCy, 0.5f * kBandH, false))
            stepPreset(1);

        ImGui::SetCursorScreenPos(P(364, kBandY0));
        ImGui::SetNextItemWidth(192.0f * s);
        ImFont* presetFont = labelFonts.pick(14.0f * s);
        if (presetFont != nullptr) ImGui::PushFont(presetFont);
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding,
                            ImVec2(6.0f * s, std::max(0.0f, 0.5f * (kBandH * s - ImGui::GetFontSize()))));
        ImGui::PushStyleColor(ImGuiCol_FrameBg, IM_COL32(38, 38, 41, 255));
        ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, IM_COL32(48, 48, 51, 255));
        ImGui::PushStyleColor(ImGuiCol_FrameBgActive, IM_COL32(55, 55, 58, 255));
        ImGui::PushStyleColor(ImGuiCol_PopupBg, IM_COL32(24, 24, 26, 255));
        ImGui::PushStyleColor(ImGuiCol_Header, IM_COL32(118, 74, 26, 255));
        ImGui::PushStyleColor(ImGuiCol_HeaderHovered, IM_COL32(144, 92, 34, 255));
        ImGui::PushStyleColor(ImGuiCol_HeaderActive, IM_COL32(100, 62, 22, 255));
        ImGui::PushStyleColor(ImGuiCol_Button, IM_COL32(66, 42, 16, 255));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, IM_COL32(118, 74, 26, 255));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, IM_COL32(100, 62, 22, 255));
        ImGui::PushStyleColor(ImGuiCol_Text, kColWhite);
        ImGui::PushStyleColor(ImGuiCol_NavHighlight, IM_COL32(176, 116, 48, 255));
        const char* preview = (currentPreset >= 0 && currentPreset < kDeNumFactoryPresets)
                                  ? kDeFactoryPresetNames[currentPreset]
                                  : (!currentUserName.empty() ? currentUserName.c_str() : "Presets...");
        ImGui::SetNextWindowSizeConstraints(ImVec2(0.0f, 0.0f), ImVec2(FLT_MAX, FLT_MAX));
        if (ImGui::BeginCombo("##presets", preview))
        {
            for (int i = 0; i < kDeNumFactoryPresets; ++i)
                if (ImGui::Selectable(kDeFactoryPresetNames[i], i == currentPreset))
                {
                    applyPreset(i);
                    ImGui::CloseCurrentPopup();
                }
            if (!userPresets.empty())
            {
                ImGui::SeparatorText("User");
                for (size_t i = 0; i < userPresets.size(); ++i)
                {
                    const UserPreset& up = userPresets[i];
                    ImGui::PushID((int)i);
                    if (ImGui::Selectable(up.name.c_str(), currentPreset < 0 && up.path == currentUserPath))
                    {
                        loadUserPreset(up);
                        ImGui::CloseCurrentPopup();
                    }
                    ImGui::PopID();
                }
            }
            ImGui::EndCombo();
        }
        ImGui::PopStyleColor(12);
        ImGui::PopStyleVar();
        if (presetFont != nullptr) ImGui::PopFont();

        if (textButton(dl, "##init", 587, kBandY0, 635, kBandY1, "INIT"))
            initDefaults();
        if (textButton(dl, "##save", 642, kBandY0, 690, kBandY1, "SAVE"))
        {
            std::snprintf(saveBuf, sizeof(saveBuf), "%s", currentUserName.c_str());
            ImGui::OpenPopup("Save Preset");
        }
        drawSaveModal();
    }

    void drawSaveModal()
    {
        ImGui::PushStyleColor(ImGuiCol_PopupBg, IM_COL32(26, 26, 28, 255));
        ImGui::PushStyleColor(ImGuiCol_Text, kColWhite);
        ImGui::PushStyleColor(ImGuiCol_Border, IM_COL32(90, 90, 94, 255));
        ImGui::PushStyleColor(ImGuiCol_FrameBg, IM_COL32(40, 40, 43, 255));
        ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, IM_COL32(50, 50, 54, 255));
        ImGui::PushStyleColor(ImGuiCol_FrameBgActive, IM_COL32(56, 56, 60, 255));
        ImGui::PushStyleColor(ImGuiCol_Button, IM_COL32(66, 42, 16, 255));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, IM_COL32(118, 74, 26, 255));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, IM_COL32(100, 62, 22, 255));
        ImGui::PushStyleColor(ImGuiCol_TitleBg, kColHeader);
        ImGui::PushStyleColor(ImGuiCol_TitleBgActive, kColHeader);
        ImGui::PushStyleColor(ImGuiCol_ModalWindowDimBg, IM_COL32(0, 0, 0, 170));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 5.0f * s);
        if (ImGui::BeginPopupModal("Save Preset", nullptr, ImGuiWindowFlags_AlwaysAutoResize))
        {
            const bool appearing = ImGui::IsWindowAppearing();
            if (appearing) saveFailed = false;
            ImGui::TextUnformatted("Preset name");
            ImGui::SetNextItemWidth(240.0f * s);
            if (appearing) ImGui::SetKeyboardFocusHere();
            const bool enter = ImGui::InputText("##savename", saveBuf, sizeof(saveBuf),
                                                ImGuiInputTextFlags_EnterReturnsTrue
                                                | ImGuiInputTextFlags_AutoSelectAll);
            const bool doSave = ImGui::Button("Save") || enter;
            ImGui::SameLine();
            const bool cancel = ImGui::Button("Cancel");
            if (doSave && saveBuf[0] != '\0')
            {
                if (saveUserPreset(saveBuf)) { saveFailed = false; ImGui::CloseCurrentPopup(); }
                else saveFailed = true;
            }
            if (saveFailed)
                ImGui::TextColored(ImVec4(0.90f, 0.42f, 0.35f, 1.0f), "Could not save. Try a different name.");
            if (cancel) { saveFailed = false; ImGui::CloseCurrentPopup(); }
            ImGui::EndPopup();
        }
        ImGui::PopStyleVar();
        ImGui::PopStyleColor(12);
    }

    //--- graph card ------------------------------------------------------------------
    float freqX(float f) const { return FX0 + axis.toNorm(f) * (FX1 - FX0); }
    float rtaY(float db) const
    {
        const float ny = std::clamp(db / kRtaMinDb, 0.0f, 1.0f);   // 0 dBFS top .. -80 bottom
        return kCurveY0 + ny * (kCurveY1 - kCurveY0);
    }
    // The cut axis runs 0 .. kCurveMinDb; the small lift the blend can leave
    // above HI FREQ while the gate is half open shows just above the 0 dB line.
    float curveY(float db) const
    {
        const float ny = std::clamp(db / kCurveMinDb, -0.1f, 1.0f);
        return kCurveY0 + ny * (kCurveY1 - kCurveY0);
    }

    float hiCutDb() const { return values[kParamHiEnabled] >= 0.5f ? values[kParamHiDepth] : 0.0f; }

    // Handle 0 is the ESS band's lower edge (ESS FREQ), 1 its upper edge (HI FREQ).
    static uint32_t handleParam(int h) { return h == 0 ? kParamEssFreq : kParamHiFreq; }
    float handleLineX(int h) const { return freqX(values[handleParam(h)]); }

    // Width of a bold label in design px, at the size it is drawn.
    float boldTextWidth(float size, const char* txt) const
    {
        const float px = size * s;
        return panel.pickFont(px)->CalcTextSizeA(px, FLT_MAX, 0.0f, txt).x / s;
    }

    // The pills sit above the plot at their edge. Two edges closer than a pill
    // width share the space between them, and the pair stays clear of the axis
    // titles at either end of the row; a pill moved off its edge keeps a leader.
    void pillCentres(float& essX, float& hiX) const
    {
        const float e = handleLineX(0), h = handleLineX(1);
        const bool essLeft = e <= h;
        float l = essLeft ? e : h, r = essLeft ? h : e;
        const float minGap = kPillW + kPillGap;
        if (r - l < minGap)
        {
            const float mid = 0.5f * (l + r);
            l = mid - 0.5f * minGap;
            r = mid + 0.5f * minGap;
        }
        const float lo = GX0 + kAxisTitleInset + boldTextWidth(kAxisTitleSize, kCutTitle) + kTitleClear + 0.5f * kPillW;
        const float hi = GX1 - kAxisTitleInset - boldTextWidth(kAxisTitleSize, kInputTitle) - kTitleClear - 0.5f * kPillW;
        r = std::clamp(r, lo + minGap, hi);
        l = std::clamp(l, lo, r - minGap);
        essX = essLeft ? l : r;
        hiX = essLeft ? r : l;
    }

    // The handle under a design-space point: on its line or its pill. The one
    // being dragged last wins a tie, so stacked edges can be pulled apart.
    int handleAt(ImVec2 m) const
    {
        if (m.x < GX0 || m.x > GX1 || m.y < GY0 || m.y > GY1) return -1;
        float pill[2];
        pillCentres(pill[0], pill[1]);
        int best = -1;
        float bestD = kHandleHitPx;
        for (int h = 0; h < 2; ++h)
        {
            const bool onPill = m.y >= kPillY0 && m.y <= kPillY1 && std::fabs(m.x - pill[h]) <= 0.5f * kPillW;
            const float d = onPill ? 0.0f : std::fabs(m.x - handleLineX(h));
            if (d < bestD || (d == bestD && h == lastHandle)) { bestD = d; best = h; }
        }
        return best;
    }

    void drawGraphCard(ImDrawList* dl)
    {
        card(dl, 16, 56, 1024, 360);
        graphInteraction();
        updateCurves();

        dl->AddRectFilled(P(GX0, GY0), P(GX1, GY1), kColInset, 3.0f * s);
        dl->PushClipRect(P(GX0, GY0), P(GX1, GY1), true);

        // The bands: the ESS band between its edges, the HI band above it.
        const float essHz = values[kParamEssFreq];
        const float topHz = std::max(values[kParamHiFreq], essHz);
        dl->AddRectFilled(P(freqX(essHz), kCurveY0), P(freqX(topHz), kCurveY1), kColAmberBand);
        if (values[kParamHiEnabled] >= 0.5f)
            dl->AddRectFilled(P(freqX(topHz), kCurveY0), P(FX1, kCurveY1), kColHiBand);

        // Grid: 1-2-5 rules labelled, the other integers of each decade faint.
        for (float decade = 10.0f; decade <= 10000.0f; decade *= 10.0f)
            for (int m = 2; m <= 9; ++m)
            {
                const float f = (float)m * decade;
                if (f <= axis.minHz() || f >= axis.maxHz() || m == 2 || m == 5) continue;
                const float x = freqX(f);
                dl->AddLine(P(x, kCurveY0), P(x, kCurveY1), kColGridMinor, 1.0f * s);
            }
        float grid[16];
        const int nGrid = axis.gridLines(grid, 16);
        for (int i = 0; i < nGrid; ++i)
        {
            const float x = freqX(grid[i]);
            dl->AddLine(P(x, kCurveY0), P(x, kCurveY1), kColGrid, 1.0f * s);
            char lbl[12];
            duskdaf::LogFreqAxis::label(grid[i], lbl, (int)sizeof(lbl));
            regularText(dl, x, GY1 - 18.0f, 12.0f, kColLabel, lbl, 0);
        }
        for (int db = -3; db >= (int)kCurveMinDb; db -= 3)
        {
            const float y = curveY((float)db);
            dl->AddLine(P(FX0, y), P(FX1, y), kColGridMinor, 1.0f * s);
        }
        dl->AddLine(P(FX0, kCurveY0), P(FX1, kCurveY0), kColGrid, 1.0f * s);

        // Left axis: the cut (amber), the graph's main reading. Right axis:
        // the input analyser (silver).
        for (int db = 0; db >= (int)kCurveMinDb; db -= 3)
        {
            char b[8]; std::snprintf(b, sizeof(b), "%d", db);
            regularText(dl, GX0 + 8.0f, curveY((float)db) - 6.0f, 12.0f, kColAmber, b, -1);
        }
        for (int db = 0; db >= (int)kRtaMinDb; db -= 20)
        {
            char b[8]; std::snprintf(b, sizeof(b), "%d", db);
            regularText(dl, GX1 - 8.0f, rtaY((float)db) - 6.0f, 12.0f, kColSilverDim, b, 1);
        }
        text(dl, GX0 + kAxisTitleInset, GY0 + 9.0f, kAxisTitleSize, kColAmber, kCutTitle, -1, true);
        text(dl, GX1 - kAxisTitleInset, GY0 + 9.0f, kAxisTitleSize, kColWhiteDim, kInputTitle, 1, true);

        drawRta(dl);
        drawCurves(dl);
        drawHandles(dl);
        drawListenBanner(dl);

        dl->PopClipRect();
        dl->AddRect(P(GX0, GY0), P(GX1, GY1), kColCardEdge, 3.0f * s, 0, 1.0f * s);
    }

    // The band edges drag across (Shift for fine); a double-click restores the
    // edge's default.
    void graphInteraction()
    {
        const ImGuiIO& io = ImGui::GetIO();
        ImGui::SetCursorScreenPos(P(GX0, GY0));
        ImGui::InvisibleButton("##graph", ImVec2((GX1 - GX0) * s, (GY1 - GY0) * s));
        const bool hovered = ImGui::IsItemHovered();
        const bool active = ImGui::IsItemActive();
        const ImVec2 m = mouseDesign();
        hoverHandle = hovered && !active ? handleAt(m) : -1;
        if (hoverHandle == 0)
            tooltip("ESS FREQUENCY: the bottom of the sibilance band\nDrag (Shift for fine), double-click for the default");
        else if (hoverHandle == 1)
            tooltip("HI FREQUENCY: the top of the sibilance band, where the HI band starts\n"
                    "Drag (Shift for fine), double-click for the default");

        if (ImGui::IsItemActivated())
        {
            const int h = handleAt(m);
            if (h >= 0)
            {
                const uint32_t param = handleParam(h);
                dragHandle = lastHandle = h;
                dragNorm = axis.toNorm(values[param]);
                openGesture = (int)param;
                editParameter(param, true);
                if (ImGui::IsMouseDoubleClicked(0))
                {
                    sendParam(param, kDeParams[param].def);
                    dragHandle = -1;   // the gesture stays open until the release
                }
            }
        }
        if (active && dragHandle >= 0)
        {
            const float dx = dragDelta().x;
            if (dx != 0.0f)
            {
                const uint32_t param = handleParam(dragHandle);
                const DeParam& d = kDeParams[param];
                dragNorm += dx / (FX1 - FX0) * (io.KeyShift ? 0.2f : 1.0f);
                dragNorm = std::clamp(dragNorm, axis.toNorm(d.min), axis.toNorm(d.max));
                const float hz = std::clamp(axis.fromNorm(dragNorm), d.min, d.max);
                if (hz != values[param])
                    sendParam(param, hz);
            }
        }
        if (ImGui::IsItemDeactivated() && openGesture >= 0)
        {
            editParameter((uint32_t)openGesture, false);
            openGesture = -1;
            dragHandle = -1;
        }
    }

    void drawRta(ImDrawList* dl)
    {
        const int cols = (int)rta.size();
        if (cols < 2 || dsp() == nullptr) return;
        std::vector<ImVec2>& pts = ptsScratch;
        pts.clear();
        pts.reserve((size_t)cols);
        for (int c = 0; c < cols; ++c)
            pts.push_back(P(FX0 + (float)c, rtaY(rta[(size_t)c])));
        fillToLine(dl, pts.data(), cols, P(FX0, kCurveY1).y, kColSilverFill);
        dl->AddPolyline(pts.data(), cols, kColSilver, 0, 1.2f * s);
    }

    // The full cut (the gate wide open) as a dim trace, recomputed only when a
    // setting or the rate changes; the cut right now, at the gate the engine
    // reports, as the bright filled one.
    void updateCurves()
    {
        de::MainPathSettings m;
        m.essFreqHz = values[kParamEssFreq];
        m.hiFreqHz = values[kParamHiFreq];
        m.essDepthDb = values[kParamEssDepth];
        m.hiCutDb = hiCutDb();
        const double rate = hostRate() * DeEsserDSP::processingFactorFor(hostRate());
        const bool redesign = rate != curveRate || m.essFreqHz != curveSettings.essFreqHz
                           || m.hiFreqHz != curveSettings.hiFreqHz || m.essDepthDb != curveSettings.essDepthDb
                           || m.hiCutDb != curveSettings.hiCutDb;
        if (redesign)
        {
            curveSettings = m;
            curveRate = rate;
            DeEsserDSP::designMainPath(m, rate, curveSections);
            for (int i = 0; i < kCurvePoints; ++i)
                fullCurve[(size_t)i] = (float)DeEsserDSP::mainPathResponseDb(
                    curveSections, rate, pointHz(i), 1.0);
        }
        const float g = values[kParamBypass] >= 0.5f ? 0.0f : gateShown;
        if (redesign || g != curveGate)
        {
            curveGate = g;
            for (int i = 0; i < kCurvePoints; ++i)
                liveCurve[(size_t)i] = g > 1.0e-4f
                    ? (float)DeEsserDSP::mainPathResponseDb(curveSections, rate, pointHz(i), (double)g)
                    : 0.0f;
        }
    }

    float pointX(int i) const { return FX0 + (FX1 - FX0) * (float)i / (float)(kCurvePoints - 1); }
    double pointHz(int i) const { return (double)axis.fromNorm((float)i / (float)(kCurvePoints - 1)); }

    void drawCurves(ImDrawList* dl)
    {
        std::vector<ImVec2>& pts = ptsScratch;
        pts.resize((size_t)kCurvePoints);
        for (int i = 0; i < kCurvePoints; ++i)
            pts[(size_t)i] = P(pointX(i), curveY(fullCurve[(size_t)i]));
        dl->AddPolyline(pts.data(), kCurvePoints, kColAmberDim, 0, 1.2f * s);

        for (int i = 0; i < kCurvePoints; ++i)
            pts[(size_t)i] = P(pointX(i), curveY(liveCurve[(size_t)i]));
        fillToLine(dl, pts.data(), kCurvePoints, P(FX0, kCurveY0).y, kColAmberFill);
        dl->AddPolyline(pts.data(), kCurvePoints, kColAmber, 0, 2.0f * s);
    }

    void drawHandles(ImDrawList* dl)
    {
        float pill[2];
        pillCentres(pill[0], pill[1]);
        const bool hiIn = values[kParamHiEnabled] >= 0.5f;
        for (int h = 1; h >= 0; --h)   // ESS on top
        {
            const uint32_t param = handleParam(h);
            const bool hot = hoverHandle == h || dragHandle == h;
            const ImU32 col = h == 0 ? kColAmber : (hiIn ? kColWhiteDim : kColLabel);
            const float x = handleLineX(h);
            dl->AddLine(P(x, kPillY1), P(x, kCurveY1), fade(col, hot ? 0.95f : 0.55f), (hot ? 1.8f : 1.2f) * s);

            const float cx = pill[h];
            if (std::fabs(cx - x) > 0.5f)   // a shifted pill keeps a leader to its edge
                dl->AddLine(P(cx, kPillY1), P(x, kPillY1 + 6.0f), fade(col, 0.55f), 1.0f * s);
            const ImVec2 a = P(cx - 0.5f * kPillW, kPillY0), b = P(cx + 0.5f * kPillW, kPillY1);
            dl->AddRectFilled(a, b, hot ? kColBtnHot : kColBtn, 10.0f * s);
            dl->AddRect(a, b, fade(col, hot ? 1.0f : 0.75f), 10.0f * s, 0, 1.2f * s);
            char hz[16], lbl[24];
            formatHz(values[param], hz, sizeof(hz), true);
            std::snprintf(lbl, sizeof(lbl), "%s %s", h == 0 ? "ESS" : "HI", hz);
            text(dl, cx, kPillY0 + 3.0f, 13.0f, h == 0 ? kColAmber : kColWhite, lbl, 0, true);
        }
    }

    void drawListenBanner(ImDrawList* dl)
    {
        const bool ess = values[kParamListenEss] >= 0.5f, hi = values[kParamListenHi] >= 0.5f;
        if (!ess && !hi) return;
        const char* what = ess && hi ? "LISTENING: ESS + HI BANDS" : (ess ? "LISTENING: ESS BAND" : "LISTENING: HI BAND");
        spaced(dl, 0.5f * (GX0 + GX1), kCurveY1 - 24.0f, 13.0f, kColAmber, what, 0, 0.14f);
    }

    //--- the lower row -------------------------------------------------------------
    void drawEssCard(ImDrawList* dl)
    {
        card(dl, 16, kRowY0, 358, kRowY1);
        sectionTitle(dl, 30, kRowY0 + 10.0f, "ESS BAND");
        knobCell(dl, "##essfreq", kParamEssFreq, 82, kKnobY, 26, "FREQUENCY",
                 "Bottom of the sibilance band: the detector listens from here up, and the cut starts here");
        knobCell(dl, "##threshold", kParamThreshold, 187, kKnobY, 34, "THRESHOLD",
                 "Level the sibilance band must pass, while louder than the body below 1.2 kHz, "
                 "before the cut engages");
        knobCell(dl, "##essdepth", kParamEssDepth, 292, kKnobY, 26, "DEPTH",
                 "How far the band from ESS FREQUENCY to HI FREQUENCY is cut when sibilance is caught");
        listenButton(dl, "##listeness", kParamListenEss, 139, 235,
                     "Hear only the sibilance band the detector listens to");
    }

    void drawHiCard(ImDrawList* dl)
    {
        card(dl, 370, kRowY0, 622, kRowY1);
        sectionTitle(dl, 384, kRowY0 + 10.0f, "HI BAND");
        const bool hiIn = values[kParamHiEnabled] >= 0.5f;
        if (button(dl, "##hiin", 560, kRowY0 + 8.0f, 608, kRowY0 + 32.0f, "IN", hiIn, kColAmber,
                   "Cut the band above HI FREQUENCY as well while sibilance is caught"))
            setP(kParamHiEnabled, hiIn ? 0.0f : 1.0f);
        knobCell(dl, "##hifreq", kParamHiFreq, 438, kKnobY, 26, "FREQUENCY",
                 "Top of the sibilance band; the HI band lies above it");
        knobCell(dl, "##hidepth", kParamHiDepth, 554, kKnobY, 26, "DEPTH",
                 "How far the HI band is cut when sibilance is caught (with HI IN)", !hiIn);
        listenButton(dl, "##listenhi", kParamListenHi, 448, 544, "Hear only the band above HI FREQUENCY");
    }

    void listenButton(ImDrawList* dl, const char* id, uint32_t param, float x0, float x1, const char* tip)
    {
        const bool on = values[param] >= 0.5f;
        if (button(dl, id, x0, kListenY0, x1, kListenY1, "LISTEN", on, kColAmber, tip))
            setP(param, on ? 0.0f : 1.0f);
    }

    // The body and sibilance band levels on THRESHOLD's own scale, with the
    // THRESHOLD marker across both (it drags), then ATTACK and DETECT.
    void drawDetectorCard(ImDrawList* dl)
    {
        card(dl, 634, kRowY0, 862, kRowY1);
        sectionTitle(dl, 648, kRowY0 + 10.0f, "DETECTOR");

        constexpr float kBodyX0 = 660.0f, kBodyX1 = 680.0f, kEssX0 = 694.0f, kEssX1 = 714.0f;
        const auto levelY = [](float db) {
            const float t = std::clamp((db - kBarMinDb) / -kBarMinDb, 0.0f, 1.0f);
            return kBarY1 - t * (kBarY1 - kBarY0);
        };

        // THRESHOLD drags anywhere over the bars.
        const ImGuiIO& io = ImGui::GetIO();
        ImGui::SetCursorScreenPos(P(650, kBarY0 - 8.0f));
        ImGui::InvisibleButton("##thresholdbars", ImVec2(80.0f * s, (kBarY1 - kBarY0 + 16.0f) * s));
        const bool hot = ImGui::IsItemHovered() || ImGui::IsItemActive();
        tooltip("THRESHOLD: drag up or down (Shift for fine), double-click for the default.\n"
                "The cut engages when ESS passes it while louder than BODY.");
        if (ImGui::IsItemActivated())
        {
            openGesture = (int)kParamThreshold;
            editParameter(kParamThreshold, true);
            thresholdDrag = !ImGui::IsMouseDoubleClicked(0);
            if (!thresholdDrag)
                sendParam(kParamThreshold, kDeParams[kParamThreshold].def);
            else
                thresholdDragDb = values[kParamThreshold];
        }
        if (ImGui::IsItemActive() && thresholdDrag)
        {
            const float dy = dragDelta().y;
            if (dy != 0.0f)
            {
                const DeParam& d = kDeParams[kParamThreshold];
                thresholdDragDb -= dy * (d.max - d.min) / (kBarY1 - kBarY0) * (io.KeyShift ? 0.2f : 1.0f);
                thresholdDragDb = std::clamp(thresholdDragDb, d.min, d.max);
                if (thresholdDragDb != values[kParamThreshold])
                    sendParam(kParamThreshold, thresholdDragDb);
            }
        }
        if (ImGui::IsItemDeactivated() && openGesture == (int)kParamThreshold)
        {
            editParameter(kParamThreshold, false);
            openGesture = -1;
            thresholdDrag = false;
        }

        const float thr = values[kParamThreshold];
        const bool essOver = essLevelDb > thr && essLevelDb > bodyLevelDb;
        for (int b = 0; b < 2; ++b)
        {
            const float x0 = b == 0 ? kBodyX0 : kEssX0, x1 = b == 0 ? kBodyX1 : kEssX1;
            const float db = b == 0 ? bodyLevelDb : essLevelDb;
            dl->AddRectFilled(P(x0 - 2, kBarY0 - 2), P(x1 + 2, kBarY1 + 2), kColInset, 2.0f * s);
            const ImU32 col = b == 1 && essOver ? kColAmber : kColSilver;
            if (db > kBarMinDb)
                dl->AddRectFilled(P(x0, levelY(db)), P(x1, kBarY1), fade(col, 0.85f), 1.0f * s);
            spaced(dl, 0.5f * (x0 + x1), kBarY1 + 6.0f, 11.0f, kColLabel, b == 0 ? "BODY" : "ESS", 0, 0.06f);
        }
        for (int db = -12; db > (int)kBarMinDb; db -= 12)   // scale ticks
        {
            const float y = levelY((float)db);
            dl->AddLine(P(kBodyX0 - 6, y), P(kBodyX0 - 3, y), kColLabel, 1.0f * s);
            char b[8]; std::snprintf(b, sizeof(b), "%d", db);
            regularText(dl, kBodyX0 - 8, y - 6.0f, 11.0f, kColLabel, b, 1);
        }
        const float ty = levelY(thr);
        const ImU32 tc = hot ? kColWhite : kColAmber;
        dl->AddLine(P(kBodyX0 - 3, ty), P(kEssX1 + 3, ty), tc, 2.0f * s);
        const ImVec2 tip = P(kEssX1 + 4, ty);
        dl->AddTriangleFilled(tip, ImVec2(tip.x + 7.0f * s, tip.y - 5.0f * s), ImVec2(tip.x + 7.0f * s, tip.y + 5.0f * s), tc);
        char thrTxt[16];
        std::snprintf(thrTxt, sizeof(thrTxt), "%.1f", (double)thr);
        regularText(dl, kEssX1 + 13, ty - 7.0f, 12.0f, tc, thrTxt, -1);

        knobCell(dl, "##attack", kParamAttack, 812, kKnobY, 26, "ATTACK",
                 "How fast the cut engages and lets go");

        // DETECT: the detector is asking for the cut right now.
        const ImVec2 led = P(790, 585);
        dl->AddCircleFilled(led, 6.0f * s, detecting ? kColAmber : IM_COL32(52, 40, 26, 255), 20);
        if (detecting)
            dl->AddCircle(led, 9.0f * s, fade(kColAmber, 0.35f), 20, 2.0f * s);
        dl->AddCircle(led, 6.0f * s, IM_COL32(0, 0, 0, 160), 20, 1.0f * s);
        spaced(dl, 802, 579, 11.0f, detecting ? kColAmber : kColLabel, "DETECT", -1, 0.08f);
    }

    void drawMetersCard(ImDrawList* dl)
    {
        card(dl, 874, kRowY0, 1024, kRowY1);
        sectionTitle(dl, 888, kRowY0 + 10.0f, "METERS");
        drawMeter(dl, "##inmeter", inMeter, 892, kBarY0, 908, kBarY1, "IN");
        drawMeter(dl, "##outmeter", outMeter, 990, kBarY0, 1006, kBarY1, "OUT");

        // Gain reduction, ESS and HI bands, from 0 at the top down to DEPTH's range.
        // The graph card, drawn first, has the sections of the current settings.
        const float g = values[kParamBypass] >= 0.5f ? 0.0f : gateShown;
        const float red[2] = { DeEsserDSP::essReductionDb(curveSections, curveSettings, curveRate, g),
                               std::max(0.0f, DeEsserDSP::hiReductionDb(curveSettings, g)) };
        constexpr float kGrX0 = 933.0f, kGrX1 = 965.0f, kGrMid = 0.5f * (kGrX0 + kGrX1);
        ImGui::SetCursorScreenPos(P(kGrX0, kBarY0));
        ImGui::InvisibleButton("##grbars", ImVec2((kGrX1 - kGrX0) * s, (kBarY1 - kBarY0) * s));
        tooltip("Gain reduction: the ESS band (amber) and the HI band (white), 0 to 12 dB");
        for (int b = 0; b < 2; ++b)
        {
            const float x0 = b == 0 ? kGrX0 : kGrMid + 1.0f, x1 = b == 0 ? kGrMid - 1.0f : kGrX1;
            dl->AddRectFilled(P(x0 - 2, kBarY0 - 2), P(x1 + 2, kBarY1 + 2), kColInset, 2.0f * s);
            for (int db = 3; db < (int)de::kDepthMaxDb; db += 3)
            {
                const float y = kBarY0 + (float)db / de::kDepthMaxDb * (kBarY1 - kBarY0);
                dl->AddLine(P(x0, y), P(x1, y), kColTrack, 1.0f * s);
            }
            const float y = kBarY0 + std::min(red[b], de::kDepthMaxDb) / de::kDepthMaxDb * (kBarY1 - kBarY0);
            if (y > kBarY0 + 0.5f)
                dl->AddRectFilled(P(x0, kBarY0), P(x1, y), b == 0 ? kColAmber : kColWhiteDim, 1.0f * s);
        }
        spaced(dl, kGrMid, kBarY1 + 6.0f, 11.0f, kColLabel, "GR", 0, 0.06f);
        char gr[16];
        std::snprintf(gr, sizeof(gr), "%.1f", (double)-std::max(red[0], red[1]));
        regularText(dl, kGrMid, kBarY0 - 16.0f, 11.0f,
                    red[0] > 0.05f || red[1] > 0.05f ? kColAmber : kColLabel, gr, 0);
    }

    // A knob with its value arc, name above and read-out below. The arc runs
    // from the default to the value, so an untouched control shows no arc.
    // The art is drawn before the gesture call (so it never paints over the
    // knob's own type-entry field) and the read-out after it, which keeps the
    // number exact during a drag. `dim` greys out a control that does nothing
    // in the current setting.
    void knobCell(ImDrawList* dl, const char* id, uint32_t param, float cx, float cy, float r,
                  const char* label, const char* tip, bool dim = false)
    {
        const DeParam& d = kDeParams[param];
        const float t = knobFromHost(param, values[param]);
        const float tDef = knobFromHost(param, d.def);
        const bool offDefault = std::fabs(t - tDef) > 1.0e-4f;
        const float a = dim ? 0.45f : 1.0f;

        const ImVec2 c = P(cx, cy);
        const float R = r * s, ringR = R + kKnobRingGap * s;
        dl->PathArcTo(c, ringR, arcAngle(0.0f), arcAngle(1.0f), 48);
        dl->PathStroke(kColTrack, 0, 2.6f * s);
        if (std::fabs(t - tDef) > 0.002f)
        {
            dl->PathArcTo(c, ringR, arcAngle(std::min(t, tDef)), arcAngle(std::max(t, tDef)), 48);
            dl->PathStroke(fade(kColAmber, a), 0, 2.6f * s);
        }
        const float ad = duskdaf::DuskPanel::knobAngle(tDef);
        dl->AddCircleFilled(ImVec2(c.x + std::sin(ad) * (ringR + 4.5f * s), c.y - std::cos(ad) * (ringR + 4.5f * s)),
                            1.4f * s, kColLabel, 8);
        dl->AddCircleFilled(ImVec2(c.x, c.y + 1.5f * s), R * 1.02f, IM_COL32(0, 0, 0, 120), 40);
        dl->AddCircleFilled(c, R, IM_COL32(48, 47, 44, 255), 40);
        dl->AddCircleFilled(ImVec2(c.x, c.y - R * 0.16f), R * 0.8f, IM_COL32(255, 255, 255, 12), 36);
        dl->AddCircle(c, R, IM_COL32(86, 84, 79, 255), 40, 1.1f * s);
        const float ang = duskdaf::DuskPanel::knobAngle(t);
        const ImVec2 dir(std::sin(ang), -std::cos(ang));
        dl->AddLine(ImVec2(c.x + dir.x * R * 0.3f, c.y + dir.y * R * 0.3f),
                    ImVec2(c.x + dir.x * R * 0.86f, c.y + dir.y * R * 0.86f),
                    fade(offDefault ? kColAmber : kColWhite, a), 2.0f * s);

        float travel = t;
        const char* fmt = isLogParam(param) ? (param == kParamAttack ? "%.2f" : "%.0f") : "%.1f";
        panel.knob(id, param, 0.0f, 1.0f, cx, cy, r, travel, tDef,
                   /*stepped*/ false, /*panelTicks*/ false, fmt, "",
                   /*faceColor*/ 0, /*bodyless*/ true, /*persistent*/ false, tip,
                   /*rightClickReset*/ false, 1.0f, 0.0f, d.name,
                   /*contextMenu*/ true, /*overrideText*/ nullptr,
                   /*hasExternalReadout*/ true, /*dispMin*/ 0.0f, /*dispMax*/ 0.0f,
                   /*nameOnHover*/ false, /*doubleClickReset*/ true,
                   /*persistentTextSize*/ 11.5f, /*bubbleOnActiveOnly*/ false,
                   /*omitCenterTick*/ false, knobToDisplay, displayToKnob);

        spaced(dl, cx, cy - r - 23.0f, 12.0f, fade(kColWhiteDim, a), label, 0, 0.08f);
        char buf[24];
        formatValue(param, values[param], buf, sizeof(buf));
        const bool nowOff = std::fabs(knobFromHost(param, values[param]) - tDef) > 1.0e-4f;
        regularText(dl, cx, cy + r + 9.0f, 13.0f, fade(nowOff ? kColAmber : kColWhiteDim, a), buf, 0);
    }

    // Meters: a click resets the peak hold.
    void drawMeter(ImDrawList* dl, const char* id, duskdaf::LedLadder& meter,
                   float x0, float y0, float x1, float y1, const char* label)
    {
        ImGui::SetCursorScreenPos(P(x0, y0));
        ImGui::InvisibleButton(id, ImVec2((x1 - x0) * s, (y1 - y0) * s));
        if (ImGui::IsItemClicked())
            meter.reset(std::max(meter.displayDb(0), meter.displayDb(1)));
        dl->AddRectFilled(P(x0 - 2, y0 - 2), P(x1 + 2, y1 + 2), kColInset, 2.0f * s);
        meter.draw(panel, dl, x0, y0, x1, y1, meterStyle);
        spaced(dl, 0.5f * (x0 + x1), y1 + 6.0f, 11.0f, kColLabel, label, 0, 0.06f);
        char pk[16];
        std::snprintf(pk, sizeof(pk), "%.0f", (double)std::max(meter.peakDb(), meterStyle.minDb));
        regularText(dl, 0.5f * (x0 + x1), y0 - 16.0f, 11.0f, kColLabel, pk, 0);
    }

    //--- parameter plumbing ----------------------------------------------------------
    // One write in host units, inside whatever gesture the caller holds.
    void sendParam(uint32_t param, float value)
    {
        if (param >= kParamCount || deIsOutputParam(param) || !std::isfinite(value))
            return;
        value = deNormalizeParamValue(param, value);
        values[param] = value;
        setParameterValue(param, value);
        if (deIsPresetParam(param))
            syncPresetSelection();
    }

    // One bracketed edit.
    void setP(uint32_t param, float value)
    {
        if (param >= kParamCount || !std::isfinite(value))
            return;
        editParameter(param, true);
        sendParam(param, value);
        editParameter(param, false);
    }

    //--- presets -----------------------------------------------------------------------
    void applyPreset(int idx)
    {
        if (idx < 0 || idx >= kDeNumFactoryPresets) return;
        for (uint32_t i = 0; i < kParamCount; ++i)
            if (deIsPresetParam(i))
                setP(i, kDeParams[i].def);
        currentPreset = idx;
        currentUserName.clear();
        currentUserPath.clear();
    }

    void initDefaults() { applyPreset(0); }

    // Step through the combo's list (factory, then user presets), clamped at
    // both ends. With nothing selected (edited settings) the arrows do
    // nothing; the combo is the explicit choice.
    void stepPreset(int dir)
    {
        const int total = kDeNumFactoryPresets + (int)userPresets.size();
        int current = -1;
        if (currentPreset >= 0)
            current = currentPreset;
        else if (!currentUserPath.empty())
            for (size_t i = 0; i < userPresets.size(); ++i)
                if (userPresets[i].path == currentUserPath) { current = kDeNumFactoryPresets + (int)i; break; }
        if (current < 0)
            return;
        const int next = std::clamp(current + dir, 0, total - 1);
        if (next == current)
            return;
        if (next < kDeNumFactoryPresets)
            applyPreset(next);
        else
            loadUserPreset(userPresets[(size_t)(next - kDeNumFactoryPresets)]);
    }

    using UserPreset = DeUserPreset;

    std::filesystem::path configDir() const { return duskdaf::userPresetDirectory("DeEsser"); }

    void scanUserPresets()
    {
        duskdaf::scanUserPresets(configDir(), ".depreset", userPresets,
                                 [](const std::filesystem::path& path, UserPreset& preset)
                                 { return deReadUserPresetFile(path, preset); });
    }

    bool saveUserPreset(const char* rawName)
    {
        const auto saved = duskdaf::writeUserPreset(
            configDir(), ".depreset", rawName,
            [this](std::ostream& output)
            {
                output.imbue(std::locale::classic());
                for (uint32_t i = 0; i < kParamCount; ++i)
                    if (deIsPresetParam(i))
                        output << kDeParams[i].id << "=" << values[i] << '\n';
            }, true);
        if (!saved) return false;
        scanUserPresets();
        currentPreset = -1;
        currentUserName = saved.name;
        currentUserPath = saved.path;
        return true;
    }

    void loadUserPreset(const UserPreset& up)
    {
        for (uint32_t i = 0; i < kParamCount; ++i)
            if (deIsPresetParam(i))
                setP(i, up.vals[i]);
        currentPreset = -1;
        currentUserName = up.name;
        currentUserPath = up.path;
    }

    bool paramMatches(uint32_t id, float v) const
    {
        const DeParam& d = kDeParams[id];
        const float tol = std::max(1.0e-3f, (d.max - d.min) * 1.0e-4f);
        return std::fabs(values[id] - v) <= tol;
    }

    void syncPresetSelection()
    {
        bool isDefault = true;
        for (uint32_t i = 0; i < kParamCount && isDefault; ++i)
            if (deIsPresetParam(i) && !paramMatches(i, kDeParams[i].def))
                isDefault = false;
        if (isDefault)
        {
            currentPreset = 0;
            currentUserName.clear();
            currentUserPath.clear();
            return;
        }
        const auto matches = [this](const UserPreset& up)
        {
            for (uint32_t i = 0; i < kParamCount; ++i)
                if (deIsPresetParam(i) && !paramMatches(i, up.vals[i])) return false;
            return true;
        };
        // Keep the loaded file's identity when two files hold the same values.
        if (!currentUserPath.empty())
            for (const UserPreset& up : userPresets)
                if (up.path == currentUserPath && matches(up))
                {
                    currentPreset = -1;
                    return;
                }
        for (const UserPreset& up : userPresets)
            if (matches(up))
            {
                currentPreset = -1;
                currentUserName = up.name;
                currentUserPath = up.path;
                return;
            }
        currentPreset = -1;
        currentUserName.clear();
        currentUserPath.clear();
    }

    //--- state -------------------------------------------------------------------------
    float  s = 1.0f;
    ImVec2 org = ImVec2(0, 0);
    duskdaf::DuskPanel panel;
    duskdaf::CrispFontSet labelFonts, regularFonts;
    ImFont* labelFont = nullptr;
    duskdaf::DuskImGuiTextInputFocus textInputFocus;
    duskdaf::SupportersOverlay supportersOverlay;
    bool showSupporters = false;
    bool gripCursorSet = false;

    float values[kParamCount] = {};   // host units

    // Engine readings.
    uint32_t tapCountSeen = 0;
    float tapStillSeconds = 1.0f;
    float essLevelDb = kMeterFloorDb, bodyLevelDb = kMeterFloorDb;
    float gateShown = 0.0f;
    bool detecting = false;

    // Direct editing.
    int openGesture = -1;      // parameter whose host gesture a drag holds open
    int openKnobEdit = -1;     // the same, for a knob drawn by DuskPanel
    int dragHandle = -1;       // band edge being dragged
    int lastHandle = 0;        // the edge dragged last (wins a tie)
    int hoverHandle = -1;
    float dragNorm = 0.0f;
    bool thresholdDrag = false;
    float thresholdDragDb = 0.0f;

    // Response curves.
    de::MainPathSettings curveSettings { -1.0f, -1.0f, -1.0f, -1.0f };
    double curveRate = 0.0;
    float curveGate = -1.0f;
    duskaudio::BiquadCoeffsDouble curveSections[de::kMainSections];
    std::vector<float> fullCurve, liveCurve;

    // Analyser.
    duskdaf::LogFreqAxis axis { 20.0f, 20000.0f };
    duskdaf::RealFFT fft;
    std::vector<float> fftIn, binDb;
    std::vector<float> rta;
    std::vector<ImVec2> ptsScratch;

    duskdaf::LedLadder inMeter, outMeter;
    duskdaf::LedLadderStyle meterStyle = [] {
        duskdaf::LedLadderStyle st;
        st.segments = 24; st.gap = 1.2f; st.minDb = -60.0f; st.maxDb = 0.0f;
        st.yellowFrom = 0.75f; st.redFrom = 0.9f; st.rounding = 1.0f;
        return st;
    }();

    // Presets.
    int currentPreset = 0;
    std::string currentUserName, currentUserPath;
    std::vector<UserPreset> userPresets;
    char saveBuf[64] = {};
    bool saveFailed = false;

    DAF_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(DeEsserUI)
};

UI* createUI()
{
    return new DeEsserUI();
}

END_NAMESPACE_DAF
