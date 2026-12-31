// Copyright (C) 2026 Dusk Audio — GNU GPL v3.0 or later (see repository LICENSE).
// Third-party components in the built plugins (DAF — ISC; Dear ImGui — MIT; and
// others) are attributed in plugins/shared-daf/THIRD_PARTY_LICENSES.md.
//
// DuskImGuiWidgets.hpp — reusable Dear ImGui panel toolkit for Dusk DAF UIs.
//
// Extracted from plugins/tape-echo/daf-plugin/TapeEchoUI.cpp. Provides a fixed
// design-space coordinate mapper, a chrome knob (drag / shift-fine / wheel /
// double-click-reset, single active-knob drag state), LED, toggle, styled text,
// a bottom-right window resize grip for hosts that provide none, plus an
// analytic response-curve polyline mapper and a small real-FFT +
// spectrum drawer for EQ/analyzer UIs. Colors come from a Palette struct;
// host parameter edits go through a ParamHost interface so this stays free of
// any DAF include (the UI subclass adapts editParameter/setParameterValue).
//
// Requires imgui.h already included by the translation unit.

#pragma once

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <string>
#include <utility>   // std::swap (RealFFT::transform) — don't rely on transitive headers
#include <vector>
#include "DuskValueText.hpp"

#ifndef DUSK_IMGUI_WIDGETS_LOGIC_TEST
#include "DuskImGuiFont.hpp"  // CrispFontSet — nearest-size face per label
#endif

namespace duskdaf
{

inline int restingDecimalPlaces(const char* fmt) noexcept
{
    int decimals = 0;
    if (fmt == nullptr) return decimals;
    for (const char* p = fmt; *p; ++p)
        if (*p == '.')
        {
            for (const char* q = p + 1; *q >= '0' && *q <= '9'; ++q)
                decimals = decimals * 10 + (*q - '0');
            break;
        }
    return decimals;
}

inline int dragDecimalPlaces(float fineStep, const char* fmt) noexcept
{
    const int resting = restingDecimalPlaces(fmt);
    if (!std::isfinite(fineStep) || fineStep <= 1.0e-9f)
        return resting;
    int fine = static_cast<int>(std::ceil(-std::log10(fineStep)));
    fine = std::clamp(fine, 0, 4);
    return std::max(resting, fine);
}

// A value just under zero prints as "-0.0 dB": take the sign off, whatever the number of decimals. A format that signs
// every value ("%+.1f") prints zero with a plus.
inline void dropNegativeZero(char* text, bool plusSign = false) noexcept
{
    if (text[0] != '-' || text[1] < '0' || text[1] > '9') return;
    for (const char* p = text + 1; (*p >= '0' && *p <= '9') || *p == '.' || *p == ','; ++p)
        if (*p >= '1' && *p <= '9') return;
    if (plusSign) text[0] = '+';
    else std::memmove(text, text + 1, std::strlen(text));
}

inline float dragKnobCoordinate(float value, float mouseDeltaY,
                                float minimum, float maximum,
                                bool fine) noexcept
{
    const float speed = fine ? 0.0008f : 0.005f;
    return std::clamp(value - mouseDeltaY * speed * (maximum - minimum),
                      minimum, maximum);
}

#ifndef DUSK_IMGUI_WIDGETS_LOGIC_TEST

// Adapter the UI implements to forward parameter edits to the host.
struct ParamHost
{
    virtual ~ParamHost() = default;
    virtual void beginEdit(uint32_t idx) = 0;
    virtual void endEdit(uint32_t idx) = 0;
    virtual void setParam(uint32_t idx, float value) = 0;
};

// A colour at a fraction of its alpha (0 = transparent, 1 = unchanged): the
// scrim, glow and dimmed-state helper the panels share.
inline ImU32 scaleAlpha(ImU32 c, float amount) noexcept
{
    amount = amount < 0.0f ? 0.0f : (amount > 1.0f ? 1.0f : amount);
    const ImU32 a = (c >> 24) & 0xffu;
    return (c & 0x00ffffffu) | ((ImU32)((float)a * amount + 0.5f) << 24);
}

// Held while a control is clicked, it returns the control to its default instead of starting a drag: Alt on every
// platform, and Cmd on macOS or Ctrl elsewhere. The second is KeyCtrl on all of them, because ImGui swaps Cmd and Ctrl
// on macOS (io.ConfigMacOSXBehaviors). KeySuper is the physical Ctrl there, and ImGui turns that key's left click into
// the right click that opens a control's menu.
inline bool resetModifierHeld() noexcept
{
    return ImGui::GetIO().KeyAlt || ImGui::GetIO().KeyCtrl;
}

// The left button went down on the item just submitted. ImGui::IsItemActivated() is also true when keyboard navigation
// activates the item (an arrow key and then Space act on the control clicked last). A drag has no pointer then: the
// knob took the distance from the last click for one and jumped to the end of its range (#540).
inline bool itemPressed() noexcept
{
    return ImGui::IsItemActivated() && ImGui::IsMouseClicked(ImGuiMouseButton_Left);
}

struct Palette
{
    ImU32 white    = IM_COL32(238, 236, 228, 255);
    ImU32 whiteDim = IM_COL32(202, 200, 191, 255);
    ImU32 ledOn    = IM_COL32(255, 60, 40, 255);
    ImU32 ledGlow  = IM_COL32(255, 70, 45, 90);
    ImU32 ledOff   = IM_COL32(70, 20, 15, 255);
    ImU32 accent   = IM_COL32(120, 170, 235, 255);
};

// One frame of DuskPanel::resizeGrip() state. The two things it implies --
// applying the new size and showing a diagonal mouse cursor -- are both DAF
// window calls, which this header deliberately cannot make, so the caller
// performs them (see the resizeGrip() comment for the exact contract).
struct ResizeGripState
{
    bool     hot     = false;  // hovered or dragged: caller shows the NWSE cursor
    bool     resized = false;  // a size change is being asked for this frame
    uint32_t width   = 0;      // requested window size, valid when resized
    uint32_t height  = 0;
};

class DuskPanel
{
public:
    static constexpr float kPi = 3.14159265358979f;

    void begin(float scale, ImVec2 origin, ImFont* font, ParamHost* h) noexcept
    {
        s = scale; org = origin; labelFont = font; host = h;
        // A field asked for while another was open waits for that one to commit
        // or close, which it normally does on the same click when it draws. If it
        // is still open on a later frame (it was not drawn, it was not yet active,
        // or its text does not parse) it is dropped, unparseable text and all,
        // and the asked-for field opens. A request must never lapse: a knob that
        // asked by double-click has already ended its host gesture and relies on
        // editing to stop its own press.
        if (!valueEditPendingId_.empty() && ImGui::GetFrameCount() > valueEditPendingFrame_)
            closeValueEdit();
    }
    void setPalette(const Palette& p) noexcept { pal = p; }
    void setFontSet(const CrispFontSet& fs) noexcept { fontSet = fs; }
    float scale() const noexcept { return s; }

    // Nearest atlas face to a draw size (physical px). Falls back to the single
    // labelFont, then the ImGui default, when no multi-size set was provided.
    ImFont* pickFont(float px) const noexcept
    {
        if (ImFont* f = fontSet.pick(px)) return f;
        return labelFont != nullptr ? labelFont : ImGui::GetFont();
    }

    // Reposition a group of controls, including its labels and input targets.
    void setOrigin(ImVec2 origin) noexcept { org = origin; }
    ImVec2 P(float x, float y) const noexcept { return ImVec2(org.x + x * s, org.y + y * s); }

    void text(ImDrawList* dl, float x, float y, float size, ImU32 col,
              const char* txt, int align /*-1 L,0 C,1 R*/, bool bold = false) const
    {
        const float sz = size * s;
        ImFont* font = pickFont(sz);
        const ImVec2 ts = font->CalcTextSizeA(sz, FLT_MAX, 0.0f, txt);
        ImVec2 pos = P(x, y);
        if (align == 0) pos.x -= 0.5f * ts.x;
        if (align == 1) pos.x -= ts.x;
        // Snap the origin to a whole device pixel so the linear font sampler
        // doesn't smear glyphs across texel boundaries (subpixel = fuzzy).
        pos.x = std::floor(pos.x + 0.5f);
        pos.y = std::floor(pos.y + 0.5f);
        dl->AddText(font, sz, pos, col, txt);
        // Fake-bold overlay ONLY when pickFont() fell back to the non-bold ImGui
        // default atlas. A CrispFontSet face (or the single labelFont) is already
        // a genuine bold, so double-drawing over it just smears the glyphs — key
        // on the actual selected font, not merely labelFont == nullptr.
        if (bold && font == ImGui::GetFont())
            dl->AddText(font, sz, ImVec2(pos.x + 0.6f * s, pos.y), col, txt);
    }

    // A lamp that is not the panel's indicator colour. The VCA compressor face carries
    // an amber BELOW and a red ABOVE side by side, which one palette entry
    // cannot say, and the jewel it uses is built a little differently from the
    // small panel indicator: a drop shadow under the bezel, a wider glow, an
    // unlit state tinted from its own colour rather than a flat grey, and a
    // highlight that grows with the lamp instead of staying at indicator size.
    //
    // Every field is optional and defaults to the indicator, so the callers that
    // want a plain palette LED say nothing and get exactly what they had.
    struct LedStyle
    {
        ImU32 onColor = 0;          // 0 = pal.ledOn
        ImU32 glowColor = 0;        // 0 = pal.ledGlow
        ImU32 offColor = 0;         // 0 = pal.ledOff, unless offFromOnColor
        float bezelRadiusAdd = 2.5f;
        float rimRadiusAdd = 1.0f;
        float glowRadiusAdd = 5.0f;
        float dropShadowRadiusAdd = 0.0f;   // 0 = no drop shadow under the bezel
        ImU32 bezelColor = IM_COL32(60, 60, 62, 255);
        float highlightScale = 1.0f;        // scales the lit highlight's offset and size
        ImU32 highlightColor = IM_COL32(255, 215, 205, 230);
        bool offFromOnColor = false;        // unlit jewel = a third of its lit colour
        bool offHighlight = false;          // a faint glint even when unlit
    };

    void led(ImDrawList* dl, float x, float y, bool on, float r = 5.0f) const
    {
        led(dl, x, y, on, r, LedStyle{});
    }

    void led(ImDrawList* dl, float x, float y, bool on, float r, const LedStyle& style) const
    {
        const ImVec2 c = P(x, y);
        const ImU32 onColor = style.onColor != 0 ? style.onColor : pal.ledOn;
        const ImU32 glowColor = style.glowColor != 0 ? style.glowColor : pal.ledGlow;

        if (style.dropShadowRadiusAdd > 0.0f)
            dl->AddCircleFilled(ImVec2(c.x + 1.0f * s, c.y + 1.5f * s),
                                (r + style.dropShadowRadiusAdd) * s, IM_COL32(0, 0, 0, 120), 24);

        dl->AddCircleFilled(c, (r + style.bezelRadiusAdd) * s, style.bezelColor, 20);
        dl->AddCircleFilled(c, (r + style.rimRadiusAdd) * s, IM_COL32(0, 0, 0, 255), 20);
        if (on)
        {
            dl->AddCircleFilled(c, (r + style.glowRadiusAdd) * s, glowColor, 20);
            dl->AddCircleFilled(c, r * s, onColor, 20);
            const float h = style.highlightScale;
            dl->AddCircleFilled(ImVec2(c.x - 1.5f * h * s, c.y - 1.5f * h * s), 1.6f * h * s,
                                style.highlightColor, 10);
        }
        else
        {
            ImU32 offColor = style.offColor != 0 ? style.offColor : pal.ledOff;
            if (style.offFromOnColor)
                offColor = IM_COL32((onColor & 0xFF) / 3, ((onColor >> 8) & 0xFF) / 3,
                                    ((onColor >> 16) & 0xFF) / 3, 255);
            dl->AddCircleFilled(c, r * s, offColor, 20);
            if (style.offHighlight)
                dl->AddCircleFilled(ImVec2(c.x - 1.5f * style.highlightScale * s,
                                           c.y - 1.5f * style.highlightScale * s),
                                    1.2f * style.highlightScale * s,
                                    IM_COL32(255, 255, 255, 60), 12);
        }
    }

    static float knobAngle(float t) { return (-135.0f + 270.0f * t) * kPi / 180.0f; }

    //--- value read-out bubble + inline text entry ---------------------------
    // JUCE-style pop-out: a light rounded pill with a little pointer, placed to
    // the RIGHT of the knob (flips left near the viewport edge). Shown while a
    // knob is hovered/dragged instead of a cramped label above it.
    //
    // Takes NO draw list: the bubble always goes on the FOREGROUND list. The UI
    // is split into non-overlapping layer windows to stay under ImGui's
    // 64k-vertex-per-window limit, so anything on a window draw list is overdrawn
    // by widgets submitted later in that same window (e.g. an adjacent knob paints
    // over a hovered knob's bubble). The foreground list is composited after every
    // window, so it always wins the z-order.
    //
    // CONSEQUENCE for callers: the bubble is NOT clipped by the caller's window or
    // by any active PushClipRect, and it is NOT hidden by a scrim drawn on a window
    // list. A modal/overlay must therefore stop the knob being hovered in the first
    // place — submit a full-window InvisibleButton BEFORE the controls so it wins
    // ImGui's hover race (see FourKEQUI's "modalblock").
    // The value bubble's text size in design pixels (12 unless a plugin asks for more: Multi-Comp 2 sets its
    // readability floor, 17).
    void setValueBubbleTextSize(float size) noexcept { bubbleTextSize = size; }

    void valueBubble(float cx, float cy, float r, const char* txt) const
    {
        ImDrawList* dl = ImGui::GetForegroundDrawList();
        const float fs = bubbleTextSize * s;
        ImFont* font = pickFont(fs);
        const ImVec2 ts = font->CalcTextSizeA(fs, FLT_MAX, 0.0f, txt);
        const float padX = 7.0f * s, padY = 4.0f * s, gap = 7.0f * s, tail = 5.0f * s;
        const ImVec2 kc = P(cx, cy);
        const float halfH = ts.y * 0.5f + padY;
        const float bw = ts.x + 2.0f * padX;

        // Default to the right; flip left if it would spill past the VIEWPORT edge.
        // Not the window edge: the bubble lives on the foreground list and is no
        // longer clipped by the window, and the layer windows the UI is split into
        // can be a fraction of the viewport width -- testing against those fired the
        // flip on knobs sitting nowhere near the plugin's real right edge.
        const ImGuiViewport* vp = ImGui::GetMainViewport();
        const float winR = vp->Pos.x + vp->Size.x;
        bool left = (kc.x + r * s + gap + bw + tail) > (winR - 4.0f * s);

        ImVec2 bmin, bmax;
        if (!left) { bmin = ImVec2(kc.x + r * s + gap, kc.y - halfH); bmax = ImVec2(bmin.x + bw, kc.y + halfH); }
        else       { const float rx = kc.x - r * s - gap; bmin = ImVec2(rx - bw, kc.y - halfH); bmax = ImVec2(rx, kc.y + halfH); }

        // The foreground list clips to the whole viewport, not the current window
        // (which used to clip the bubble). Shift the pill back on-screen if a knob
        // near a viewport edge would push it past the edge.
        const float pad = 2.0f * s;
        const float vx0 = vp->Pos.x + pad, vy0 = vp->Pos.y + pad;
        const float vx1 = vp->Pos.x + vp->Size.x - pad, vy1 = vp->Pos.y + vp->Size.y - pad;
        float dx = 0.0f, dy = 0.0f;
        if      (bmin.x < vx0) dx = vx0 - bmin.x;
        else if (bmax.x > vx1) dx = vx1 - bmax.x;
        if      (bmin.y < vy0) dy = vy0 - bmin.y;
        else if (bmax.y > vy1) dy = vy1 - bmax.y;
        bmin.x += dx; bmax.x += dx; bmin.y += dy; bmax.y += dy;

        // The viewport shift above can move the pill to the opposite side of the knob
        // from where `left` was chosen against the viewport edge. Re-derive the pointer
        // side from the FINAL pill position relative to the knob so the tail always
        // attaches to the edge that faces the knob (main-viewport space throughout).
        left = kc.x > 0.5f * (bmin.x + bmax.x);

        const float rad = halfH;
        const ImU32 bg = IM_COL32(246, 247, 249, 255), edge = IM_COL32(0, 0, 0, 70), ink = IM_COL32(22, 22, 24, 255);
        // pointer tail toward the knob, kept attached to the (possibly shifted) pill
        const float ty = kc.y < bmin.y + tail ? bmin.y + tail : (kc.y > bmax.y - tail ? bmax.y - tail : kc.y);
        if (!left)
            dl->AddTriangleFilled(ImVec2(bmin.x - tail, ty), ImVec2(bmin.x + 1.0f * s, ty - tail),
                                  ImVec2(bmin.x + 1.0f * s, ty + tail), bg);
        else
            dl->AddTriangleFilled(ImVec2(bmax.x + tail, ty), ImVec2(bmax.x - 1.0f * s, ty - tail),
                                  ImVec2(bmax.x - 1.0f * s, ty + tail), bg);
        dl->AddRectFilled(bmin, bmax, bg, rad);
        dl->AddRect(bmin, bmax, edge, rad, 0, 1.0f * s);
        dl->AddText(font, fs, ImVec2(bmin.x + padX, 0.5f * (bmin.y + bmax.y) - ts.y * 0.5f), ink, txt);
    }

    // Open the inline editor on the knob `id`, seeded with its current value.
    //
    // CALL ORDER: a caller's own entry target (a read-out that opens the field)
    // must be submitted BEFORE the knob() it belongs to. A second click on it then
    // reaches here before the field reacts to the click, so the field stays open
    // and keeps what was typed (see valueEdit).
    void openValueEdit(const char* id, float curValue, const char* seedText = nullptr) noexcept
    {
        char seed[sizeof(valueEditBuf_)];
        if (seedText != nullptr)
            std::snprintf(seed, sizeof(seed), "%s", seedText);
        else
            std::snprintf(seed, sizeof(seed), "%.4g", (double) curValue);
        // Asked again for the field that is open: keep its text, take focus back.
        if (valueEditId_ == id)
        {
            valueEditFocus_ = true;
            return;
        }
        // Another knob's field is open. It commits or closes on this same click
        // when it draws, and this one opens then (closeValueEdit). Opening now
        // would overwrite its text first whenever it is drawn later in the frame.
        if (!valueEditId_.empty())
        {
            valueEditPendingId_ = id;
            std::memcpy(valueEditPendingSeed_, seed, sizeof(seed));
            valueEditPendingFrame_ = ImGui::GetFrameCount();
            return;
        }
        startValueEdit(id, seed);
    }
    bool isEditingValue(const char* id) const noexcept { return valueEditId_ == id; }
    void cancelValueEditFor(const char* id) noexcept
    {
        if (valueEditPendingId_ == id) valueEditPendingId_.clear();
        if (valueEditId_ == id) closeValueEdit();
    }
    void cancelValueEdit() noexcept
    {
        valueEditId_.clear();
        valueEditInvalid_ = false;
        valueEditFocus_ = false;
        valueEditPendingId_.clear();
    }

    // Draw the inline InputText over knob `id` when it is being edited. Returns
    // true and writes the parsed number to outValue on commit (Enter / focus
    // loss). Escape cancels. Caller clamps and applies to the parameter.
    //
    // NOTE: unlike valueBubble, this CANNOT move to the foreground draw list.
    // InputText is an interactive item: it has to be submitted into a real window
    // so it gets an ID-stack entry, keyboard focus/nav, a clip rect and hover
    // registration. A foreground draw list is raw geometry with none of that, so
    // there is nowhere to put an editable field on it.
    //
    // It therefore still carries the overpaint hazard valueBubble escaped: it is
    // drawn into the caller's window at the point knob() is called, so anything
    // that window submits AFTERWARDS paints over it. Only one knob can be in edit
    // mode at a time (valueEditId_ is a single id), so the exposure is limited to
    // whatever the caller draws after that one knob in that one window.
    //
    // CALLER RULE: within a layer window, submit knobs after the panel art they
    // sit on, and do not draw opaque chrome over a knob's own cell later in the
    // same window. If a layout ever needs that, split the offending chrome into an
    // earlier window rather than reordering the knob (the knob must stay ahead of
    // any modal blocker — see the valueBubble note above).
    bool valueEdit(const char* id, float cx, float cy, float /*r*/, float& outValue,
                   bool (*parseText)(const char*, uint32_t, void*, float&) = nullptr,
                   uint32_t param = 0, void* parseContext = nullptr)
    {
        if (valueEditId_ != id)
            return false;
        const ImVec2 c = P(cx, cy);
        const float w = (parseText != nullptr ? 96.0f : 58.0f) * s, h = 22.0f * s;
        ImGui::SetCursorScreenPos(ImVec2(c.x - w * 0.5f, c.y - h * 0.5f));
        ImGui::SetNextItemWidth(w);
        ImGui::PushStyleColor(ImGuiCol_FrameBg, valueEditInvalid_ ? IM_COL32(255, 205, 205, 255)
                                                                  : IM_COL32(246, 247, 249, 255));
        ImGui::PushStyleColor(ImGuiCol_Text, IM_COL32(22, 22, 24, 255));
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(4.0f * s, 3.0f * s));
        // Set on the frame the field opens and on a re-open (openValueEdit).
        const bool reopened = valueEditFocus_;
        if (valueEditFocus_) { ImGui::SetKeyboardFocusHere(); valueEditFocus_ = false; }
        char wid[48]; std::snprintf(wid, sizeof(wid), "##ve_%s", id);
        const bool entered = ImGui::InputText(wid, valueEditBuf_, sizeof(valueEditBuf_),
            ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_AutoSelectAll);
        if (ImGui::IsItemEdited()) valueEditInvalid_ = false;   // no longer the text that was refused
        const bool edited = ImGui::IsItemDeactivatedAfterEdit();
        const bool deactivated = ImGui::IsItemDeactivated();
        const bool escaped = ImGui::IsKeyPressed(ImGuiKey_Escape, false);
        ImGui::PopStyleVar();
        ImGui::PopStyleColor(2);
        if (valueEditInvalid_)
        {
            // The text the field opened with is one the control takes, in its own unit.
            char refusal[sizeof(valueEditSeed_) + 32];
            std::snprintf(refusal, sizeof(refusal), "Not understood. Example: %s", valueEditSeed_);
            valueBubble(cx, cy, 0.5f * w / s, refusal);
        }
        // Escape wins over deactivation: InputText can report both in the same
        // frame, and committing here would turn a cancel into an edit.
        if (escaped)
        {
            closeValueEdit();
            return false;
        }
        // A second click on the caller's entry target took focus from the field
        // to ask for the field again (openValueEdit): not a click-away. Keep the
        // field and its text; it takes focus back on the next frame.
        if (reopened && deactivated)
            return false;
        // Enter, or focus leaving the field, commits whatever differs from the
        // seed. The text decides, not ImGui's edited flag: that restarts each
        // time a re-open re-activates the field, while the text is kept.
        if (!entered && !deactivated)
            return false;
        // Committing the seed text (untouched, or edited back to it) is no edit: parsing the rounded seed back would
        // move the value.
        if (std::strcmp(valueEditBuf_, valueEditSeed_) == 0)
        {
            closeValueEdit();
            return false;
        }
        float parsed = 0.0f;
        bool valid;
        if (parseText != nullptr)
            valid = parseText(valueEditBuf_, param, parseContext, parsed);
        else
        {
            // Existing consumers seed with locale-sensitive snprintf. Keep
            // their matching parser; custom unit entry opts into its own
            // locale-independent seed/parser pair.
            char* end = nullptr;
            parsed = std::strtof(valueEditBuf_, &end);
            valid = end != valueEditBuf_ && duskdaf::value_text::finiteFloat(parsed);
            while (valid && *end != '\0')
            {
                if (*end != ' ' && *end != '\t') valid = false;
                ++end;
            }
        }
        if (valid)
        {
            closeValueEdit();
            outValue = parsed;
            return true;
        }
        // Text that does not parse keeps the field open, marked, with a word beside
        // it (above). A fresh attempt (Enter, or an edit followed by a click away)
        // also keeps the focus.
        valueEditInvalid_ = true;
        if (entered || edited) ImGui::SetKeyboardFocusHere(-1);
        return false;
    }

    // Chrome knob bound to value (mutated in place). fmt/suffix control the
    // hover readout (e.g. "%.1f"/" dB"). Returns true if the value changed.
    // bodyless=true skips the tick ring + knob body/pointer so the caller can
    // render its own body (e.g. the brushed-metal 4K knob) while this still owns
    // all gestures (drag / shift-fine / wheel / double-click-type / Cmd-reset)
    // plus the value bubble + inline editor.
    // Opt-in extras (all default-off so existing callers are unchanged):
    //   persistent      : draw the value under the knob even when not hovered
    //   tooltip         : ImGui::SetTooltip text on hover
    //   rightClickReset : right-click resets to default (in addition to Cmd-click)
    //   dispMul/dispAdd : the read-out / type-entry value is (value*dispMul+dispAdd)
    //                     so e.g. a 0..100 bias can read as relative -50..+50.
    //   nameOnHover     : opt-in bubble policy (Sunset Circuits) — an eligible
    //                     resting hover shows `name` instead of the value.
    //                     Default false keeps the fleet's value-on-hover behaviour.
    //   bubbleOnActiveOnly: suppress the resting hover bubble while preserving an
    //                     otherwise-eligible live value bubble during a drag.
    //   omitCenterTick: omit the 12-o'clock scale tick when a caller places a
    //                   fixed triangle there as the scale marker.
    //   toDisplay/fromDisplay: optional nonlinear display transforms. The knob
    //                   still renders and gestures in [minV,maxV], while its
    //                   readout and typed entry use the transformed domain.
    //   dragInDisplayDomain: opt into gestures and wheel steps in the transformed
    //                   domain (for example, equal Hz per pixel on a tapered host
    //                   parameter). The value sent to the host remains [minV,maxV].
    //   valueEditPosition: optional inline field center in panel coordinates,
    //                   for a readout placed outside the knob (copied per call).
    bool knob(const char* id, uint32_t param, float minV, float maxV,
              float cx, float cy, float radius, float& value, float defaultVal,
              bool stepped = false, bool panelTicks = true,
              const char* fmt = "%.2f", const char* suffix = "",
              ImU32 faceColor = 0, bool bodyless = false,
              bool persistent = false, const char* tooltip = nullptr,
              bool rightClickReset = false, float dispMul = 1.0f, float dispAdd = 0.0f,
              const char* name = nullptr,
              bool contextMenu = false, const char* overrideText = nullptr,
              bool hasExternalReadout = false,
              float dispMin = 0.0f, float dispMax = 0.0f,
              bool nameOnHover = false,
              bool doubleClickReset = false,
              float persistentTextSize = 9.5f,
              bool bubbleOnActiveOnly = false,
              bool omitCenterTick = false,
              float (*toDisplay)(float, uint32_t, void*) = nullptr,
              float (*fromDisplay)(float, uint32_t, void*) = nullptr,
              void* displayContext = nullptr,
              bool dragInDisplayDomain = false,
              bool (*parseText)(const char*, uint32_t, void*, float&) = nullptr,
              const ImVec2* valueEditPosition = nullptr)
    {
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const float R  = radius * s;
        const ImVec2 c = P(cx, cy);
        const float range = maxV - minV;
        bool changed = false;
        const auto displayValue = [=](float v) {
            return toDisplay != nullptr ? toDisplay(v, param, displayContext)
                                        : v * dispMul + dispAdd;
        };
        const auto valueFromDisplay = [=](float v) {
            return fromDisplay != nullptr
                ? fromDisplay(v, param, displayContext)
                : (v - dispAdd) / (dispMul != 0.0f ? dispMul : 1.0f);
        };
        const float dragMinimum = dragInDisplayDomain ? displayValue(minV) : minV;
        const float dragMaximum = dragInDisplayDomain ? displayValue(maxV) : maxV;
        // The coordinate a gesture starts from, inside the drag domain: a value beyond the travel (a host range wider
        // than the knob's, as the BUS dials keep for older sessions) starts at the end it lies beyond.
        const auto dragCoordinateOf = [&](float v) {
            const float coordinate = dragInDisplayDomain ? displayValue(v) : v;
            return coordinate < dragMinimum ? dragMinimum : (coordinate > dragMaximum ? dragMaximum : coordinate);
        };
        const auto beginDragValue = [&]() { dragValue = dragCoordinateOf(value); };

        // While its inline field is open the knob submits no button at all. The
        // field sits over the knob, and ImGui gives a click to the item submitted
        // first: the field would close and a drag start with no host gesture
        // opened. A disabled button is no help, because ImGui still lets it claim
        // the hover. Every gesture below is skipped while editing anyway.
        const bool editing = (valueEditId_ == id);
        bool hovered = false, pressed = false, active = false;
        ImGuiID item = 0;
        if (!editing)
        {
            ImGui::SetCursorScreenPos(ImVec2(c.x - R, c.y - R));
            ImGui::InvisibleButton(id, ImVec2(2.0f * R, 2.0f * R));
            item    = ImGui::GetItemID();
            hovered = ImGui::IsItemHovered();
            pressed = itemPressed();
            if (ImGui::IsItemActivated()) pressedItem_ = pressed ? item : 0;
            active  = ImGui::IsItemActive() && pressedItem_ == item;
            if (tooltip != nullptr && !active
                && ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip))
                ImGui::SetTooltip("%s", tooltip);
        }

        const bool modKey = resetModifierHeld();
        if (!editing)
        {
            if (pressed)
            {
                if (modKey) // reset, no drag
                {
                    host->beginEdit(param); value = defaultVal; beginDragValue();
                    host->setParam(param, value); host->endEdit(param); changed = true;
                    modResetActive_ = true;
                }
                else { host->beginEdit(param); beginDragValue(); modResetActive_ = false; }
            }
            if (active && !modResetActive_)
            {
                const auto& io = ImGui::GetIO();
                // Activation can share a frame with pointer movement before the press.
                const float deltaY = pressed
                    ? io.MousePos.y - io.MouseClickedPos[0].y : io.MouseDelta.y;
                // Only movement edits. A press alone would write the value back through the drag domain: a value
                // beyond a display domain narrower than the host range (a dial's travel) would jump to its end,
                // and any other could come back a rounding step off.
                // A coordinate pinned at an end of the drag domain edits nothing either: a value beyond the travel
                // stays put while the drag pushes it further out.
                const float dragFrom = dragValue;
                if (deltaY != 0.0f)
                {
                    dragValue = dragKnobCoordinate(dragValue, deltaY,
                                                   dragMinimum, dragMaximum,
                                                   ImGui::GetIO().KeyShift);
                    if (stepped && dragInDisplayDomain) dragValue = std::round(dragValue);
                }
                if (dragValue != dragFrom)
                {
                    float nv = dragInDisplayDomain ? valueFromDisplay(dragValue) : dragValue;
                    nv = nv < minV ? minV : (nv > maxV ? maxV : nv);
                    if (stepped && !dragInDisplayDomain) nv = std::round(nv);
                    if (nv != value) { value = nv; host->setParam(param, nv); changed = true; }
                }
            }
            if (ImGui::IsItemDeactivated() && pressedItem_ == item)
            { if (!modResetActive_) host->endEdit(param); modResetActive_ = false; }

            if (!modKey && (hovered || active) && ImGui::IsMouseDoubleClicked(0))
            {
                // Most plugin users expect a double-click to restore the default.
                // Keep the historical type-entry gesture as the default so the
                // shared fleet is unchanged; hardware-style panels opt into reset
                // and retain discoverable type entry in the right-click menu.
                if (doubleClickReset)
                {
                    value = defaultVal;
                    beginDragValue();
                    host->setParam(param, value);
                    host->endEdit(param);
                    changed = true;
                    modResetActive_ = true;
                }
                else
                {
                    openValueEdit(id, displayValue(value), parseText != nullptr ? overrideText : nullptr);
                    host->endEdit(param); // close the gesture the press opened
                }
            }
            // Wheel is its own branch (not gated by the double-click check) so a
            // scroll frame is never dropped — requires the host window to carry
            // ImGuiWindowFlags_NoScrollWithMouse so the window doesn't eat it.
            if (hovered && !active)
            {
                const float wheel = ImGui::GetIO().MouseWheel;
                if (wheel != 0.0f)
                {
                    const float dragRange = dragMaximum - dragMinimum;
                    const float wheelStep = ImGui::GetIO().KeyShift
                        ? dragRange * 0.004f : dragRange * 0.02f;
                    const float wheelFrom = dragCoordinateOf(value);
                    const float steps = wheelSteps(item, wheel);   // asked for every knob: another one ends the gesture
                    float wheelValue = wheelFrom + (stepped ? steps : wheel * wheelStep);
                    wheelValue = wheelValue < dragMinimum ? dragMinimum
                        : (wheelValue > dragMaximum ? dragMaximum : wheelValue);
                    if (stepped && dragInDisplayDomain) wheelValue = std::round(wheelValue);
                    float nv = dragInDisplayDomain ? valueFromDisplay(wheelValue) : wheelValue;
                    nv = nv < minV ? minV : (nv > maxV ? maxV : nv);
                    if (stepped && !dragInDisplayDomain) nv = std::round(nv);
                    // As for a drag: a wheel step pushing a coordinate pinned at an end edits nothing.
                    if (wheelValue != wheelFrom && nv != value)
                    {
                        host->beginEdit(param); value = nv;
                        host->setParam(param, nv); host->endEdit(param); changed = true;
                    }
                }
            }
            // Immediate right-click reset (legacy callers). Suppressed when a context
            // menu is requested — that path owns the right button instead.
            if (rightClickReset && !contextMenu && hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Right))
            {
                host->beginEdit(param); value = defaultVal;
                host->setParam(param, value); host->endEdit(param); changed = true;
            }
            // Right-click context menu: discoverable Reset / Type-value fallback. Keyed
            // to the knob's InvisibleButton (still the last-submitted item here). Not
            // during a drag: a popup takes the held item's active state without its
            // release, so the gesture the press began would never end.
            if (contextMenu && !active)
            {
                char pid[48]; std::snprintf(pid, sizeof(pid), "##ctx_%s", id);
                if (ImGui::BeginPopupContextItem(pid))
                {
                    if (ImGui::MenuItem("Reset to default"))
                    {
                        host->beginEdit(param); value = defaultVal;
                        host->setParam(param, value); host->endEdit(param); changed = true;
                    }
                    if (ImGui::MenuItem("Type value..."))
                        openValueEdit(id, displayValue(value), parseText != nullptr ? overrideText : nullptr);
                    ImGui::EndPopup();
                }
            }
        }

        // Pointer angle normally maps `value` across the drag range [minV,maxV]. Gain-link
        // drives the OUTPUT knob in an effective domain whose DRAG range slides with the
        // linked source (so the trim stays fully editable) — mapping the pointer against
        // that sliding range would cancel the slide and the knob would never turn. A caller
        // that needs the pointer to reflect the ABSOLUTE effective value passes a FIXED
        // [dispMin,dispMax]; the pointer then rotates as the source moves. Off when dispMax<=dispMin.
        const bool  useDisp = dispMax > dispMin;
        const float tMin    = useDisp ? dispMin : minV;
        const float tRange  = useDisp ? (dispMax - dispMin) : range;
        float t = tRange > 0.0f ? (value - tMin) / tRange : 0.0f;
        t = t < 0.0f ? 0.0f : (t > 1.0f ? 1.0f : t);

        if (panelTicks && !bodyless)
            for (int i = 0; i <= 10; ++i)
            {
                if (omitCenterTick && i == 5)
                    continue;
                const float a = knobAngle((float)i / 10.0f);
                const ImVec2 dir(std::sin(a), -std::cos(a));
                dl->AddLine(ImVec2(c.x + dir.x * (R + 2.5f * s), c.y + dir.y * (R + 2.5f * s)),
                            ImVec2(c.x + dir.x * (R + 6.5f * s), c.y + dir.y * (R + 6.5f * s)),
                            pal.whiteDim, 1.3f * s);
            }

        if (bodyless)
        {
            // caller renders the body; we own only gestures + value read-out
        }
        else if (faceColor == 0)
        {
            // chrome knob (Tape Echo style)
            dl->AddCircleFilled(c, R, IM_COL32(70, 70, 73, 255), 48);
            dl->AddCircleFilled(c, R * 0.97f, IM_COL32(128, 128, 132, 255), 48);
            for (int i = 0; i < 24; ++i)
            {
                const float a = (float)i / 24.0f * 2.0f * kPi;
                const ImVec2 dir(std::sin(a), -std::cos(a));
                dl->AddLine(ImVec2(c.x + dir.x * R * 0.82f, c.y + dir.y * R * 0.82f),
                            ImVec2(c.x + dir.x * R * 0.97f, c.y + dir.y * R * 0.97f),
                            IM_COL32(55, 55, 58, 130), 1.4f * s);
            }
            const float capR = R * 0.72f;
            dl->AddCircleFilled(c, capR, IM_COL32(96, 97, 100, 255), 40);
            dl->AddCircleFilled(ImVec2(c.x - capR * 0.15f, c.y - capR * 0.20f), capR * 0.93f, IM_COL32(176, 178, 182, 255), 40);
            dl->AddCircleFilled(ImVec2(c.x - capR * 0.25f, c.y - capR * 0.32f), capR * 0.55f, IM_COL32(225, 227, 231, 150), 40);
            dl->AddCircleFilled(c, capR * 0.42f, IM_COL32(158, 160, 164, 255), 40);
            dl->AddCircle(c, capR, IM_COL32(20, 20, 20, 255), 40, 1.4f * s);
            const float a = knobAngle(t);
            const ImVec2 dir(std::sin(a), -std::cos(a));
            dl->AddLine(ImVec2(c.x + dir.x * capR * 0.15f, c.y + dir.y * capR * 0.15f),
                        ImVec2(c.x + dir.x * capR * 0.95f, c.y + dir.y * capR * 0.95f),
                        IM_COL32(25, 25, 27, 255), 3.0f * s);
        }
        else
        {
            // console knob (4K style): dark body, colored face, white pointer
            dl->AddCircleFilled(c, R, IM_COL32(18, 18, 20, 255), 48);
            dl->AddCircleFilled(c, R * 0.86f, IM_COL32(40, 40, 43, 255), 48);
            dl->AddCircleFilled(c, R * 0.62f, faceColor, 44);
            // top-left sheen
            dl->AddCircleFilled(ImVec2(c.x - R * 0.18f, c.y - R * 0.22f), R * 0.34f, IM_COL32(255, 255, 255, 38), 32);
            dl->AddCircle(c, R * 0.62f, IM_COL32(0, 0, 0, 140), 44, 1.2f * s);
            dl->AddCircle(c, R, IM_COL32(0, 0, 0, 255), 48, 1.4f * s);
            const float a = knobAngle(t);
            const ImVec2 dir(std::sin(a), -std::cos(a));
            dl->AddLine(c, ImVec2(c.x + dir.x * R * 0.82f, c.y + dir.y * R * 0.82f),
                        IM_COL32(245, 245, 245, 255), 2.4f * s);
            dl->AddCircleFilled(c, R * 0.10f, IM_COL32(245, 245, 245, 255), 12);
        }

        float typed;
        if (valueEdit(id, valueEditPosition ? valueEditPosition->x : cx,
                      valueEditPosition ? valueEditPosition->y : cy,
                      radius, typed, parseText, param, displayContext))
        {
            if (parseText == nullptr)
                typed = valueFromDisplay(typed); // display -> actual
            typed = typed < minV ? minV : (typed > maxV ? maxV : typed);
            if (stepped) typed = std::round(typed);
            if (typed != value)
            {
                host->beginEdit(param); value = typed;
                host->setParam(param, value); host->endEdit(param); changed = true;
            }
        }
        else if ((hovered || active) && valueEditId_ != id
                 && !persistent && !hasExternalReadout
                 && (!bubbleOnActiveOnly || active))
        {
            // Floating value bubble — by default only for knobs with NO other live
            // readout. Knobs that already show their value beneath them (persistent,
            // or a caller-drawn external readout) suppress it to avoid a duplicate
            // number while dragging, and the hover/drag read-out ALWAYS shows the
            // value (the knob's name is already labelled above it). Drawn to the
            // FOREGROUND draw list so it is never occluded by knobs / dividers
            // drawn after this one.
            //
            // `nameOnHover` (opt-in; Sunset Circuits) selects the other content
            // policy: an eligible resting hover shows the parameter NAME, while
            // a drag still shows the value.
            char buf[48], num[32] = {};
            // Resting hover under the nameOnHover policy: the bubble text is the
            // parameter name, so the numeric formatting below is skipped entirely.
            const bool showName = nameOnHover && !active && name != nullptr;
            if (showName)
                std::snprintf(buf, sizeof(buf), "%s", name);
            else if (overrideText != nullptr)
                std::snprintf(buf, sizeof(buf), "%s", overrideText);
            else if (active)
            {
                // Dragging: show the value at the fine-drag step's resolution so
                // shift-fine can land on values the resting readout rounds away
                // (e.g. -2.0 dB at rest, -1.97 dB mid-drag). Precision follows the
                // fine step (0.0008 * range in display units), not a fixed count.
                const float coordinateStep = 0.0008f * range;
                float adjacent = std::min(maxV, value + coordinateStep);
                if (adjacent == value) adjacent = std::max(minV, value - coordinateStep);
                const float fineStep = std::fabs(displayValue(adjacent) - displayValue(value));
                const int d = dragDecimalPlaces(fineStep, fmt);
                // resting precision from fmt (digits after the '.'); never show FEWER
                // decimals than at rest -> if fine-step isn't finer, leave as-is.
                const int restD = restingDecimalPlaces(fmt);
                if (d <= restD)
                    std::snprintf(num, sizeof(num), fmt, displayValue(value));
                else
                {
                    const bool plus = std::strchr(fmt, '+') != nullptr;
                    char f2[8]; std::snprintf(f2, sizeof(f2), plus ? "%%+.%df" : "%%.%df", d);
                    std::snprintf(num, sizeof(num), f2, displayValue(value));
                }
            }
            else   // hovering only -> value at resting precision
                std::snprintf(num, sizeof(num), fmt, displayValue(value));
            if (overrideText == nullptr && !showName)
            {
                dropNegativeZero(num, std::strchr(fmt, '+') != nullptr);
                std::snprintf(buf, sizeof(buf), "%s%s", num, suffix);
            }
            valueBubble(cx, cy, radius, buf);
        }
        if (persistent && valueEditId_ != id)
        {
            char buf[48], num[32];
            if (overrideText != nullptr)
                std::snprintf(buf, sizeof(buf), "%s", overrideText);
            else
            {
                std::snprintf(num, sizeof(num), fmt, displayValue(value));
                dropNegativeZero(num, std::strchr(fmt, '+') != nullptr);
                std::snprintf(buf, sizeof(buf), "%s%s", num, suffix);
            }
            // Brighten the resting readout while the knob is active so the live
            // value stays legible during a drag (it replaces the value bubble).
            text(dl, cx, cy + radius + 8.0f, persistentTextSize,
                 active ? pal.white : pal.whiteDim, buf, 0);
        }
        return changed;
    }

    void knobLabel(ImDrawList* dl, float cx, float topY, const char* l1, const char* l2 = nullptr) const
    {
        text(dl, cx, topY, 11.0f, pal.white, l1, 0, true);
        if (l2 != nullptr) text(dl, cx, topY + 12.0f, 11.0f, pal.white, l2, 0, true);
        const float ty = topY + (l2 != nullptr ? 25.0f : 14.0f);
        dl->AddTriangleFilled(P(cx - 4.0f, ty), P(cx + 4.0f, ty), P(cx, ty + 6.0f), pal.white);
    }

    // Momentary/latching toggle button. Flips value between 0 and 1. Returns
    // true if toggled this frame. Lit, its outline and lamp are red unless the
    // caller names their colours: red reads as a warning, which suits a
    // switch that takes something away and not one that adds it.
    bool toggle(const char* id, uint32_t param, float x0, float y0, float x1, float y1,
                float& value, const char* label, ImU32 onOutline = 0, ImU32 onLamp = 0)
    {
        const bool on = value > 0.5f;
        const ImVec2 b0 = P(x0, y0), b1 = P(x1, y1);
        ImGui::SetCursorScreenPos(b0);
        ImGui::InvisibleButton(id, ImVec2(b1.x - b0.x, b1.y - b0.y));
        bool toggled = false;
        if (ImGui::IsItemClicked())
        {
            const float nv = on ? 0.0f : 1.0f;
            host->beginEdit(param); value = nv; host->setParam(param, nv); host->endEdit(param);
            toggled = true;
        }
        ImDrawList* dl = ImGui::GetWindowDrawList();
        dl->AddRectFilled(b0, b1, IM_COL32(40, 40, 43, 255), 3.0f * s);
        const ImU32 outline = onOutline != 0 ? onOutline : IM_COL32(200, 60, 45, 255);
        dl->AddRect(b0, b1, on ? outline : IM_COL32(90, 90, 94, 255), 3.0f * s, 0, 1.4f * s);
        if (on) dl->AddCircleFilled(P(x0 + 7.0f, 0.5f * (y0 + y1)), 2.6f * s, onLamp != 0 ? onLamp : pal.ledOn, 12);
        text(dl, 0.5f * (x0 + x1) + 6.0f, y0 + 0.30f * (y1 - y0), 10.0f,
             on ? pal.white : pal.whiteDim, label, 0, on);
        return toggled;
    }

    //--- bottom-right window resize grip -------------------------------------
    // AUv2 hosts (Logic above all) never hand a plugin window a resize handle of
    // their own, so a resizable UI has to draw its own and resize itself. This is
    // the DAF counterpart of what plugins/shared/ScalableEditorHelper does for the
    // JUCE plugins via juce::ResizableCornerComponent.
    //
    // winW/winH are WINDOW space -- the UI's getWidth()/getHeight() -- not design
    // space, so the grip stays welded to the real corner even when an off-aspect
    // window letterboxes the design box. Its own size still tracks the panel scale.
    //
    // Aspect is locked. The pointer delta is projected onto the design diagonal
    // (least-squares fit of the single step t for which the box grows by
    // t*designW x t*designH), so both axes drive one uniform scale, which is then
    // clamped to [minScale, maxScale] of the design size. minScale must match the
    // minimum handed to setGeometryConstraints(designW, designH, true): DAF clamps
    // the window to that and re-derives the aspect from the same ratio, and a grip
    // that disagreed would just fight the window.
    //
    // UNITS, measured not assumed: DGL/pugl report window sizes in BACKING PIXELS
    // (a 900x320-point plugin window on a 2x display reports 1800x640), and neither
    // UI::getScaleFactor() nor Window::getScaleFactor() exposes that factor -- both
    // read 1.0 under AU. So the scale here, like DAF's own constraint, is in device
    // pixels: on a 2x display [1.0, 3.0] spans 450..1350 points, i.e. half to 1.5x
    // the nominal window, with the design always drawn at >= 1 device pixel per
    // design pixel. Change the bounds if a plugin wants a different physical range;
    // there is no way to express one in points from inside the UI.
    //
    // CALLER RULES:
    //  - submit this LAST in the frame: it has to win ImGui's hover race against
    //    anything it overlaps, and it should paint over it.
    //  - apply width/height AFTER ImGui::End(), never mid-window -- a host may run
    //    the resize (and therefore the window's event handling) synchronously.
    //  - map `hot` onto a real cursor yourself; the DAF-Widgets ImGui backend has
    //    no cursor support, so the ImGui::SetMouseCursor() below is advisory only.
    ResizeGripState resizeGrip(ImDrawList* dl, float winW, float winH,
                               float designW, float designH,
                               float minScale = 1.0f, float maxScale = 3.0f)
    {
        ResizeGripState st;
        if (designW <= 0.0f || designH <= 0.0f)
            return st;

        const float g = 14.0f * s;                     // hotspot == painted area
        ImGui::SetCursorScreenPos(ImVec2(winW - g, winH - g));
        ImGui::InvisibleButton("##duskresizegrip", ImVec2(g, g));
        const bool hovered = ImGui::IsItemHovered();
        const bool active  = ImGui::IsItemActive();
        st.hot = hovered || active;
        if (st.hot)
            ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeNWSE);

        // Anchor the gesture to the scale at press time and drive it from the
        // absolute pointer delta. setSize() is asynchronous (DAF: "will not change
        // the widget's size right away, but be pending on the OS resizing the
        // window"), so folding a per-frame delta into whatever size the window
        // currently reports would re-apply every still-pending resize and run away.
        if (ImGui::IsItemActivated())
        {
            const float sw = winW / designW, sh = winH / designH;
            gripStartScale_ = sw < sh ? sw : sh;   // matches the caller's own `s`
            gripReqW_ = (uint32_t) (winW + 0.5f);
            gripReqH_ = (uint32_t) (winH + 0.5f);
        }

        if (active)
        {
            const ImVec2 d = ImGui::GetMouseDragDelta(ImGuiMouseButton_Left, 0.0f);
            const float t = (d.x * designW + d.y * designH)
                          / (designW * designW + designH * designH);
            float scale = gripStartScale_ + t;
            scale = scale < minScale ? minScale : (scale > maxScale ? maxScale : scale);

            const uint32_t w = (uint32_t) (designW * scale + 0.5f);
            const uint32_t h = (uint32_t) (designH * scale + 0.5f);
            // Only ask when the ask differs from the LAST ask, not from winW/winH:
            // setSize() is asynchronous, so while a resize is pending the window
            // still reports the old size and comparing against it would re-fire
            // the identical request every frame until the host catches up.
            if (w != gripReqW_ || h != gripReqH_)
            {
                gripReqW_ = w;
                gripReqH_ = h;
                st.resized = true;
                st.width   = w;
                st.height  = h;
            }
        }

        // Three hatch lines stepping out from the corner: readable as a grip,
        // dim enough to disappear into the chassis until it is pointed at.
        const ImU32 col = st.hot ? IM_COL32(238, 236, 228, 175) : IM_COL32(238, 236, 228, 70);
        const float cx = winW - 3.0f * s, cy = winH - 3.0f * s;
        for (int i = 1; i <= 3; ++i)
        {
            const float o = (float) i * 3.6f * s;
            dl->AddLine(ImVec2(cx - o, cy), ImVec2(cx, cy - o), col, 1.3f * s);
        }
        return st;
    }

    // Map a (log-frequency, dB) point into a pixel inside a design-space rect.
    ImVec2 curvePoint(float rx0, float ry0, float rx1, float ry1,
                      float freq, float db, float fMin, float fMax, float dbRange) const
    {
        const float lx = (std::log10(freq) - std::log10(fMin)) / (std::log10(fMax) - std::log10(fMin));
        const float ny = 0.5f - 0.5f * (db / dbRange); // 0 dB at vertical center
        return P(rx0 + lx * (rx1 - rx0), ry0 + ny * (ry1 - ry0));
    }

    const Palette& palette() const noexcept { return pal; }

private:
    float  s = 1.0f;
    ImVec2 org = ImVec2(0, 0);
    ImFont* labelFont = nullptr;
    ParamHost* host = nullptr;
    Palette pal;
    CrispFontSet fontSet;  // multi-size faces; pickFont() chooses nearest
    float dragValue = 0.0f;
    float bubbleTextSize = 12.0f;  // valueBubble(), design pixels (setValueBubbleTextSize)
    float gripStartScale_ = 1.0f;  // resizeGrip(): scale when the drag started
    uint32_t gripReqW_ = 0, gripReqH_ = 0;  // resizeGrip(): last size asked of the host

    // Inline value-entry state (double-click a knob to type a value).
    std::string valueEditId_;
    char        valueEditBuf_[32] = { 0 };
    char        valueEditSeed_[32] = { 0 };   // what openValueEdit() put in valueEditBuf_
    bool        valueEditFocus_ = false;
    bool        valueEditInvalid_ = false;
    // A field asked for while another was open (openValueEdit), and its seed.
    std::string valueEditPendingId_;
    char        valueEditPendingSeed_[32] = { 0 };
    int         valueEditPendingFrame_ = 0;

    void startValueEdit(std::string id, const char* seed) noexcept
    {
        valueEditId_ = std::move(id);
        std::snprintf(valueEditBuf_, sizeof(valueEditBuf_), "%s", seed);
        std::memcpy(valueEditSeed_, valueEditBuf_, sizeof(valueEditSeed_));
        valueEditInvalid_ = false;
        valueEditFocus_ = true;
    }

    // Close the field, then open the one a click asked for while it was open.
    void closeValueEdit() noexcept
    {
        valueEditId_.clear();
        valueEditInvalid_ = false;
        if (!valueEditPendingId_.empty())
        {
            std::string next;
            next.swap(valueEditPendingId_);
            startValueEdit(std::move(next), valueEditPendingSeed_);
        }
    }

    // The whole steps a stepped knob moves for a wheel event. A touchpad moved slowly sends fractions of a step, and
    // rounded one by one they never reach the next: add them up over a gesture, which ends at another knob or with a
    // second's pause. Half a step is enough for the next one, but only a whole one goes back, so a finger that trembles
    // just after a step does not move the knob to and fro. A whole notch is one step, whatever is left over: it drops
    // what was scrolled before the turn, and a turn that was held back.
    float wheelSteps(ImGuiID item, float wheel) noexcept
    {
        const double now = ImGui::GetTime();
        if (item != wheelItem_ || now - wheelTime_ > 1.0) wheelRest_ = wheelLastStep_ = 0.0f;
        wheelItem_ = item;
        wheelTime_ = now;
        if (std::fabs(wheel) >= 1.0f && (wheel * wheelLastStep_ < 0.0f || std::fabs(wheelRest_) > 0.499f))
            wheelRest_ = 0.0f;
        wheelRest_ += wheel;
        const bool back = wheelRest_ * wheelLastStep_ < 0.0f;
        const float steps = back && std::fabs(wheelRest_) < 0.999f ? 0.0f : std::round(wheelRest_);   // a sum of floats
        wheelRest_ -= steps;
        if (steps != 0.0f) wheelLastStep_ = steps;
        return steps;
    }
    ImGuiID     wheelItem_ = 0;
    double      wheelTime_ = 0.0;
    float       wheelRest_ = 0.0f;       // scrolled and not yet moved, or moved ahead of the scroll
    float       wheelLastStep_ = 0.0f;   // of this gesture: its sign is the way the knob last went

    ImGuiID     pressedItem_ = 0;        // the knob the button went down on, while ImGui keeps it active
    bool        modResetActive_ = false; // that press reset the knob, so it drags nothing
};

//==============================================================================
// Small real-input radix-2 FFT for the spectrum analyzer (UI thread only).
// In-place, size must be a power of two. Returns magnitude (linear) bins 0..N/2.
//==============================================================================
class RealFFT
{
public:
    void prepare(int size)
    {
        // transform() is radix-2 in place — force a valid power-of-two >= 2 so an
        // odd/small request can never corrupt the butterfly or window math.
        n = size < 2 ? 2 : size;
        if ((n & (n - 1)) != 0)   // round down to the nearest power of two
        {
            int p = 1;
            while ((p << 1) <= n) p <<= 1;
            n = p;
        }
        re.assign((size_t)n, 0.0f);
        im.assign((size_t)n, 0.0f);
        window.assign((size_t)n, 0.0f);
        constexpr float kPi = 3.14159265358979f;
        for (int i = 0; i < n; ++i) // Hann
            window[(size_t)i] = 0.5f - 0.5f * std::cos(2.0f * kPi * i / (n - 1));
    }

    // in: n time samples. out: n/2+1 linear magnitudes (normalized).
    void magnitude(const float* in, float* out)
    {
        for (int i = 0; i < n; ++i) { re[(size_t)i] = in[i] * window[(size_t)i]; im[(size_t)i] = 0.0f; }
        transform();
        const float norm = 2.0f / (float)n;
        for (int k = 0; k <= n / 2; ++k)
            out[k] = std::sqrt(re[(size_t)k] * re[(size_t)k] + im[(size_t)k] * im[(size_t)k]) * norm;
    }

    int size() const noexcept { return n; }

private:
    void transform()
    {
        // bit-reversal
        for (int i = 1, j = 0; i < n; ++i)
        {
            int bit = n >> 1;
            for (; j & bit; bit >>= 1) j ^= bit;
            j ^= bit;
            if (i < j) { std::swap(re[(size_t)i], re[(size_t)j]); std::swap(im[(size_t)i], im[(size_t)j]); }
        }
        constexpr float kPi = 3.14159265358979f;
        for (int len = 2; len <= n; len <<= 1)
        {
            const float ang = -2.0f * kPi / len;
            const float wr = std::cos(ang), wi = std::sin(ang);
            for (int i = 0; i < n; i += len)
            {
                float cwr = 1.0f, cwi = 0.0f;
                for (int k = 0; k < len / 2; ++k)
                {
                    const int a = i + k, b = i + k + len / 2;
                    const float ur = re[(size_t)a], ui = im[(size_t)a];
                    const float vr = re[(size_t)b] * cwr - im[(size_t)b] * cwi;
                    const float vi = re[(size_t)b] * cwi + im[(size_t)b] * cwr;
                    re[(size_t)a] = ur + vr; im[(size_t)a] = ui + vi;
                    re[(size_t)b] = ur - vr; im[(size_t)b] = ui - vi;
                    const float ncwr = cwr * wr - cwi * wi;
                    cwi = cwr * wi + cwi * wr; cwr = ncwr;
                }
            }
        }
    }

    int n = 0;
    std::vector<float> re, im, window;
};

#endif // DUSK_IMGUI_WIDGETS_LOGIC_TEST

} // namespace duskdaf
