// Copyright (C) 2026 Dusk Audio — GNU GPL v3.0 or later (see repository LICENSE).
// A window-free DAF host adapter runs the production editor and Dear ImGui's
// real pointer interaction. No widget drawing or gesture code is copied here.
#include "DearImGui/imgui.h"
#include "DearImGui/imgui_internal.h"   // the item hook (IMGUI_ENABLE_TEST_ENGINE)
#include <algorithm>
#include <array>
#include <chrono>
#include <clocale>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <locale>
#include <memory>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#define MULTICOMP_UI_TEST_HOST
#define START_NAMESPACE_DAF namespace DAF {
#define END_NAMESPACE_DAF }
#include "DafPluginInfo.h"   // DAF_UI_DEFAULT_WIDTH and DAF_UI_DEFAULT_HEIGHT, the window this build opens
using GLint = int;
constexpr int GL_MAX_TEXTURE_SIZE = 0x0D33;
inline void glGetIntegerv(int, GLint* p) { p[0] = 16384; }   // the editor asks only for GL_MAX_TEXTURE_SIZE
namespace DAF
{
struct TestInstance
{
    std::array<float, 256> parameters{};
    bool externalActive = false;
    uint32_t faces = 0xFFu;   // the host's face mask (multiCompGetHostFaces)
    // What the plug-in publishes: the audio processed, and one gain reduction and one level for every meter.
    double processed = 0.0;
    float reduction = 0.0f, level = -60.0f;
};
class UI
{
public:
    struct Event { uint32_t parameter; float value; };
    std::vector<Event> writes, gestures;
    // Also receives every gesture event, for a test that outlives the editor.
    std::vector<Event>* gestureLog = nullptr;
    TestInstance state;
    void* instance = nullptr;
    UI(uint32_t, uint32_t) {}
    virtual ~UI() = default;
    void draw() { onImGuiDisplay(); }
    void parameter(uint32_t p, float v) { state.parameters[p] = v; parameterChanged(p, v); }
    void restore(const char* key, const char* value) { stateChanged(key, value); }
    // The editor window (Host sets a letterboxed one).
    uint32_t width = DAF_UI_DEFAULT_WIDTH, height = DAF_UI_DEFAULT_HEIGHT;
    uint32_t getWidth() const { return width; }
    uint32_t getHeight() const { return height; }
    float getScaleFactor() const { return 1; }
    uint32_t sizeRequests = 0;
    void setSize(uint32_t, uint32_t) { ++sizeRequests; }
    void setGeometryConstraints(uint32_t, uint32_t, bool) {}
    void* getPluginInstancePointer() const { return instance; }
    void repaint() {}
    void editParameter(uint32_t p, bool begin)
    {
        gestures.push_back({p, begin ? 1.0f : 0.0f});
        if (gestureLog != nullptr) gestureLog->push_back({p, begin ? 1.0f : 0.0f});
    }
    void setParameterValue(uint32_t p, float value) { state.parameters[p] = value; writes.push_back({p, value}); }
protected:
    virtual void parameterChanged(uint32_t, float) {}
    virtual void stateChanged(const char*, const char*) {}
    virtual void programLoaded(uint32_t) {}
    virtual void uiIdle() {}
    virtual void onImGuiDisplay() {}
};
}

#ifndef MULTICOMP_UI_TEST_SOURCE
#define MULTICOMP_UI_TEST_SOURCE "MultiCompUI.cpp"
#endif
#include MULTICOMP_UI_TEST_SOURCE

static const DAF::TestInstance& published(void* p) noexcept { return *static_cast<const DAF::TestInstance*>(p); }
double multiCompGetProcessedSeconds(void* p) noexcept { return published(p).processed; }
float multiCompGetBusFadePosition(void*) noexcept { return 1; }
float multiCompGetGainReduction(void* p) noexcept { return published(p).reduction; }
float multiCompGetBandGainReduction(void* p, int) noexcept { return published(p).reduction; }
float multiCompGetInputLevel(void* p) noexcept { return published(p).level; }
float multiCompGetOutputLevel(void* p) noexcept { return published(p).level; }
float multiCompGetOutputVuLevel(void* p) noexcept { return published(p).level; }
float multiCompGetGainReductionNeedle(void* p) noexcept { return published(p).reduction; }
float multiCompGetVcaGainReductionNeedle(void* p) noexcept { return published(p).reduction; }
float multiCompGetStudioVcaInputLevel(void* p) noexcept { return published(p).level; }
float multiCompGetStudioVcaOutputLevel(void* p) noexcept { return published(p).level; }
float multiCompGetInputChannelLevel(void* p, int) noexcept { return published(p).level; }
float multiCompGetOutputChannelLevel(void* p, int) noexcept { return published(p).level; }
float multiCompGetBusMeterReading(void* p) noexcept { return -published(p).reduction; }
float multiCompGetParameterValue(void* p, uint32_t index) noexcept
{
    return static_cast<DAF::TestInstance*>(p)->parameters[index];
}
// Deliberately independent of the requested External Sidechain parameter:
// a request without connected input ports still uses the internal detector.
float multiCompGetExternalSidechainActive(void* p) noexcept
{
    return p != nullptr && static_cast<DAF::TestInstance*>(p)->externalActive ? 1.0f : 0.0f;
}
uint32_t multiCompGetHostFaces(void* p) noexcept { return static_cast<DAF::TestInstance*>(p)->faces; }

// Dear ImGui reports every item it lays out to test code that asks for them (IMGUI_ENABLE_TEST_ENGINE, which only
// this test sets, and TestEngineHookItems): the box of each, while reportedItems points somewhere.
static std::vector<ImRect>* reportedItems = nullptr;
void ImGuiTestEngineHook_ItemAdd(ImGuiContext*, ImGuiID id, const ImRect& box, const ImGuiLastItemData*)
{
    if (reportedItems != nullptr && id != 0) reportedItems->push_back(box);
}
void ImGuiTestEngineHook_ItemInfo(ImGuiContext*, ImGuiID, const char*, ImGuiItemStatusFlags) {}
void ImGuiTestEngineHook_Log(ImGuiContext*, const char*, ...) {}
const char* ImGuiTestEngine_FindItemDebugLabel(ImGuiContext*, ImGuiID) { return nullptr; }

namespace
{
using multicompp::ParamId;
constexpr uint32_t pid(ParamId p) { return static_cast<uint32_t>(p); }
constexpr uint32_t band(int b, int offset) { return multicompp::kBandBase + b * 8 + offset; }

struct Host
{
    struct Context
    {
        ImGuiContext* context = ImGui::CreateContext();
        Context()
        {
            ImGui::SetCurrentContext(context);
            auto& io = ImGui::GetIO();
            io.IniFilename = nullptr; io.LogFilename = nullptr;
            io.DisplaySize = ImVec2(1120, 380); io.DeltaTime = 1.0f / 60.0f;
            io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;   // as DAF runs ImGui (DearImGui.cpp)
        }
        ~Context() { ImGui::DestroyContext(context); }
    } context;
    DAF::MultiCompUI ui;
    explicit Host(int mode, uint32_t width = DAF_UI_DEFAULT_WIDTH, uint32_t height = DAF_UI_DEFAULT_HEIGHT)
    {
        ui.width = width;
        ui.height = height;
        ImGui::GetIO().DisplaySize = ImVec2(static_cast<float>(width), static_cast<float>(height));
        // The editor bakes its embedded faces into the atlas and builds it. Should none load, the atlas is left
        // empty and ImGui::NewFrame needs a built one: give it ImGui's own, so the frames still run and
        // defaultFontIsTheValueFace reports the missing faces.
        ImFontAtlas& fonts = *ImGui::GetIO().Fonts;
        if (!fonts.IsBuilt())
        {
            if (fonts.Fonts.empty()) fonts.AddFontDefault();
            fonts.Build();
        }
        for (int i = 0; i < multicompp::kTotalParamCount; i = multicompp::nextControlParameter(i))
            ui.state.parameters[static_cast<size_t>(i)] = multicompp::resolveParameter(i,
                [](const multicompp::Param& p) { return multicompp::hostDefault(p); },
                [](const multicompp::BandParam& p, int) { return multicompp::hostDefault(p); });
        ui.parameter(pid(ParamId::Mode), static_cast<float>(mode));
        frame(); frame();
    }
    // The pointer at (x, y) on a face: every face is laid out on the 1120 x 380 canvas, so a face position is a canvas
    // position (each face's layout is in ui_detail). A negative position stays off the window.
    void frame(float x = -100, float y = -100, bool down = false, bool right = false) { canvas(x, y, down, right); }
    // The pointer at (x, y) on the 1120 x 380 canvas itself: the header, the mode row and the settings drawer (their
    // controls' positions: At below). An embedded editor's window starts at the header's foot (kCanvasTop).
    void canvas(float x = -100, float y = -100, bool down = false, bool right = false)
    {
        ImGui::SetCurrentContext(context.context);
        auto& io = ImGui::GetIO();
        io.AddMousePosEvent(x, y - multicompp::ui_detail::kCanvasTop); io.AddMouseButtonEvent(0, down);
        // Only its changes: with Ctrl held on macOS, ImGui makes the left press a right one, and "right button up" in
        // the same frame would end it.
        if (right != rightHeld) io.AddMouseButtonEvent(1, right);
        rightHeld = right;
        ImGui::NewFrame(); ui.draw(); ImGui::Render();
    }
    bool rightHeld = false;
    void rightClick(float x, float y) { frame(x, y); frame(x, y, false, true); frame(x, y); frame(x, y); }
    void doubleClick(float x, float y) { click(x, y); frame(x, y, true); frame(x, y); frame(x, y); }
    void wheel(float x, float y, float notches)
    {
        frame(x, y);
        ImGui::GetIO().AddMouseWheelEvent(0, notches);
        frame(x, y); frame(x, y);
    }
    void type(const char* text, float x, float y)
    {
        ImGui::SetCurrentContext(context.context);
        ImGui::GetIO().AddInputCharactersUTF8(text);
        frame(x, y); frame(x, y);
    }
    void key(ImGuiKey pressed, float x, float y)
    {
        ImGui::SetCurrentContext(context.context);
        ImGui::GetIO().AddKeyEvent(pressed, true); frame(x, y); claimed();
        ImGui::GetIO().AddKeyEvent(pressed, false); frame(x, y); claimed();
    }
    // Whether the editor has kept the keys from the host in any frame looked at: each of key()'s, and this one.
    // ImGui settles it as a frame begins, so what a key starts shows in the frame after.
    bool claimed() { return keysClaimed = keysClaimed || ImGui::GetIO().WantCaptureKeyboard; }
    bool keysClaimed = false;
    bool popupOpen()
    {
        ImGui::SetCurrentContext(context.context);
        return ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel);
    }
    // The text the last frame drew, read back from its glyphs' places in the font atlas: runs of characters, each
    // with the canvas position it starts at. A space draws nothing, so the runs hold none.
    struct Text { std::string text; float x, y; };
    std::vector<Text> texts() const
    {
        ImGui::SetCurrentContext(context.context);
        const auto place = [](float u, float v) {
            return static_cast<int64_t>(std::lround(u * 65536.0f)) * 131072 + std::lround(v * 65536.0f);
        };
        struct Glyph { int64_t at; unsigned codepoint; };
        std::vector<Glyph> glyphs;
        for (const ImFont* font : ImGui::GetIO().Fonts->Fonts)
            for (const ImFontGlyph& glyph : font->Glyphs)
                if (glyph.Visible) glyphs.push_back({place(glyph.U0, glyph.V0), static_cast<unsigned>(glyph.Codepoint)});
        std::sort(glyphs.begin(), glyphs.end(), [](const Glyph& a, const Glyph& b) { return a.at < b.at; });
        std::vector<Text> runs;
        const ImDrawData* const drawn = ImGui::GetDrawData();
        for (int n = 0; n < drawn->CmdListsCount; ++n)
        {
            const auto& vertices = drawn->CmdLists[n]->VtxBuffer;
            float right = -1.0e9f, top = -1.0e9f;
            for (int i = 0; i + 3 < vertices.Size;)
            {
                const ImDrawVert &a = vertices[i], &b = vertices[i + 2];
                const int64_t at = place(a.uv.x, a.uv.y);
                const auto glyph = std::lower_bound(glyphs.begin(), glyphs.end(), at,
                    [](const Glyph& g, int64_t wanted) { return g.at < wanted; });
                if (glyph == glyphs.end() || glyph->at != at || b.uv.x <= a.uv.x || b.pos.x <= a.pos.x)
                {
                    ++i;
                    continue;
                }
                const float gap = a.pos.x - right;
                if (runs.empty() || std::abs(a.pos.y - top) > 14.0f || gap < -4.0f || gap > 10.0f)
                    runs.push_back({"", a.pos.x, a.pos.y + multicompp::ui_detail::kCanvasTop});
                runs.back().text += static_cast<char>(glyph->codepoint);
                right = b.pos.x; top = a.pos.y;
                i += 4;
            }
        }
        return runs;
    }
    // The last run holding `wanted` (popups draw last), at or below canvas height `top`.
    static const Text* find(const std::vector<Text>& runs, std::string wanted, float top = -1.0e9f)
    {
        wanted.erase(std::remove(wanted.begin(), wanted.end(), ' '), wanted.end());
        const Text* found = nullptr;
        for (const Text& run : runs)
            if (run.y >= top && run.text.find(wanted) != std::string::npos) found = &run;
        return found;
    }
    bool shows(const char* wanted) const { return find(texts(), wanted) != nullptr; }
    // Every item the next frame lays out (canvas coordinates).
    std::vector<ImRect> items()
    {
        ImGui::SetCurrentContext(context.context);
        std::vector<ImRect> boxes;
        context.context->TestEngineHookItems = true;
        reportedItems = &boxes;
        canvas();
        reportedItems = nullptr;
        for (ImRect& box : boxes) box.Translate(ImVec2(0.0f, multicompp::ui_detail::kCanvasTop));
        return boxes;
    }
    void canvasClick(float x, float y) { canvas(x, y); canvas(x, y, true); canvas(x, y); }
    void canvasDrag(float x, float y)
    {
        canvas(x, y); canvas(x, y, true); canvas(x, y - 20, true); canvas(x, y - 20); canvas(-100, -100);
    }
    void click(float x, float y) { frame(x, y); frame(x, y, true); frame(x, y); }
    void hold(float x, float y) { frame(x, y); frame(x, y, true); frame(x, y - 20, true); }
    void drag(float x, float y) { hold(x, y); frame(x, y - 20); frame(); }
    int count(const std::vector<DAF::UI::Event>& events, uint32_t p, float v) const
    {
        int n = 0;
        for (const auto& event : events) if (event.parameter == p && event.value == v) ++n;
        return n;
    }
    int writes(uint32_t p) const
    {
        int n = 0;
        for (const auto& event : ui.writes) if (event.parameter == p) ++n;
        return n;
    }
    bool balanced(uint32_t p) const
    {
        return count(ui.gestures, p, 1) == 1 && count(ui.gestures, p, 0) == 1;
    }
};

int failures = 0;
void check(bool ok, const char* name)
{
    std::printf("%s %s\n", ok ? "PASS" : "FAIL", name);
    failures += ok ? 0 : 1;
}

// The Digital and Multiband faces' controls, from their layout (ModernFaceLayout).
namespace Modern
{
using L = multicompp::ui_detail::ModernFaceLayout;
constexpr float dRow1 = L::digitalRow1Y, dRow2 = L::digitalRow2Y;
constexpr float mRow1 = L::multibandRow1Y, mRow2 = L::multibandRow2Y;
constexpr float d(int column) { return L::digitalColumnX(column); }
constexpr float m(float column) { return L::multibandKnobX(column); }
constexpr float faderY = 0.5f * (L::bandMeterTop + L::faderBottom);
constexpr float enableY = 0.5f * (L::enableY0 + L::enableY1), tabY = 0.5f * (L::tabY0 + L::tabY1);
// The middle of band b's enable button, and of the tab of the band in `slot` with four bands shown.
constexpr float enableX(int b) { return L::bandsX0 + L::bandSlotWidth(4) * (static_cast<float>(b) + 0.5f); }
constexpr float tabX(int slot)
{
    return L::bandsX0 + L::bandSlotWidth(4) * static_cast<float>(slot) + 8.0f
        + 0.5f * (L::bandSlotWidth(4) - 16.0f - 2.0f * (L::bandSwitchW + L::bandSwitchGap));
}
}

void hiddenSolo()
{
    for (int b = 0; b < 4; ++b)
    {
        Host h(7);
        h.ui.parameter(band(b, 6), 1);
        const uint32_t siblingSolo = band((b + 1) % 4, 6);
        h.ui.parameter(siblingSolo, 1);
        h.click(Modern::enableX(b), Modern::enableY);
        int soloAt = -1, disableAt = -1;
        for (size_t i = 0; i < h.ui.writes.size(); ++i)
        {
            const auto& e = h.ui.writes[i];
            if (e.parameter == band(b, 6) && e.value == 0) soloAt = static_cast<int>(i);
            if (e.parameter == band(b, 7) && e.value == 0) disableAt = static_cast<int>(i);
        }
        std::printf("solo band=%d clearAt=%d disableAt=%d\n", b, soloAt, disableAt);
        check(soloAt >= 0 && disableAt > soloAt && h.balanced(band(b, 6))
              && h.balanced(band(b, 7)) && h.writes(siblingSolo) == 0,
              "disabling a solo band clears its Solo and preserves sibling Solo");
    }
}

struct Control { int mode; uint32_t p; float x, y; };
constexpr std::array<Control, 19> controls{{
    {6, pid(ParamId::DigitalThreshold), Modern::d(0), Modern::dRow1},
    {6, pid(ParamId::DigitalRatio), Modern::d(1), Modern::dRow1},
    {6, pid(ParamId::DigitalKnee), Modern::d(2), Modern::dRow1},
    {6, pid(ParamId::DigitalAttack), Modern::d(3), Modern::dRow1},
    {6, pid(ParamId::DigitalRelease), Modern::d(4), Modern::dRow1},
    {6, pid(ParamId::DigitalLookahead), Modern::d(0), Modern::dRow2},
    {6, pid(ParamId::DigitalMix), Modern::d(1), Modern::dRow2},
    {6, pid(ParamId::DigitalOutput), Modern::d(2), Modern::dRow2},
    {6, pid(ParamId::SidechainHP), Modern::L::scHpX, 0.5f * (Modern::L::scHpTrackTop + Modern::L::scHpTrackBottom)},
    {7, band(0, 0), Modern::m(-1.5f), Modern::mRow1}, {7, band(0, 1), Modern::m(-0.5f), Modern::mRow1},
    {7, band(0, 2), Modern::m(0.5f), Modern::mRow1}, {7, band(0, 3), Modern::m(1.5f), Modern::mRow1},
    {7, band(0, 4), Modern::m(-1.0f), Modern::mRow2}, {7, pid(ParamId::MbOutput), Modern::m(0.0f), Modern::mRow2},
    {7, pid(ParamId::MbMix), Modern::m(1.0f), Modern::mRow2},
    {7, pid(ParamId::Crossover1), Modern::L::bandBoundaryX(0, 4), Modern::faderY},
    {7, pid(ParamId::Crossover2), Modern::L::bandBoundaryX(1, 4), Modern::faderY},
    {7, pid(ParamId::Crossover3), Modern::L::bandBoundaryX(2, 4), Modern::faderY}
}};

// A knob of every hardware face, where the editor draws it at the default size (canvas coordinates, from each face's
// layout). Each starts away from the top of its travel (Mix at 50 %), so the hold's upward drag writes. FET's Mix trim is one of four faces' controls for the same parameter: Opto, VCA and
// Studio VCA draw their own elsewhere, so a gesture must follow the control, not the parameter.
constexpr std::array<Control, 8> hardwareControls{{
    {0, pid(ParamId::OptoPeakReduction), multicompp::ui_detail::OptoFaceplateLayout::peakX,
     multicompp::ui_detail::OptoFaceplateLayout::dialY},
    {1, pid(ParamId::FetInput), multicompp::ui_detail::FetFaceplateLayout::blackInputX,
     multicompp::ui_detail::FetFaceplateLayout::dialY},
    {2, pid(ParamId::VcaThreshold), multicompp::ui_detail::VcaFaceplateLayout::thresholdX,
     multicompp::ui_detail::VcaFaceplateLayout::knobY},
    {3, pid(ParamId::BusThreshold), multicompp::ui_detail::BusFaceplateLayout::col0,
     multicompp::ui_detail::BusFaceplateLayout::row1Y},
    {4, pid(ParamId::FetAttack), multicompp::ui_detail::FetFaceplateLayout::timingX,
     multicompp::ui_detail::FetFaceplateLayout::attackY},
    {4, pid(ParamId::FetBlueHeadroom), multicompp::ui_detail::FetFaceplateLayout::blueTrimX,
     multicompp::ui_detail::FetFaceplateLayout::blueHeadroomY},
    {5, pid(ParamId::StudioVcaRatio), multicompp::ui_detail::StudioVcaFaceplateLayout::ratioX,
     multicompp::ui_detail::StudioVcaFaceplateLayout::row1Y},
    {1, pid(ParamId::Mix), multicompp::ui_detail::FetFaceplateLayout::blackMixX,
     multicompp::ui_detail::FetFaceplateLayout::blackMixY}
}};

template <size_t N>
void gestures(const std::array<Control, N>& table, bool switched)
{
    for (const auto& c : table)
    {
      for (int destination = 0; destination < (switched ? 8 : 1); ++destination)
      {
        if (switched && destination == c.mode) continue;
        Host h(c.mode);
        if (c.p == pid(ParamId::DigitalMix) || c.p == pid(ParamId::MbMix) || c.p == pid(ParamId::Mix))
            h.ui.parameter(c.p, 50);
        h.hold(c.x, c.y);
        if (switched) h.ui.parameter(pid(ParamId::Mode), static_cast<float>(destination));
        h.frame(c.x, c.y - 20, true); h.frame(c.x, c.y - 20, true);
        h.frame(c.x, c.y - 20); h.frame();
        if (switched)
        {
            h.ui.parameter(pid(ParamId::Mode), static_cast<float>(c.mode));
            h.frame(); h.frame();
        }
        std::printf("gesture mode=%d p=%u switched=%d destination=%d begins=%d ends=%d writes=%d\n", c.mode, c.p,
                    switched, destination, h.count(h.ui.gestures, c.p, 1), h.count(h.ui.gestures, c.p, 0), h.writes(c.p));
        check(h.balanced(c.p) && h.writes(c.p) > 0,
              switched ? "mode change closes held gesture" : "ordinary drag writes and closes gesture");
      }
    }
}

// A hardware knob's gesture closes once its control is no longer drawn, as a Digital or Multiband control's does:
// host Mode automation hides it mid-drag, or the editor closes. A drag that stays on the knob keeps one gesture open
// across all its frames.
void hardwareHidden()
{
    const uint32_t mode = pid(ParamId::Mode), headroom = pid(ParamId::FetBlueHeadroom);
    const uint32_t attack = pid(ParamId::FetAttack);
    using Fet = multicompp::ui_detail::FetFaceplateLayout;
    {
        // FET BLUE's Headroom trim is held; the host moves to FET (no trim there), then Opto, the pointer is
        // released there, and the host returns to FET BLUE.
        const float x = Fet::blueTrimX, y = Fet::blueHeadroomY;
        Host h(4); h.hold(x, y);
        h.ui.parameter(mode, 1); h.frame(x, y - 25, true); h.frame(x, y - 30, true);
        h.ui.parameter(mode, 0); h.frame(x, y - 35, true); h.frame(x, y - 35); h.frame();
        h.ui.parameter(mode, 4); h.frame(); h.frame();
        std::printf("hidden Headroom trim begins=%d ends=%d writes=%d\n", h.count(h.ui.gestures, headroom, 1),
                    h.count(h.ui.gestures, headroom, 0), h.writes(headroom));
        check(h.balanced(headroom) && h.writes(headroom) > 0,
              "FET BLUE's Headroom trim closes its gesture when Mode automation hides it");
    }
    {
        // FET BLUE's Attack is held; the host moves to Opto.
        const float x = Fet::timingX, y = Fet::attackY;
        Host h(4); h.hold(x, y);
        h.ui.parameter(mode, 0); h.frame(x, y - 25, true); h.frame(x, y - 30, true); h.frame(x, y - 30); h.frame();
        h.ui.parameter(mode, 4); h.frame(); h.frame();
        std::printf("hidden FET Attack begins=%d ends=%d writes=%d\n", h.count(h.ui.gestures, attack, 1),
                    h.count(h.ui.gestures, attack, 0), h.writes(attack));
        check(h.balanced(attack) && h.writes(attack) > 0,
              "FET Attack closes its gesture when Mode automation hides it");
    }
    {
        // A drag held over several frames: one gesture, open until the release.
        const float x = Fet::timingX, y = Fet::attackY;
        Host h(4); h.hold(x, y);
        bool open = true;
        for (int f = 1; f <= 6; ++f)
        {
            h.frame(x, y - 20.0f - 4.0f * static_cast<float>(f), true);
            open = open && h.count(h.ui.gestures, attack, 1) == 1 && h.count(h.ui.gestures, attack, 0) == 0;
        }
        const int heldWrites = h.writes(attack);
        h.frame(x, y - 44); h.frame();
        std::printf("held FET Attack drag openThroughout=%d writes=%d begins=%d ends=%d\n", open, heldWrites,
                    h.count(h.ui.gestures, attack, 1), h.count(h.ui.gestures, attack, 0));
        check(open && heldWrites > 1 && h.balanced(attack),
              "a multi-frame drag of a hardware knob sends exactly one begin and one end");
    }
}

// Closing the editor mid-drag closes the held gesture: a Digital knob (closed already) and a hardware knob.
void editorClosedMidDrag()
{
    for (const Control& c : {controls[0], hardwareControls[4], hardwareControls[0]})
    {
        std::vector<DAF::UI::Event> events;
        {
            Host h(c.mode);
            h.ui.gestureLog = &events;
            h.hold(c.x, c.y);
        }
        int begins = 0, ends = 0;
        for (const auto& event : events)
            if (event.parameter == c.p) ++(event.value == 1 ? begins : ends);
        std::printf("editor closed mid-drag mode=%d p=%u begins=%d ends=%d\n", c.mode, c.p, begins, ends);
        check(begins == 1 && ends == 1, "closing the editor closes a held knob's gesture");
    }
}

namespace layout = multicompp::ui_detail;
constexpr Control outputControls[] = {
    {0, pid(ParamId::OptoGain), layout::OptoFaceplateLayout::gainX, layout::OptoFaceplateLayout::dialY},
    {1, pid(ParamId::FetOutput), layout::FetFaceplateLayout::blackOutputX, layout::FetFaceplateLayout::dialY},
    {2, pid(ParamId::VcaOutput), layout::VcaFaceplateLayout::outputX, layout::VcaFaceplateLayout::knobY},
    {3, pid(ParamId::BusMakeup), layout::BusFaceplateLayout::col2, layout::BusFaceplateLayout::row1Y},
    {4, pid(ParamId::FetOutput), layout::FetFaceplateLayout::blueOutputX, layout::FetFaceplateLayout::dialY},
    {5, pid(ParamId::StudioVcaOutput), layout::StudioVcaFaceplateLayout::makeupX, layout::StudioVcaFaceplateLayout::row1Y},
    {6, pid(ParamId::DigitalOutput), Modern::d(2), Modern::dRow2},
    {7, pid(ParamId::MbOutput), Modern::m(0), Modern::mRow2}
};

void hiddenControls()
{
    // Host automation can hide the selected band while its threshold is held.
    const float tx = Modern::m(-1.5f), ty = Modern::mRow1;
    Host h(7); h.hold(tx, ty);
    h.ui.parameter(band(0, 7), 0);
    h.frame(tx, ty - 25, true); h.frame(tx, ty - 30, true); h.frame(tx, ty - 30); h.frame();
    std::printf("hidden band begins=%d ends=%d nextBandWrites=%d\n", h.count(h.ui.gestures, band(0, 0), 1),
                h.count(h.ui.gestures, band(0, 0), 0), h.writes(band(1, 0)));
    check(h.balanced(band(0, 0)) && h.writes(band(1, 0)) == 0,
          "hiding selected band closes gesture without editing replacement band");
    for (const auto& [mode, p, x, y] : outputControls)
    {
        Host out(mode);
        out.hold(x, y); const int before = out.writes(p);
        out.ui.parameter(pid(ParamId::AutoMakeup), 1);
        out.frame(x, y - 25, true); out.frame(x, y - 30, true); out.frame(x, y - 30); out.frame();
        std::printf("disabled output mode=%d begins=%d ends=%d before=%d after=%d\n", mode,
                    out.count(out.ui.gestures, p, 1), out.count(out.ui.gestures, p, 0), before, out.writes(p));
        check(out.balanced(p) && before > 0 && before == out.writes(p),
              "Auto Makeup closes output gesture and prevents further writes");
        // The same with the pointer dragged off the knob first. ImGui drops a disabled active item only while the
        // pointer is over it, so off the knob it stayed active and kept writing after its gesture had closed, with
        // no gesture around the writes.
        Host offKnob(mode);
        offKnob.hold(x, y); offKnob.frame(x, y - 90, true);
        const int held = offKnob.writes(p);
        offKnob.ui.parameter(pid(ParamId::AutoMakeup), 1);
        offKnob.frame(x, y - 120, true); offKnob.frame(x, y - 150, true); offKnob.frame(x, y - 150); offKnob.frame();
        std::printf("disabled output off the knob mode=%d begins=%d ends=%d before=%d after=%d\n", mode,
                    offKnob.count(offKnob.ui.gestures, p, 1), offKnob.count(offKnob.ui.gestures, p, 0), held, offKnob.writes(p));
        check(offKnob.balanced(p) && held > 0 && held == offKnob.writes(p),
              "Auto Makeup closes output gesture and prevents further writes with the pointer off the knob");
    }
}

// VCA's PULL/SC switch, pressed in a fresh editor, puts the shared sidechain cutoff at 20 Hz: it engages the switch
// and stays close to transparent as the high-pass of the Opto, Bus and Digital faces. Its first value used to be the
// range's top, 500 Hz, which those faces then applied after a mode change.
void vcaPullScFirstValue()
{
    Host h(2);
    h.click(multicompp::ui_detail::VcaFaceplateLayout::thresholdX, multicompp::ui_detail::VcaFaceplateLayout::pullY);
    const uint32_t p = pid(ParamId::SidechainHP);
    float hz = -1.0f;
    for (const auto& event : h.ui.writes)
        if (event.parameter == p) hz = multicompp::hostToPlain(multicompp::kParams[p], event.value);
    std::printf("VCA PULL/SC first press: SC HP %.2f Hz\n", static_cast<double>(hz));
    check(std::abs(hz - 20.0f) < 0.5f, "a fresh PULL/SC press engages the switch at a 20 Hz cutoff");
}

void outputAccess()
{
    for (const auto& [mode, p, x, y] : outputControls) for (int automatic : {0, 1}) for (int request : {0, 1})
        for (int connected : {-1, 0, 1})
        {
            Host h(mode); const bool active = connected > 0;
            h.ui.state.externalActive = active;
            h.ui.instance = connected < 0 ? nullptr : &h.ui.state;
            h.ui.parameter(pid(ParamId::AutoMakeup), static_cast<float>(automatic));
            h.ui.parameter(pid(ParamId::ExternalSidechain), static_cast<float>(request));
            h.frame();
            const bool external = request != 0 && (connected < 0 || active);
            const bool editable = !automatic || external;
            h.drag(x, y);
            const bool ok = editable ? h.writes(p) > 0 && h.balanced(p)
                                     : h.writes(p) == 0 && h.ui.gestures.empty();
            std::printf("output mode=%d auto=%d request=%d connection=%d editable=%d writes=%d\n",
                        mode, automatic, request, connected, editable, h.writes(p));
            check(ok, "output accessibility follows effective Auto Makeup");
        }
}

// A restored state reaches the editor as its text, and the plugin need not run what the text decodes to: DAF's LV2
// wrapper applies the ports a host restores with the state over it. The face follows the plugin when the editor can
// reach it, the text when it cannot. FET BLUE's Headroom trim is drawn only on its face.
void restoredFace()
{
    const uint32_t mode = pid(ParamId::Mode), headroom = pid(ParamId::FetBlueHeadroom);
    multicompp::StateValues saved{};
    for (int i = 0; i < multicompp::kTotalParamCount; i = multicompp::nextControlParameter(i))
        saved[static_cast<size_t>(i)] = multicompp::resolveParameter(i,
            [](const multicompp::Param& p) { return multicompp::hostDefault(p); },
            [](const multicompp::BandParam& p, int) { return multicompp::hostDefault(p); });
    struct Case { const char* name; float savedMode; bool reachable; float running; bool blueFace; };
    const Case cases[] = {
        {"FET saved, the plugin runs FET BLUE", 1, true, 4, true},
        {"FET BLUE saved, the plugin runs FET", 4, true, 1, false},
        {"FET BLUE saved, editor without the plugin", 4, false, 0, true},
    };
    for (const auto& c : cases)
    {
        // An open editor has read the plugin once (its first frame) before the host restores the session.
        Host h(c.reachable ? 4 : 1);
        if (c.reachable) { h.ui.instance = &h.ui.state; h.frame(); h.ui.state.parameters[mode] = c.running; }
        saved[mode] = c.savedMode;
        h.ui.restore("parameters", multicompp::encodeState(saved).c_str());
        // Where FET BLUE's HR trim is (nothing on FET BLACK's face).
        h.frame(); h.drag(multicompp::ui_detail::FetFaceplateLayout::blueTrimX,
                          multicompp::ui_detail::FetFaceplateLayout::blueHeadroomY);
        std::printf("restored face %s: Headroom writes=%d\n", c.name, h.writes(headroom));
        check((h.writes(headroom) > 0) == c.blueFace, "a restored state's face follows the plugin");
    }
}

// Canvas positions of the mode row's and the settings drawer's controls, from their layouts.
namespace At
{
using Row = multicompp::ui_detail::ModeRowLayout;
using Drawer = multicompp::ui_detail::SettingsDrawerLayout;
constexpr float rowY = Row::centreY;
constexpr float settingsX = 0.5f * (Row::settingsX0 + Row::settingsX1);
constexpr float autoMakeupX = 0.5f * (Row::autoMakeupX0 + Row::autoMakeupX1);
constexpr float tabX(int mode) { return Row::tabX0(mode) + 0.5f * Row::tabWidth; }
// DRIVE: a 2 x 2 grid, OFF SOFT in its first column and HARD CLIP in its second.
constexpr float driveX(int step) { return Drawer::segmentCentreX(Drawer::driveGridX, Drawer::driveW, step, 2); }
constexpr float driveY(int step) { return Drawer::segmentCentreY(Drawer::rowBButtonsY, step, 2); }
constexpr int soft = 1, hard = 2, clip = 3;
constexpr float midSideX = Drawer::linkModeX + 0.5f * Drawer::linkModeW;
constexpr float midSideY = Drawer::segmentCentreY(Drawer::rowBButtonsY, 1, 0);
constexpr float lowFreqX = Drawer::lowFreqX, highFreqX = Drawer::highFreqX, lowFreqY = Drawer::rowAKnobY;
constexpr float truePeakX = 0.5f * (Drawer::processingToggleX0 + Drawer::processingToggleX1);
constexpr float truePeakY = Drawer::rowAButtonsY + Drawer::rowPitch + 0.5f * Drawer::buttonH;
constexpr float fourTimesX = Drawer::processingSegmentsX + 2.0f * (Drawer::processingSegmentW + Drawer::segmentGap)
                             + 0.5f * Drawer::processingSegmentW;
constexpr float oversamplingY = Drawer::rowAButtonsY + 0.5f * Drawer::buttonH;
constexpr float closeX = 0.5f * (Drawer::closeX0 + Drawer::closeX1), closeY = Drawer::titleY + 0.5f * Drawer::buttonH;
constexpr float designW = multicompp::ui_detail::kDesignWidth, designH = multicompp::ui_detail::kDesignHeight;
// The scrim press in drawerKeysAndCorner(), (8, 300): left of the drawer's panel, inside the face area it covers.
static_assert(Drawer::x0 > 8.0f && multicompp::ui_detail::kFaceAreaTop < 300.0f && 300.0f < designH,
              "the scrim press lands on the scrim");
} // namespace At

// The settings drawer, in canvas coordinates. Opened from the mode row in every mode, its controls take the pointer
// from the face under them (the face's disabled items kept the hover, and the drawer's buttons did nothing), and a
// click on the header or the mode row's switches leaves it above the face (the face's window, raised by the click,
// hid the drawer and took its pointer). Choosing a mode closes it and shows that mode's face (owner 2026-11-05), and
// so does CLOSE.
void settingsDrawer()
{
    const uint32_t distortion = pid(ParamId::Distortion), linkMode = pid(ParamId::StereoLinkMode),
                   lowFreq = pid(ParamId::ScLowFreq), modeId = pid(ParamId::Mode),
                   autoMakeup = pid(ParamId::AutoMakeup);
    for (int mode = 0; mode < 8; ++mode)
    {
        Host h(mode);
        h.canvasClick(At::settingsX, At::rowY);
        h.canvasClick(At::driveX(At::soft), At::driveY(At::soft));
        h.canvasClick(At::midSideX, At::midSideY);                        // STEREO: MID-SIDE
        h.canvasDrag(At::lowFreqX, At::lowFreqY);                         // SIDECHAIN: LOW FREQ
        h.canvasClick(At::autoMakeupX, At::rowY);                         // AUTO MAKEUP, the drawer open
        h.canvasClick(At::driveX(At::hard), At::driveY(At::hard));
        int others = 0;
        for (const auto& event : h.ui.writes)
            others += event.parameter != distortion && event.parameter != linkMode && event.parameter != lowFreq
                && event.parameter != autoMakeup;
        const bool drive = h.count(h.ui.writes, distortion, 1) == 1 && h.count(h.ui.writes, distortion, 2) == 1;
        const bool link = h.count(h.ui.writes, linkMode, 1) == 1;
        const bool knob = h.writes(lowFreq) > 0 && h.balanced(lowFreq);
        const bool aboveFace = h.writes(autoMakeup) == 1;
        // A mode chosen closes the drawer: the press where CLIP was lands on the face, not on the drawer.
        const int next = (mode + 1) % 8;
        h.canvasClick(At::tabX(next), At::rowY);
        const bool switched = h.count(h.ui.writes, modeId, static_cast<float>(next)) == 1;
        int driveWrites = h.writes(distortion);
        h.canvasClick(At::driveX(At::clip), At::driveY(At::clip));      // where CLIP is
        const bool closedByMode = h.writes(distortion) == driveWrites;
        // So does the lit mode's own tab, and CLOSE.
        h.canvasClick(At::settingsX, At::rowY);
        h.canvasClick(At::tabX(next), At::rowY);
        driveWrites = h.writes(distortion);
        h.canvasClick(At::driveX(At::clip), At::driveY(At::clip));
        const bool closedByLitTab = h.writes(distortion) == driveWrites;
        h.canvasClick(At::settingsX, At::rowY);
        h.canvasClick(At::closeX, At::closeY);
        driveWrites = h.writes(distortion);
        h.canvasClick(At::driveX(At::clip), At::driveY(At::clip));
        const bool closedByClose = h.writes(distortion) == driveWrites;
        std::printf("drawer mode=%d drive=%d link=%d knob=%d above=%d others=%d switched=%d closed by mode=%d "
                    "lit tab=%d CLOSE=%d\n", mode, drive, link, knob, aboveFace, others, switched, closedByMode,
                    closedByLitTab, closedByClose);
        check(drive && link && knob && aboveFace && others == 0,
              "the settings drawer's controls answer in every mode and stay above the face");
        check(switched && closedByMode && closedByLitTab && closedByClose,
              "choosing a mode, the lit one included, closes the settings drawer, and so does CLOSE");
    }
}

// The drawer against Escape, the external key and the resize grip, in canvas coordinates. With keyboard navigation
// on, as DAF runs ImGui, Escape that cancels a held knob or closes the preset list is ImGui's: it used to close the
// drawer too, since ImGui takes the press inside NewFrame, before the drawer sees it. TRUE PEAK answers where the DSP
// reads it, by the key the plugin has, not the one requested. The resize grip works with the
// drawer open, whose window covers the grip's corner.
void drawerKeysAndCorner()
{
    const uint32_t distortion = pid(ParamId::Distortion), lowFreq = pid(ParamId::ScLowFreq),
                   truePeak = pid(ParamId::TruePeakEnable), externalKey = pid(ParamId::ExternalSidechain);
    const auto escape = [](Host& h, float x, float y, bool down) {
        ImGui::SetCurrentContext(h.context.context);
        ImGui::GetIO().AddKeyEvent(ImGuiKey_Escape, true);
        h.canvas(x, y, down);
        ImGui::GetIO().AddKeyEvent(ImGuiKey_Escape, false);
        h.canvas(x, y, down);
    };
    // Open: a press on a DRIVE button that is not lit writes Distortion (CLIP, or SOFT once CLIP is lit).
    const auto drawerOpen = [distortion](Host& h) {
        const bool clip = h.ui.state.parameters[distortion] != 3.0f;
        const float value = clip ? 3.0f : 1.0f;
        const int before = h.count(h.ui.writes, distortion, value);
        const int step = clip ? At::clip : At::soft;
        h.canvasClick(At::driveX(step), At::driveY(step));
        return h.count(h.ui.writes, distortion, value) > before;
    };

    Host held(2);
    held.canvasClick(At::settingsX, At::rowY);
    held.canvas(At::lowFreqX, At::lowFreqY); held.canvas(At::lowFreqX, At::lowFreqY, true);   // LOW FREQ held
    held.canvas(At::lowFreqX, At::lowFreqY - 20, true);
    escape(held, At::lowFreqX, At::lowFreqY - 20, true);
    held.canvas(At::lowFreqX, At::lowFreqY - 20); held.canvas();
    const bool heldBalanced = held.balanced(lowFreq);
    const bool openAfterHeld = drawerOpen(held);
    held.canvasClick(560, 24);                                    // the preset list
    ImGui::SetCurrentContext(held.context.context);
    const bool listOpened = ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId);
    escape(held, -100, -100, false);
    const bool listClosed = !ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId);
    const bool openAfterList = drawerOpen(held);
    escape(held, -100, -100, false);
    const bool closedByEscape = !drawerOpen(held);
    std::printf("drawer Escape: knob held -> drawer open %d (gesture balanced %d); preset list %d/%d -> drawer open "
                "%d; Escape alone -> closed %d\n", openAfterHeld, heldBalanced, listOpened, listClosed,
                openAfterList, closedByEscape);
    check(openAfterHeld && heldBalanced, "Escape that cancels a held drawer knob leaves the drawer open");
    check(listOpened && listClosed && openAfterList, "Escape that closes the preset list leaves the drawer open");
    check(closedByEscape, "Escape on its own closes the drawer");

    for (int mode = 0; mode < duskaudio::kMultiCompModes; ++mode)
    {
        Host key(mode);
        key.ui.instance = &key.ui.state;
        key.ui.state.externalActive = false;
        key.ui.parameter(externalKey, 1.0f);
        key.canvasClick(At::settingsX, At::rowY);
        key.canvasClick(At::truePeakX, At::truePeakY);            // key requested, none connected
        const int requestedOnly = key.writes(truePeak);
        key.ui.state.externalActive = true;
        key.canvas();
        key.canvasClick(At::truePeakX, At::truePeakY);            // key connected
        const int connected = key.writes(truePeak) - requestedOnly;
        const auto engine = static_cast<duskaudio::MultiCompMode>(mode);
        std::printf("drawer TRUE PEAK in mode %d: key requested only -> %d writes, key connected -> %d\n", mode,
                    requestedOnly, connected);
        check((requestedOnly > 0) == duskaudio::truePeakApplies(engine, false)
                  && (connected > 0) == duskaudio::truePeakApplies(engine, true),
              "TRUE PEAK answers where the detector reads it, by the key the plugin has");
    }

    // OVERSAMPLING answers where the mode runs at the oversampled rate; VCA oversamples DRIVE alone.
    for (int mode = 0; mode < duskaudio::kMultiCompModes; ++mode)
        for (const bool drive : {false, true})
        {
            constexpr uint32_t oversampling = pid(ParamId::Oversampling);
            Host rate(mode);
            rate.ui.parameter(distortion, drive ? 1.0f : 0.0f);
            rate.canvasClick(At::settingsX, At::rowY);
            rate.canvasClick(At::fourTimesX, At::oversamplingY);
            const bool answered = rate.count(rate.ui.writes, oversampling, 2) > 0;
            const auto engine = static_cast<duskaudio::MultiCompMode>(mode);
            const bool runs = engine != duskaudio::MultiCompMode::StudioVCA && engine != duskaudio::MultiCompMode::Multiband
                && (engine != duskaudio::MultiCompMode::VCA || drive);
            std::printf("drawer OVERSAMPLING in mode %d, DRIVE %s: 4X answers %d\n", mode, drive ? "SOFT" : "OFF", answered);
            check(answered == runs, "OVERSAMPLING answers where something runs at its rate");
        }

    Host grip(0);
    grip.canvasClick(At::settingsX, At::rowY);
    const float gx = At::designW - 7.0f, gy = At::designH - 7.0f;      // the grip's corner
    grip.canvas(gx, gy); grip.canvas(gx, gy, true); grip.canvas(gx + 40, gy + 25, true); grip.canvas(gx + 40, gy + 25);
    grip.canvas();
    const uint32_t sized = grip.ui.sizeRequests;
    const bool openAfterGrip = drawerOpen(grip);
    std::printf("drawer resize grip: %u size requests, drawer open after %d\n", sized, openAfterGrip);
    check(sized > 0 && openAfterGrip, "the resize grip works with the drawer open, and leaves it open");

    // Letterboxed windows: the canvas is centred, and the grip stays in the window's own corner.
    for (const auto size : {std::array<uint32_t, 2>{{1320, 380}}, std::array<uint32_t, 2>{{1120, 500}}})
    {
        Host box(0, size[0], size[1]);
        const float ox = (static_cast<float>(size[0]) - At::designW) * 0.5f;
        const float oy = (static_cast<float>(size[1]) - At::designH) * 0.5f;
        box.canvasClick(At::settingsX + ox, At::rowY + oy);
        const float cx = static_cast<float>(size[0]) - 7.0f, cy = static_cast<float>(size[1]) - 7.0f;
        box.canvas(cx, cy); box.canvas(cx, cy, true); box.canvas(cx + 40, cy + 25, true); box.canvas(cx + 40, cy + 25);
        box.canvas();
        // Open: DRIVE: CLIP, in this window's coordinates.
        const int clipBefore = box.count(box.ui.writes, distortion, 3);
        box.canvasClick(At::driveX(At::clip) + ox, At::driveY(At::clip) + oy);
        const bool open = box.count(box.ui.writes, distortion, 3) > clipBefore;
        std::printf("drawer resize grip in a %ux%u window: %u size requests, drawer open after %d\n", size[0],
                    size[1], box.ui.sizeRequests, open);
        check(box.ui.sizeRequests > 0 && open, "the resize grip works with the drawer open in a letterboxed window");
    }

    // A press on the scrim in the frame the pointer arrives (from a drawer knob) closes the drawer.
    Host scrim(0);
    scrim.canvasClick(At::settingsX, At::rowY);
    scrim.canvas(At::lowFreqX, At::lowFreqY);                     // over LOW FREQ
    scrim.canvas(8, 300, true); scrim.canvas(8, 300);              // to the scrim's margin and pressed, one frame
    scrim.canvas();
    const bool closedByScrim = !drawerOpen(scrim);
    std::printf("drawer scrim press in the pointer's first frame there: closed %d\n", closedByScrim);
    check(closedByScrim, "a press on the scrim closes the drawer in the pointer's first frame there");
}

void numericOwnership()
{
    Host h(7);
    h.click(Modern::m(-1.5f), Modern::mRow1); h.click(Modern::m(-1.5f), Modern::mRow1); h.frame();
    ImGui::GetIO().AddInputCharactersUTF8("-35"); h.frame(); h.frame();
    h.click(Modern::tabX(1), Modern::tabY); h.frame();   // LO-MID's tab
    const int own = h.count(h.ui.writes, band(0, 0), -35);
    const int sibling = h.writes(band(1, 0));
    std::printf("numeric band change ownWrites=%d replacementWrites=%d\n", own, sibling);
    check(own == 1 && sibling == 0, "numeric entry commits to its original band before selection changes");
}

// The right button during a left drag, on every hardware face's knobs and BUS's switches: their context menu stays
// closed. It took the held knob's active state without a release, so the drag's gesture was never closed. The menu
// still opens on a right click of its own.
void rightClickDuringDrag()
{
    using Bus = multicompp::ui_detail::BusFaceplateLayout;
    std::vector<Control> table(hardwareControls.begin(), hardwareControls.end());
    table.push_back({3, pid(ParamId::BusRatio), Bus::col1, Bus::row1Y});
    table.push_back({3, pid(ParamId::BusAttack), Bus::col0, Bus::row2Y});
    table.push_back({3, pid(ParamId::BusRelease), Bus::col1, Bus::row2Y});
    for (const Control& c : table)
    {
        Host h(c.mode);
        if (c.p == pid(ParamId::Mix)) h.ui.parameter(c.p, 50);
        h.hold(c.x, c.y);
        h.frame(c.x, c.y - 20, true, true); h.frame(c.x, c.y - 20, true); h.frame(c.x, c.y - 20, true);
        const bool opened = h.popupOpen();
        h.frame(c.x, c.y - 24, true); h.frame(c.x, c.y - 24); h.frame();
        const bool closed = h.balanced(c.p);
        h.rightClick(c.x, c.y);
        std::printf("right click during a drag: mode=%d p=%u menu %d, gesture closed %d; on its own: menu %d\n",
                    c.mode, c.p, opened, closed, h.popupOpen());
        check(!opened && closed, "a right click during a drag leaves the drag's gesture whole");
        check(h.popupOpen(), "a right click on its own opens the knob's menu");
    }
}

// The headroom trims have seven positions, 4 dB apart: one wheel notch is one position.
void headroomWheel()
{
    using Bus = multicompp::ui_detail::BusFaceplateLayout;
    using Fet = multicompp::ui_detail::FetFaceplateLayout;
    const Control trims[] = {{3, pid(ParamId::BusHeadroom), Bus::col2, Bus::row2Y},
                             {4, pid(ParamId::FetBlueHeadroom), Fet::blueTrimX, Fet::blueHeadroomY}};
    for (const Control& c : trims)
    {
        Host h(c.mode);
        const float start = h.ui.state.parameters[c.p];
        h.wheel(c.x, c.y, 1.0f);
        const float up = h.ui.state.parameters[c.p];
        h.wheel(c.x, c.y, -1.0f); h.wheel(c.x, c.y, -1.0f);
        const float down = h.ui.state.parameters[c.p];
        std::printf("headroom wheel mode=%d: %.0f, a notch up %.0f, two down %.0f\n", c.mode, start, up, down);
        check(up == start + 1.0f && down == start - 1.0f, "a wheel notch moves a headroom trim by one position");
    }
}

// A touchpad moved slowly sends the wheel in fractions of a step (60 events here for three). A stepped knob goes as far
// for them as for whole steps, up and down.
void slowWheel()
{
    using Bus = multicompp::ui_detail::BusFaceplateLayout;
    const uint32_t release = pid(ParamId::BusRelease);
    Host h(3);
    h.ui.parameter(release, 0.0f);
    for (int i = 0; i < 60; ++i) h.wheel(Bus::col1, Bus::row2Y, 0.05f);
    const float up = h.ui.state.parameters[release];
    const int writes = h.writes(release);
    for (int i = 0; i < 60; ++i) h.wheel(Bus::col1, Bus::row2Y, -0.05f);
    const float down = h.ui.state.parameters[release];
    std::printf("slow wheel on BUS RELEASE: 60 events of 0.05 up %.0f in %d writes; 60 down %.0f\n", up, writes, down);
    check(up == 3.0f && writes == 3, "sixty twentieths of a step move a stepped knob three steps");
    check(down == 0.0f && h.writes(release) == 6, "and as many back");
}

// The keys belong to the host, whose transport runs on them. After a click on any control, an arrow key and then Space
// or Enter pressed that control again, and a knob jumped to the end of its range (#540). Nothing in the editor may act
// on them, and ImGui may not claim them, for the framework then keeps the character from the host. After a click on
// every item of every face and of the settings drawer, and with nothing clicked yet.
void keysAreTheHosts()
{
    constexpr ImGuiKey keys[] = {ImGuiKey_DownArrow, ImGuiKey_Space,   ImGuiKey_LeftArrow, ImGuiKey_Enter,
                                 ImGuiKey_RightArrow, ImGuiKey_KeypadEnter, ImGuiKey_UpArrow, ImGuiKey_Space,
                                 ImGuiKey_Tab, ImGuiKey_Enter, ImGuiKey_Home, ImGuiKey_Space, ImGuiKey_End, ImGuiKey_Enter};
    for (int face = 0; face <= duskaudio::kMultiCompModes; ++face)
    {
        const bool drawer = face == duskaudio::kMultiCompModes;       // the last round: the drawer, the same in every mode
        if (drawer && multicompp::ui_detail::kEmbeddedUi) continue;
        const int mode = face % duskaudio::kMultiCompModes;
        std::vector<ImRect> items;
        {
            Host h(mode);
            if (drawer) h.canvasClick(At::settingsX, At::rowY);
            items = h.items();
        }
        int edited = 0, opened = 0, claimed = 0, stuck = 0;
        items.push_back(ImRect(-100, -100, -100, -100));              // nothing clicked
        for (const ImRect& item : items)
        {
            Host h(mode);
            if (drawer) h.canvasClick(At::settingsX, At::rowY);
            h.canvasClick(item.GetCenter().x, item.GetCenter().y);
            h.canvas();
            if (h.popupOpen()) h.key(ImGuiKey_Escape, -100, -100);    // the preset list
            if (h.popupOpen())                                        // the save dialog
            {
                const auto runs = h.texts();
                const auto* const cancel = Host::find(runs, "Cancel");
                if (cancel != nullptr) h.canvasClick(cancel->x + 8.0f, cancel->y + 6.0f);
                h.canvas();
            }
            stuck += h.popupOpen();
            h.keysClaimed = false;                                    // the click and its popup had them
            h.claimed();
            const size_t writes = h.ui.writes.size(), gestures = h.ui.gestures.size();
            bool popup = false;
            for (const ImGuiKey key : keys)
            {
                h.key(key, -100, -100);
                popup = popup || h.popupOpen();
            }
            h.canvas();
            claimed += h.claimed();
            edited += h.ui.writes.size() != writes || h.ui.gestures.size() != gestures;
            opened += popup;
        }
        std::printf("keys after a click, %s %d: %zu items, %d edited, %d opened a popup, %d claim the keys, %d popups "
                    "left open\n", drawer ? "drawer in mode" : "mode", mode, items.size(), edited, opened, claimed, stuck);
        check(items.size() > 15, "the editor reports its controls");
        check(edited == 0 && opened == 0, "no navigation key, Space or Enter acts on the control clicked last");
        check(claimed == 0 && stuck == 0, "the editor leaves the keys to the host once the click is over");
    }
}

// The lists, menus and dialogs the editor opens are windows of their own, and the keys work in them.
void keysInPopups()
{
    const auto shown = [](Host& h) { return static_cast<int>(h.popupOpen()); };
    using Opto = multicompp::ui_detail::OptoFaceplateLayout;
    const uint32_t gain = pid(ParamId::OptoGain);
    {
        // A knob's menu opens on its first entry, "Reset to default"; the second opens the entry field. Escape closes
        // it and edits nothing.
        Host h(0);
        const float fallback = h.ui.state.parameters[gain];
        h.ui.parameter(gain, fallback + 12.0f);
        h.rightClick(Opto::gainX, Opto::dialY);
        const int opened = shown(h);
        h.key(ImGuiKey_Escape, -100, -100);
        const int escaped = shown(h), untouched = h.writes(gain);
        h.rightClick(Opto::gainX, Opto::dialY);
        for (const ImGuiKey key : {ImGuiKey_DownArrow, ImGuiKey_UpArrow, ImGuiKey_Enter}) h.key(key, -100, -100);
        const bool reset = shown(h) == 0 && h.writes(gain) == 1 && h.balanced(gain)
            && h.ui.state.parameters[gain] == fallback;
        h.rightClick(Opto::gainX, Opto::dialY);
        for (const ImGuiKey key : {ImGuiKey_DownArrow, ImGuiKey_Enter}) h.key(key, -100, -100);
        h.type("50", -100, -100); h.key(ImGuiKey_Enter, -100, -100);
        std::printf("keys in a knob's menu: open %d, after Escape %d (%d writes), first entry resets %d, second takes a "
                    "value (%d writes)\n", opened, escaped, untouched, reset, h.writes(gain));
        check(opened == 1 && escaped == 0 && untouched == 0, "Escape closes a knob's menu");
        check(reset && h.writes(gain) == 2, "arrow keys and Enter choose from a knob's menu");
    }
    if (multicompp::ui_detail::kEmbeddedUi) return;
    {
        // The preset list: two entries down, Enter.
        Host h(0);
        h.canvasClick(560, 24);
        const int opened = shown(h);
        h.key(ImGuiKey_DownArrow, -100, -100); h.key(ImGuiKey_DownArrow, -100, -100);
        h.key(ImGuiKey_Enter, -100, -100);
        int named = -1;
        for (size_t i = 0; i < multicompp::kFactoryPresets.size(); ++i)
            if (h.shows(multicompp::kFactoryPresets[i].name)) named = static_cast<int>(i);
        std::printf("keys in the preset list: open %d, after two Downs and Enter %d, preset %d, %zu writes\n", opened,
                    shown(h), named, h.ui.writes.size());
        check(opened == 1 && shown(h) == 0 && named >= 0 && !h.ui.writes.empty(),
              "arrow keys and Enter load a preset from the list");
    }
    {
        // The save dialog: the name typed, Enter.
        Host h(0);
        h.canvasClick(860, 22);
        const int opened = shown(h);
        h.type("Keys", -100, -100);
        h.key(ImGuiKey_Enter, -100, -100);
        const auto file = duskdaf::userPresetDirectory("MultiComp2") / "Keys.mcpreset";
        const bool saved = std::filesystem::exists(file);
        std::printf("keys in the save dialog: open %d, after a name and Enter %d, saved %d\n", opened, shown(h), saved);
        check(opened == 1 && shown(h) == 0 && saved, "a name and Enter save a preset");
        std::error_code error;
        std::filesystem::remove(file, error);
    }
}

// A click with the reset modifier returns a control to its default and drags nothing: Alt on every platform, with Cmd
// on macOS and Ctrl elsewhere. Ctrl on macOS is the right click, which opens the menu. On a knob, a stepped knob, a
// drawer knob, the SC HP slider and the crossover handles.
void resetClick()
{
    struct Modifier { const char* name; ImGuiKey key; bool mac, resets; };
    constexpr Modifier modifiers[] = {{"Alt", ImGuiMod_Alt, false, true},           {"Ctrl", ImGuiMod_Ctrl, false, true},
                                      {"Option on macOS", ImGuiMod_Alt, true, true}, {"Cmd on macOS", ImGuiMod_Super, true, true},
                                      {"Ctrl on macOS", ImGuiMod_Ctrl, true, false}};
    struct Target { Control control; bool drawer, menu; };
    std::vector<Target> targets;
    for (const Control& c : controls) targets.push_back({c, false, false});
    for (const Control& c : hardwareControls) targets.push_back({c, false, true});
    targets.push_back({{0, pid(ParamId::ScLowFreq), At::lowFreqX, At::lowFreqY}, true, false});
    for (const Modifier& modifier : modifiers)
        for (const Target& target : targets)
        {
            const Control& c = target.control;
            if (target.drawer && multicompp::ui_detail::kEmbeddedUi) continue;
            Host h(c.mode);
            ImGui::GetIO().ConfigMacOSXBehaviors = modifier.mac;
            const float standard = h.ui.state.parameters[c.p];
            const float lowest = multicompp::resolveParameter(static_cast<int>(c.p),
                [](const multicompp::Param& d) { return multicompp::hostMin(d); },
                [](const multicompp::BandParam& d, int) { return multicompp::hostMin(d); });
            const float highest = multicompp::resolveParameter(static_cast<int>(c.p),
                [](const multicompp::Param& d) { return multicompp::hostMax(d); },
                [](const multicompp::BandParam& d, int) { return multicompp::hostMax(d); });
            const float away = standard != lowest ? lowest : highest;
            h.ui.parameter(c.p, away);
            if (target.drawer) h.canvasClick(At::settingsX, At::rowY);
            h.frame(c.x, c.y);
            ImGui::GetIO().AddKeyEvent(modifier.key, true); h.frame(c.x, c.y);
            h.frame(c.x, c.y, true);
            const float pressed = h.ui.state.parameters[c.p];
            const float moved = modifier.resets ? 30.0f : 0.0f;       // the menu opens on a release over the control
            for (float part : {0.3f, 0.7f, 1.0f}) h.frame(c.x, c.y - part * moved, true);
            h.frame(c.x, c.y - moved); h.frame(c.x, c.y - moved);
            const bool menu = h.popupOpen();
            ImGui::GetIO().AddKeyEvent(modifier.key, false); h.frame();
            const bool ok = modifier.resets
                ? pressed == standard && h.ui.state.parameters[c.p] == standard && h.writes(c.p) == 1 && h.balanced(c.p)
                : h.writes(c.p) == 0 && h.ui.gestures.empty() && menu == target.menu;
            if (!ok)
                std::printf("%s-click mode=%d p=%u: from %g to %g at the press, %g after moving; default %g, writes=%d, "
                            "begins=%d ends=%d, menu %d\n", modifier.name, c.mode, c.p, static_cast<double>(away),
                            static_cast<double>(pressed), static_cast<double>(h.ui.state.parameters[c.p]),
                            static_cast<double>(standard), h.writes(c.p), h.count(h.ui.gestures, c.p, 1),
                            h.count(h.ui.gestures, c.p, 0), menu);
            check(ok, modifier.resets ? "a click with the reset modifier returns the control to its default"
                                      : "Ctrl-click on macOS opens the menu and edits nothing");
        }
}

// The entry field of the knob at (x, y): a double click opens the Digital, Multiband and drawer knobs', and the menu
// a hardware knob's, whose double click resets. False when there is none.
bool openEntry(Host& h, float x, float y, bool byMenu)
{
    if (byMenu)
    {
        h.rightClick(x, y);
        const auto menu = h.texts();
        const auto* const item = h.popupOpen() ? Host::find(menu, "Type value") : nullptr;
        if (item == nullptr) return false;
        h.click(item->x + 10.0f, item->y + 6.0f); h.frame(x, y); h.frame(x, y);
    }
    else h.doubleClick(x, y);
    return ImGui::GetIO().WantTextInput;
}

// Every knob of every face and of the drawer takes a number alone, with the unit the knob prints, and with a decimal
// comma or point (#543: Opto and FET took a bare number only, and Studio VCA no comma). Other text is refused where
// the user sees it, and the field takes the next attempt. Run in the C locale and in one with a decimal comma, which
// a host may set.
struct Entry { Control control; bool drawer; const char* unit; const char* whole; const char* fraction; };

std::vector<Entry> typedEntries()
{
    namespace ui = multicompp::ui_detail;
    using Opto = ui::OptoFaceplateLayout;
    using Fet = ui::FetFaceplateLayout;
    using Vca = ui::VcaFaceplateLayout;
    using Bus = ui::BusFaceplateLayout;
    using Studio = ui::StudioVcaFaceplateLayout;
    using L = Modern::L;
    using Drawer = ui::SettingsDrawerLayout;
    using P = ParamId;
    // {mode, parameter, x, y}, in the drawer, the unit, a whole number and one with a fraction, both within its range
    std::vector<Entry> entries{
        {{0, pid(P::OptoGain), Opto::gainX, Opto::dialY}, false, "%", "40", "40.5"},
        {{0, pid(P::OptoPeakReduction), Opto::peakX, Opto::dialY}, false, "%", "40", "40.5"},
        {{0, pid(P::SidechainHP), Opto::trimX, Opto::scHpY}, false, " Hz", "80", "80.5"},
        {{0, pid(P::Mix), Opto::trimX, Opto::mixY}, false, "%", "50", "50.5"},
        {{2, pid(P::VcaThreshold), Vca::thresholdX, Vca::knobY}, false, " dB", "-12", "-12.5"},
        {{2, pid(P::VcaRatio), Vca::compressionX, Vca::knobY}, false, ":1", "20", "3.5"},
        {{2, pid(P::VcaOutput), Vca::outputX, Vca::knobY}, false, " dB", "3", "3.5"},
        {{2, pid(P::Mix), Vca::mixX, Vca::mixY}, false, "%", "50", "50.5"},
        {{3, pid(P::BusThreshold), Bus::col0, Bus::row1Y}, false, " dB", "-12", "-12.5"},
        {{3, pid(P::BusMakeup), Bus::col2, Bus::row1Y}, false, " dB", "3", "3.5"},
        {{3, pid(P::SidechainHP), Bus::col3, Bus::row1Y}, false, " Hz", "80", "80.5"},
        {{3, pid(P::BusMix), Bus::col4, Bus::row1Y}, false, "%", "50", "50.5"},
        {{3, pid(P::BusHeadroom), Bus::col2, Bus::row2Y}, false, " dB", "20", "8.5"},
        {{3, pid(P::BusFadeRate), Bus::col3, Bus::row2Y}, false, " s", "10", "3.5"},
        {{5, pid(P::StudioVcaInput), Studio::inputX, Studio::row2Y}, false, " dB", "3", "3.5"},
        {{5, pid(P::StudioVcaRatio), Studio::ratioX, Studio::row1Y}, false, ":1", "4", "3.5"},
        {{5, pid(P::StudioVcaAttack), Studio::ratioX, Studio::row2Y}, false, " ms", "3", "3.5"},
        {{5, pid(P::StudioVcaThreshold), Studio::thresholdX, Studio::row1Y}, false, " dB", "-12", "-12.5"},
        {{5, pid(P::StudioVcaRelease), Studio::thresholdX, Studio::row2Y}, false, " s", "2", "3.5"},
        {{5, pid(P::StudioVcaOutput), Studio::makeupX, Studio::row1Y}, false, " dB", "3", "3.5"},
        {{5, pid(P::Mix), Studio::makeupX, Studio::row2Y}, false, "%", "50", "50.5"},
        {{6, pid(P::DigitalThreshold), Modern::d(0), Modern::dRow1}, false, " dB", "-12", "-12.5"},
        {{6, pid(P::DigitalRatio), Modern::d(1), Modern::dRow1}, false, ":1", "8", "3.5"},
        {{6, pid(P::DigitalKnee), Modern::d(2), Modern::dRow1}, false, " dB", "3", "3.5"},
        {{6, pid(P::DigitalAttack), Modern::d(3), Modern::dRow1}, false, " ms", "3", "3.5"},
        {{6, pid(P::DigitalRelease), Modern::d(4), Modern::dRow1}, false, " ms", "250", "80.5"},
        {{6, pid(P::DigitalLookahead), Modern::d(0), Modern::dRow2}, false, " ms", "3", "3.5"},
        {{6, pid(P::DigitalMix), Modern::d(1), Modern::dRow2}, false, " %", "50", "50.5"},
        {{6, pid(P::DigitalOutput), Modern::d(2), Modern::dRow2}, false, " dB", "3", "3.5"},
        {{7, band(0, 0), Modern::m(-1.5f), Modern::mRow1}, false, " dB", "-12", "-12.5"},
        {{7, band(0, 1), Modern::m(-0.5f), Modern::mRow1}, false, ":1", "8", "3.5"},
        {{7, band(0, 2), Modern::m(0.5f), Modern::mRow1}, false, " ms", "3", "3.5"},
        {{7, band(0, 3), Modern::m(1.5f), Modern::mRow1}, false, " ms", "250", "80.5"},
        {{7, band(0, 4), Modern::m(-1.0f), Modern::mRow2}, false, " dB", "3", "3.5"},
        {{7, pid(P::MbOutput), Modern::m(0.0f), Modern::mRow2}, false, " dB", "3", "3.5"},
        {{7, pid(P::MbMix), Modern::m(1.0f), Modern::mRow2}, false, "%", "50", "50.5"},
    };
    for (const bool blue : {false, true})
    {
        const int mode = blue ? 4 : 1;
        entries.push_back({{mode, pid(P::FetInput), blue ? Fet::blueInputX : Fet::blackInputX, Fet::dialY}, false, " dB", "3", "3.5"});
        entries.push_back({{mode, pid(P::FetOutput), blue ? Fet::blueOutputX : Fet::blackOutputX, Fet::dialY}, false, " dB", "3", "3.5"});
        // The numbers of the dial, which have no unit (3 is Release's default).
        entries.push_back({{mode, pid(P::FetAttack), Fet::timingX, Fet::attackY}, false, "", "4", "3.5"});
        entries.push_back({{mode, pid(P::FetRelease), Fet::timingX, Fet::releaseY}, false, "", "4", "3.5"});
        entries.push_back({{mode, pid(P::Mix), blue ? Fet::blueTrimX : Fet::blackMixX, blue ? Fet::blueMixY : Fet::blackMixY},
                           false, "%", "50", "50.5"});
    }
    entries.push_back({{4, pid(P::FetBlueHeadroom), Fet::blueTrimX, Fet::blueHeadroomY}, false, " dB", "20", "8.5"});
    if (ui::kEmbeddedUi) return entries;
    // The drawer: in FET BLACK, whose two knobs only that mode has, with DRIVE on, and TIME in Digital.
    constexpr float rowA = Drawer::rowAKnobY, rowB = Drawer::rowBKnobY;
    entries.push_back({{1, pid(P::ScLowFreq), Drawer::lowFreqX, rowA}, true, " Hz", "120", "80.5"});
    entries.push_back({{1, pid(P::ScLowGain), Drawer::lowGainX, rowA}, true, " dB", "3", "3.5"});
    entries.push_back({{1, pid(P::ScHighFreq), Drawer::highFreqX, rowA}, true, " kHz", "10", "3.5"});
    entries.push_back({{1, pid(P::ScHighGain), Drawer::highGainX, rowA}, true, " dB", "3", "3.5"});
    entries.push_back({{1, pid(P::StereoLink), Drawer::linkX, rowB}, true, " %", "50", "50.5"});
    entries.push_back({{1, pid(P::DistortionAmount), Drawer::amountX, rowB}, true, " %", "40", "40.5"});
    entries.push_back({{1, pid(P::FetThreshold), Drawer::thresholdX, rowB}, true, " dB", "-12", "-12.5"});
    entries.push_back({{1, pid(P::FetTransient), Drawer::transientX, rowB}, true, " %", "50", "50.5"});
    entries.push_back({{6, pid(P::GlobalLookahead), Drawer::lookaheadX, rowB}, true, " ms", "3", "3.5"});
    return entries;
}

// The host value of a number read on the control's own scale: a kHz knob's is typed here with its unit, or in Hz.
float hostValueShown(uint32_t p, float shown)
{
    if (multicompp::usesOptoReferenceDisplay(p)) return multicompp::optoReferenceHostValue(shown);
    if (multicompp::fetTimingUsesDialReadout(p)) return multicompp::fetTimingHostValue(shown, p);
    if (p == pid(ParamId::BusHeadroom) || p == pid(ParamId::FetBlueHeadroom)) return std::round((shown - 4.0f) / 4.0f);
    if (p == pid(ParamId::VcaRatio)) shown = duskaudio::vcaLaw::compressPosition(shown);
    if (p == pid(ParamId::StudioVcaRelease)) shown *= 1000.0f;       // printed in seconds
    return multicompp::resolveParameter(static_cast<int>(p),
        [shown](const multicompp::Param& d) { return multicompp::plainToHost(d, shown); },
        [shown](const multicompp::BandParam& d, int) { return multicompp::plainToHost(d, shown); });
}

// The editor on an entry's face, or with the drawer open over it. DRIVE is on: its AMOUNT answers.
std::unique_ptr<Host> entryHost(int mode, bool drawer)
{
    auto h = std::make_unique<Host>(mode);
    h->ui.parameter(pid(ParamId::Distortion), 1.0f);
    if (drawer) h->canvasClick(At::settingsX, At::rowY);
    return h;
}

// The table above names every knob that has an entry field: every item of every face, and of the drawer, is tried.
void typedEntriesComplete()
{
    const std::vector<Entry> entries = typedEntries();
    for (int face = 0; face < duskaudio::kMultiCompModes + 2; ++face)
    {
        const bool drawer = face >= duskaudio::kMultiCompModes;        // in FET BLACK, then in Digital
        const int mode = !drawer ? face : face == duskaudio::kMultiCompModes ? 1 : 6;
        if (drawer && multicompp::ui_detail::kEmbeddedUi) continue;
        const bool byMenu = !drawer && mode < 6;
        auto h = entryHost(mode, drawer);
        const std::vector<ImRect> items = h->items();
        int fields = 0, unlisted = 0, listed = 0;
        for (const ImRect& item : items)
        {
            const float x = item.GetCenter().x, y = item.GetCenter().y;
            // The header and the mode row have no knob, and none is as wide as the drawer's background and its scrim,
            // whose double click closes the drawer and then lands on the face.
            if (y < multicompp::ui_detail::kFaceAreaTop || item.GetWidth() > 120.0f) continue;
            // A menu leaves the face as it was. A double click may not (a switch, the drawer's CLOSE).
            if (byMenu) { ImGui::GetIO().DeltaTime = 1.0f; h->key(ImGuiKey_Escape, -100, -100); }
            else h = entryHost(mode, drawer);
            ImGui::GetIO().DeltaTime = 1.0f / 60.0f;
            const bool opened = openEntry(*h, x, y, byMenu);
            const bool known = std::any_of(entries.begin(), entries.end(), [&](const Entry& entry) {
                return entry.drawer == drawer && (drawer || entry.control.mode == mode)
                    && std::abs(entry.control.x - x) < 1.0f && std::abs(entry.control.y - y) < 1.0f;
            });
            fields += opened;
            unlisted += opened && !known;
            if (opened && !known) std::printf("no entry for the knob at %.0f, %.0f\n", static_cast<double>(x), static_cast<double>(y));
        }
        for (const Entry& entry : entries) listed += entry.drawer == drawer && entry.control.mode == mode;
        std::printf("entry fields, mode %d%s: %d open, %d in the table for it, %d in no table\n", mode,
                    drawer ? ", drawer" : "", fields, listed, unlisted);
        check(unlisted == 0 && listed > 0 && fields >= listed, "the table names every knob with an entry field");
    }
}

void typedEverywhere()
{
    const std::vector<Entry> entries = typedEntries();
    const auto number = [](const std::string& text) {
        std::istringstream in(text);
        in.imbue(std::locale::classic());
        float value = 0.0f;
        in >> value;
        return value;
    };
    const std::string standard = std::setlocale(LC_NUMERIC, nullptr);
    bool commaTried = false;
    for (const char* locale : {"C", "de_DE.UTF-8", "de_DE", "German_Germany.1252"})   // the comma locale's names
    {
        if (commaTried || std::setlocale(LC_NUMERIC, locale) == nullptr) continue;
        commaTried = *std::localeconv()->decimal_point == ',';
        int typed = 0, wrong = 0;
        std::unique_ptr<Host> h;
        const Entry* shown = nullptr;
        for (const Entry& entry : entries)
        {
            const uint32_t p = entry.control.p;
            const float x = entry.control.x, y = entry.control.y;
            const bool byMenu = !entry.drawer && entry.control.mode < 6;
            if (shown == nullptr || shown->control.mode != entry.control.mode || shown->drawer != entry.drawer)
                h = entryHost(entry.control.mode, entry.drawer);
            shown = &entry;
            const float standing = h->ui.state.parameters[p];
            // The field open on the value the control had at first, nothing written yet.
            const auto open = [&] {
                ImGui::GetIO().DeltaTime = 1.0f; h->frame();           // past the last double click
                ImGui::GetIO().DeltaTime = 1.0f / 60.0f;
                h->ui.parameter(p, standing);
                h->ui.writes.clear(); h->ui.gestures.clear();
                return openEntry(*h, x, y, byMenu);
            };
            const auto closeEntry = [&] { if (ImGui::GetIO().WantTextInput) h->key(ImGuiKey_Escape, -100, -100); };
            const auto took = [&](float wanted) {
                const float value = h->ui.state.parameters[p];
                return h->writes(p) == 1 && h->count(h->ui.gestures, p, 1) == h->count(h->ui.gestures, p, 0)
                    && !ImGui::GetIO().WantTextInput
                    && std::abs(value - wanted) <= 1.0e-4f * std::max(1.0f, std::abs(wanted));
            };

            const std::string whole = entry.whole, point = entry.fraction, unit = entry.unit;
            std::string comma = point;
            std::replace(comma.begin(), comma.end(), '.', ',');
            const bool kilo = unit == " kHz";                          // its number alone is in Hz
            const float thousand = kilo ? 1000.0f : 1.0f;
            const std::string closeUnit = unit.substr(std::min(unit.size(), unit.find_first_not_of(' ')));
            for (const std::string& text : {whole, point, comma})
                for (const std::string& suffix : {std::string(kilo ? "k" : ""), unit, closeUnit})
                {
                    const std::string entered = text + suffix;
                    const float wanted = hostValueShown(p, number(text == comma ? point : text) * thousand);
                    const bool opened = open();
                    h->type(entered.c_str(), x, y); h->key(ImGuiKey_Enter, x, y); h->frame();
                    const bool ok = opened && took(wanted);
                    ++typed; wrong += !ok;
                    if (!ok)
                        std::printf("typed mode=%d p=%u \"%s\" (%s): opened %d, writes=%d, host value %.5f, wanted %.5f\n",
                                    entry.control.mode, p, entered.c_str(), locale, opened, h->writes(p),
                                    static_cast<double>(h->ui.state.parameters[p]), static_cast<double>(wanted));
                    closeEntry();
                }
            // Refused: said beside the field, which stays open for another attempt.
            for (const char* text : {"abc", "3 volts", "3.5.5", "1,000"})   // the last is one to some, a thousand to others
            {
                open();
                h->type(text, x, y); h->key(ImGuiKey_Enter, x, y); h->frame(x, y); h->frame(x, y);
                const bool said = h->shows("Not understood"), stays = ImGui::GetIO().WantTextInput;
                const int writes = h->writes(p);
                h->type("x", x, y);
                const bool cleared = !h->shows("Not understood");      // no longer the text that was refused
                for (int i = 0; i < 12; ++i) h->key(ImGuiKey_Backspace, x, y);
                h->type((whole + (kilo ? "k" : "")).c_str(), x, y); h->key(ImGuiKey_Enter, x, y); h->frame();
                const bool then = took(hostValueShown(p, number(whole) * thousand));
                const bool ok = said && stays && writes == 0 && cleared && then;
                ++typed; wrong += !ok;
                if (!ok)
                    std::printf("refused mode=%d p=%u \"%s\" (%s): said %d, field open %d, writes=%d, cleared by the next "
                                "key %d, then \"%s\" taken %d\n", entry.control.mode, p, text, locale, said, stays,
                                writes, cleared, whole.c_str(), then);
                closeEntry();
            }
        }
        std::printf("typed text, locale %s: %zu knobs, %d texts, %d wrong\n", locale, entries.size(), typed, wrong);
        check(wrong == 0, "every knob takes a number, its unit and a decimal comma, and says when it refuses");
    }
    if (!commaTried) std::printf("NOT RUN: typed text in a locale with a decimal comma, this system has none\n");
    std::setlocale(LC_NUMERIC, standard.c_str());
}

// Typed entry reads what the control prints, its unit included, and a decimal comma; the drawer's and the Digital and
// Multiband faces' fields open with the printed value.
void typedText()
{
    using Vca = multicompp::ui_detail::VcaFaceplateLayout;
    using Bus = multicompp::ui_detail::BusFaceplateLayout;
    struct Case { Control control; bool drawer; const char* text; float plain; };
    const Case cases[] = {
        {{6, pid(ParamId::DigitalThreshold), Modern::d(0), Modern::dRow1}, false, "-18 dB", -18.0f},
        {{6, pid(ParamId::DigitalThreshold), Modern::d(0), Modern::dRow1}, false, "-3,5", -3.5f},
        {{6, pid(ParamId::DigitalRatio), Modern::d(1), Modern::dRow1}, false, "8:1", 8.0f},
        {{6, pid(ParamId::DigitalRelease), Modern::d(4), Modern::dRow1}, false, "250 ms", 250.0f},
        {{6, pid(ParamId::DigitalMix), Modern::d(1), Modern::dRow2}, false, "50%", 50.0f},
        {{7, band(0, 0), Modern::m(-1.5f), Modern::mRow1}, false, "-30 dB", -30.0f},
        {{0, pid(ParamId::ScHighFreq), At::highFreqX, At::lowFreqY}, true, "10 kHz", 10000.0f},
        {{0, pid(ParamId::ScHighFreq), At::highFreqX, At::lowFreqY}, true, "10k", 10000.0f},
        {{0, pid(ParamId::ScLowFreq), At::lowFreqX, At::lowFreqY}, true, "120 Hz", 120.0f},
        {{2, pid(ParamId::VcaThreshold), Vca::thresholdX, Vca::knobY}, false, "-12 dB", -12.0f},
        {{2, pid(ParamId::VcaRatio), Vca::compressionX, Vca::knobY}, false, "INF", 100.0f},
        {{2, pid(ParamId::VcaRatio), Vca::compressionX, Vca::knobY}, false, "20:1",
         duskaudio::vcaLaw::compressPosition(20.0f)},
        {{3, pid(ParamId::BusThreshold), Bus::col0, Bus::row1Y}, false, "-12 dB", -12.0f},
        {{3, pid(ParamId::BusHeadroom), Bus::col2, Bus::row2Y}, false, "20 dB", 4.0f},
    };
    for (const Case& c : cases)
    {
        if (c.drawer && multicompp::ui_detail::kEmbeddedUi) continue;
        Host h(c.control.mode);
        if (c.drawer) h.canvasClick(At::settingsX, At::rowY);
        const float x = c.control.x, y = c.control.y;
        openEntry(h, x, y, !c.drawer && c.control.mode < 6);
        h.type(c.text, x, y); h.key(ImGuiKey_Enter, x, y); h.frame();
        const float expected = multicompp::resolveParameter(static_cast<int>(c.control.p),
            [&](const multicompp::Param& d) { return multicompp::plainToHost(d, c.plain); },
            [&](const multicompp::BandParam& d, int) { return multicompp::plainToHost(d, c.plain); });
        const float value = h.ui.state.parameters[c.control.p];
        std::printf("typed p=%u \"%s\": writes=%d host value %.5f, wanted %.5f\n", c.control.p, c.text,
                    h.writes(c.control.p), value, expected);
        check(h.writes(c.control.p) == 1 && std::abs(value - expected) <= 1.0e-4f * std::max(1.0f, std::abs(expected)),
              "a typed value with its printed unit is taken");
    }
    // What the field opens with: Enter on the untouched text is no edit, and the text is the printed one.
    Host h(6);
    h.ui.parameter(pid(ParamId::DigitalRelease), multicompp::plainToHost(
        multicompp::kParams[pid(ParamId::DigitalRelease)], 1234.0f));
    h.frame();
    const bool printed = h.shows("1234 ms");
    h.doubleClick(Modern::d(4), Modern::dRow1);
    const auto open = h.texts();
    const int copies = static_cast<int>(std::count_if(open.begin(), open.end(),
        [](const Host::Text& run) { return run.text.find("1234ms") != std::string::npos; }));
    h.key(ImGuiKey_Enter, Modern::d(4), Modern::dRow1); h.frame();
    std::printf("typed entry opens with the printed value: printed %d, shown %d times while open, writes=%d\n", printed,
                copies, h.writes(pid(ParamId::DigitalRelease)));
    check(printed && copies == 2 && h.writes(pid(ParamId::DigitalRelease)) == 0,
          "a field opens with the value printed under its knob, and Enter on it edits nothing");
}

// The VCA's Compression reads INF from where the ring ends, as the manual and the host's text do.
void vcaCompressionReadout()
{
    using Vca = multicompp::ui_detail::VcaFaceplateLayout;
    for (const float position : {98.8f, 100.0f})
    {
        Host h(2);
        h.ui.parameter(pid(ParamId::VcaRatio), position);
        h.frame(Vca::compressionX, Vca::knobY); h.frame(Vca::compressionX, Vca::knobY, true);
        h.frame(Vca::compressionX, Vca::knobY, true);
        const bool wrong = h.shows("inf");
        const auto runs = h.texts();
        const auto readings = std::count_if(runs.begin(), runs.end(),
            [](const Host::Text& run) { return run.text == "INF"; });
        std::printf("VCA Compression at %.1f: \"INF\" shown %d times (the ring's and the bubble's), \"inf\" %d\n",
                    static_cast<double>(position), static_cast<int>(readings), wrong);
        check(readings == 2 && !wrong, "the VCA's Compression bubble reads INF at the end of its travel");
        h.frame(Vca::compressionX, Vca::knobY);
    }
}

// Text typed and not entered when the host changes the mode, or disables the Multiband band it belongs to, is
// dropped: it used to come back with the face and be written by the next click elsewhere, to the band shown then.
void hostChangeDropsTypedText()
{
    const uint32_t threshold = pid(ParamId::DigitalThreshold), mode = pid(ParamId::Mode);
    Host h(6);
    h.doubleClick(Modern::d(0), Modern::dRow1);
    h.type("-33.5", Modern::d(0), Modern::dRow1);
    h.ui.parameter(mode, 3); h.frame(); h.frame();
    h.ui.parameter(mode, 6); h.frame(); h.frame();
    h.click(Modern::d(2), 0.5f * (Modern::dRow1 + Modern::dRow2)); h.frame();
    const int writes = h.writes(threshold);
    h.drag(Modern::d(0), Modern::dRow1);
    std::printf("typed text across a host mode change: writes=%d, then a drag writes %d\n", writes, h.writes(threshold));
    check(writes == 0, "text typed before a host mode change is not written after it");
    check(h.writes(threshold) > 0, "the knob answers again after the host mode change");

    Host bands(7);
    bands.doubleClick(Modern::m(-1.5f), Modern::mRow1);
    bands.type("-44", Modern::m(-1.5f), Modern::mRow1);
    bands.ui.parameter(band(0, 7), 0); bands.frame(); bands.frame();     // the host disables LOW
    bands.click(Modern::m(-1.5f), Modern::mRow1);                         // the same knob, LO-MID's now
    bands.click(Modern::m(1.5f), 0.5f * (Modern::mRow1 + Modern::mRow2)); bands.frame();
    std::printf("typed text for a band the host disables: LOW writes=%d, LO-MID writes=%d\n",
                bands.writes(band(0, 0)), bands.writes(band(1, 0)));
    check(bands.writes(band(0, 0)) == 0 && bands.writes(band(1, 0)) == 0,
          "text typed for a band does not land on the band that replaces it");
}

// The preset box: a preset another editor saved or replaced is listed and loads as its file is now, a file with
// Windows line ends included, and an edit put back shows the name again.
void presetList(const std::filesystem::path& presets)
{
    const uint32_t threshold = pid(ParamId::VcaThreshold), autoMakeup = pid(ParamId::AutoMakeup);
    multicompp::StateValues values{};
    for (int i = 0; i < multicompp::kTotalParamCount; i = multicompp::nextControlParameter(i))
        values[static_cast<size_t>(i)] = multicompp::resolveParameter(i,
            [](const multicompp::Param& p) { return multicompp::hostDefault(p); },
            [](const multicompp::BandParam& p, int) { return multicompp::hostDefault(p); });
    const auto save = [&](const char* name, float thresholdDb) {
        values[threshold] = thresholdDb;
        return static_cast<bool>(duskdaf::writeUserPreset(presets, ".mcpreset", name,
            [&](std::ostream& output) { output << "state=" << multicompp::encodeState(values) << '\n'; },
            [](const std::filesystem::path& path) { return duskdaf::storedUserPresetName(path); }, true));
    };
    const auto load = [](Host& h, const char* name) {
        h.canvasClick(560, 24); h.canvas(560, 24);
        const auto runs = h.texts();
        const Host::Text* const item = Host::find(runs, name, 44.0f);   // below the box, which shows the name in use
        if (item != nullptr) h.canvasClick(item->x + 4.0f, item->y + 4.0f);
        h.canvas();
        return item != nullptr;
    };
    bool ready = save("Shared", -10.0f);
    Host open(2);
    ready = save("Shared", -40.0f) && save("Later one", -33.0f) && ready;
    const bool later = load(open, "Later one");
    const float laterDb = open.ui.state.parameters[threshold];
    const bool shared = load(open, "Shared");
    const float sharedDb = open.ui.state.parameters[threshold];
    std::printf("preset list of an open editor: saved %d; Later one listed %d loads %.1f; Shared listed %d loads %.1f\n",
                ready, later, static_cast<double>(laterDb), shared, static_cast<double>(sharedDb));
    check(ready && later && laterDb == -33.0f, "an open editor lists a preset saved elsewhere");
    check(shared && sharedDb == -40.0f, "an open editor loads a replaced preset as its file is now");

    // The same file as Windows writes it in text mode.
    const auto path = presets / "Shared.mcpreset";
    std::string text;
    {
        std::ifstream input(path, std::ios::binary);
        for (char c; input.get(c);) { if (c == '\n') text += '\r'; text += c; }
    }
    { std::ofstream output(path, std::ios::binary | std::ios::trunc); output << text; }
    Host windows(2);
    const bool listed = load(windows, "Shared");
    std::printf("preset with CR LF line ends: %d CRs, listed %d, loads %.1f\n",
                static_cast<int>(std::count(text.begin(), text.end(), '\r')), listed,
                static_cast<double>(windows.ui.state.parameters[threshold]));
    check(text.find('\r') != std::string::npos && listed && windows.ui.state.parameters[threshold] == -40.0f,
          "a preset file with Windows line ends is listed and loads");

    Host edited(0);
    edited.canvas();
    const bool before = edited.shows("Default");
    edited.canvasClick(At::autoMakeupX, At::rowY); edited.canvas();
    const bool changed = edited.shows("Custom");
    edited.canvasClick(At::autoMakeupX, At::rowY); edited.canvas();
    std::printf("preset box: Default %d; AUTO MAKEUP on: Custom %d; off again: Default %d (%d writes)\n", before, changed,
                edited.shows("Default"), edited.writes(autoMakeup));
    check(before && changed && edited.shows("Default") && !edited.shows("Custom"),
          "an edit put back shows the preset's name again");
}

// A user preset by its own name, "##" included (ImGui ends a label there), in the list and in the box. The arrows step
// through the factory presets, which come before it in the list: back loads the last one, forward does nothing.
void userPresetNamesAndArrows(const std::filesystem::path& presets)
{
    const char* const name = "Bus##1";
    Host h(3);
    h.ui.parameter(pid(ParamId::BusThreshold), -7.5f);
    h.canvasClick(860, 22);
    h.type(name, -100, -100); h.key(ImGuiKey_Enter, -100, -100); h.canvas();
    const bool boxed = h.shows(name) && !h.popupOpen();
    h.canvasClick(560, 24); h.canvas(560, 24);
    const bool listed = Host::find(h.texts(), name, 44.0f) != nullptr;
    h.key(ImGuiKey_Escape, -100, -100);
    const size_t writes = h.ui.writes.size();
    h.canvasClick(737.5f, 22); h.canvas();
    const bool stayed = h.shows(name) && h.ui.writes.size() == writes;
    h.canvasClick(390.5f, 22); h.canvas();
    const char* const last = multicompp::kFactoryPresets.back().name;
    std::printf("user preset \"%s\": in the box %d, in the list %d; forward leaves it %d; back shows \"%s\" %d\n", name, boxed,
                listed, stayed, last, h.shows(last));
    check(boxed && listed, "a user preset's name is shown whole");
    check(stayed && h.shows(last) && !h.shows(name), "the preset arrows start from a user preset's place in the list");
    std::error_code error;
    check(std::filesystem::remove(presets / "Bus__1.mcpreset", error), "the preset's file is where its name puts it");
}

// The list without user presets fits under the box, at every scale. With more than fit it stays below the box, scrolls,
// and opens at the preset in use.
void presetListRoom(const std::filesystem::path& presets)
{
    std::error_code error;
    std::filesystem::remove_all(presets, error);               // what earlier cases saved
    bool fits = true;
    for (const uint32_t percent : {100u, 125u, 133u, 150u, 175u, 200u, 224u})
    {
        Host plain(0, DAF_UI_DEFAULT_WIDTH * percent / 100, DAF_UI_DEFAULT_HEIGHT * percent / 100);
        const float scale = static_cast<float>(percent) / 100.0f, x = 560 * scale, y = 24 * scale;
        plain.canvasClick(x, y); plain.canvas(x, y); plain.canvas(x, y);
        const ImGuiWindow* const list = ImGui::FindWindowByName("##Combo_00");
        const bool open = list != nullptr && plain.popupOpen(), bar = open && list->ScrollbarY;
        std::printf("preset list at %u %%: open %d, scrollbar %d\n", percent, open, bar);
        fits = fits && open && !bar;
    }
    check(fits, "a preset list that fits has no scrollbar");

    Host h(0);
    h.canvas();
    const auto name = [](int i) { return "Own preset " + std::string(1, static_cast<char>('A' + i)); };
    constexpr int count = 12;
    for (int i = 0; i < count; ++i)
    {
        h.canvasClick(860, 22);
        h.type(name(i).c_str(), -100, -100); h.key(ImGuiKey_Enter, -100, -100); h.canvas();
    }
    const std::string last = name(count - 1);
    const bool boxed = h.shows(last.c_str());
    h.canvasClick(560, 24);
    for (int i = 0; i < 4; ++i) h.canvas(560, 24);
    const ImGuiWindow* const list = ImGui::FindWindowByName("##Combo_00");
    const float top = list != nullptr ? list->Pos.y : -1.0f, bottom = list != nullptr ? top + list->Size.y : 0.0f;
    const bool listed = Host::find(h.texts(), last, 44.0f) != nullptr;
    std::printf("%d user presets: the list spans y %.1f to %.1f, the box ends at 34.5; it opens at the preset in use %d\n",
                count, static_cast<double>(top), static_cast<double>(bottom), listed);
    check(boxed && top >= 34.0f && bottom > top, "a long preset list leaves the preset box uncovered");
    check(listed, "a long preset list opens at the preset in use");
    h.key(ImGuiKey_Escape, -100, -100);
    std::filesystem::remove_all(presets, error);
}

// Why a preset is not saved: it has no name, or its folder cannot be written to (here a file is in the folder's place).
void saveProblems(const std::filesystem::path& presets)
{
    std::error_code error;
    std::filesystem::remove_all(presets, error);
    std::filesystem::create_directories(presets.parent_path());
    { std::ofstream(presets) << "not a folder"; }
    const auto answered = [](const char* name, const char* answer) {
        Host h(0);
        h.canvasClick(860, 22);
        h.type(name, -100, -100); h.key(ImGuiKey_Enter, -100, -100);
        const bool said = h.popupOpen() && h.shows(answer);
        for (int i = 0; i < 4; ++i) h.canvas();
        return said && ImGui::GetIO().WantTextInput;           // or the next name typed goes to the host
    };
    const bool unnamed = answered("   ", "Enter a name."), unwritable = answered("Named", "folder can be written to");
    std::printf("save dialog: no name -> asks for one and waits for it %d; no folder -> names the folder %d\n", unnamed, unwritable);
    check(unnamed, "saving without a name asks for one and keeps the field ready");
    check(unwritable, "saving to a folder that cannot be written to says so and keeps the field ready");
    std::filesystem::remove(presets, error);
}

// The panel behind the title names the exact build, for a user to read out, and opens the folder the crash log is in.
// The system's opener is found by its name on the PATH, so a script of this test's stands in for it. Windows opens a
// folder without such a program: there the link is looked for, not used.
void creditsPanel([[maybe_unused]] const std::filesystem::path& home)
{
    Host h(0);
    h.canvasClick(193, 22);                                    // the plate with the plug-in's name
    for (int i = 0; i < 30; ++i) h.canvas();                   // a press this soon would belong to the opening click
    const auto runs = h.texts();
    check(Host::find(runs, "Multi-Comp 2 v" MULTICOMP2_VERSION_STRING " (0123abcd.4567cdef) by Dusk Audio") != nullptr,
          "the panel behind the title names the version and the build");
    const Host::Text* const link = Host::find(runs, "Open crash log folder");
    check(link != nullptr, "the panel behind the title has a link to the crash log");
   #if !defined(_WIN32)
    if (link == nullptr) return;
    const auto tools = home / "tools", opened = home / "opened";
    std::filesystem::create_directories(tools);
    for (const char* const name : {"open", "xdg-open"})
    {
        std::ofstream(tools / name) << "#!/bin/sh\nprintf %s \"$1\" > \"$HOME/part\" && mv \"$HOME/part\" \"$HOME/opened\"\n";
        std::filesystem::permissions(tools / name, std::filesystem::perms::owner_all);
    }
    const char* const inherited = std::getenv("PATH");
    const std::string path = inherited != nullptr ? inherited : "/usr/bin:/bin";
    setenv("PATH", (tools.string() + ":" + path).c_str(), 1);
    h.canvasClick(link->x + 4.0f, link->y + 4.0f);
    for (int i = 0; i < 500 && !std::filesystem::exists(opened); ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    setenv("PATH", path.c_str(), 1);
    std::string folder;
    std::getline(std::ifstream(opened), folder);
    h.canvas();
    std::printf("crash log link opened \"%s\"\n", folder.c_str());
    check(folder == DuskCrashLog::getLogFolder().string() && std::filesystem::is_directory(folder),
          "the link opens the crash log's folder");
    check(h.shows("Special Thanks"), "the panel stays open when its link is used");
   #endif
}

// A band meter back at rest reads 0.0 dB, not -0.0 dB.
void bandMeterAtRest()
{
    Host h(7);
    for (uint32_t b = 0; b < 4; ++b) h.ui.parameter(static_cast<uint32_t>(multicompp::kMeterBand0) + b, -6.0f);
    for (int i = 0; i < 30; ++i) h.frame();
    const bool moved = h.shows("-6.0 dB");
    for (uint32_t b = 0; b < 4; ++b) h.ui.parameter(static_cast<uint32_t>(multicompp::kMeterBand0) + b, 0.0f);
    for (int i = 0; i < 300; ++i) h.frame();
    std::printf("band meters: -6.0 dB shown %d; at rest -0.0 dB shown %d\n", moved, h.shows("-0.0 dB"));
    check(moved && !h.shows("-0.0 dB"), "a band meter at rest reads 0.0 dB");
}

// A value just under zero reads 0.0 dB on every face: under a knob, in the bubble of a drag, at a level meter.
void noNegativeZero()
{
    const auto shown = [](Host& h) { return h.shows("-0.0") || h.shows("-0 "); };
    using Bus = multicompp::ui_detail::BusFaceplateLayout;
    Host digital(6);
    digital.ui.parameter(pid(ParamId::DigitalOutput), -0.004f); digital.frame();
    Host multiband(7);
    multiband.ui.parameter(pid(ParamId::MbOutput), -0.004f); multiband.frame();
    Host bus(3);
    bus.ui.parameter(pid(ParamId::BusThreshold), -0.0001f);
    bus.frame(Bus::col0, Bus::row1Y); bus.frame(Bus::col0, Bus::row1Y, true); bus.frame(Bus::col0, Bus::row1Y, true);
    const bool bubble = bus.shows("0.00dB") || bus.shows("0.0dB"), busShown = shown(bus);
    bus.frame(Bus::col0, Bus::row1Y);
    Host meter(6);
    meter.ui.instance = &meter.ui.state;
    meter.ui.state.level = -0.02f;
    for (int i = 0; i < 90; ++i) { meter.ui.state.processed += 1.0 / 60.0; meter.frame(); }
    const auto runs = meter.texts();
    const Host::Text* const reading = Host::find(runs, "dB", multicompp::ui_detail::ModernFaceLayout::meterReadoutY);
    const bool level = reading != nullptr && reading->text == "0.0dB";
    std::printf("-0.0 shown: DIGITAL %d, MULTIBAND %d, BUS bubble %d (bubble %d), level meter %d (reading %d)\n",
                shown(digital), shown(multiband), busShown, bubble, shown(meter), level);
    check(!shown(digital) && !shown(multiband), "a knob's value just under zero reads 0.0 dB");
    check(bubble && !busShown, "a value just under zero reads 0.0 dB while it is dragged");
    check(level && !shown(meter), "a level just under full scale reads 0.0 dB");
}

// FET INPUT's readout is the control's own scale, not a gain in dB; OUTPUT's is.
void fetInputReadout()
{
    using Fet = multicompp::ui_detail::FetFaceplateLayout;
    for (const int mode : {1, 4})
    {
        const auto dragged = [&](float x) {
            Host h(mode);
            h.hold(x, Fet::dialY);
            const auto runs = h.texts();
            const auto readout = std::find_if(runs.begin(), runs.end(), [](const Host::Text& run) {
                return !run.text.empty() && std::isdigit(static_cast<unsigned char>(run.text[0])) != 0
                    && run.text.find('.') != std::string::npos;
            });
            h.frame(x, Fet::dialY - 20); h.frame();
            return readout != runs.end() ? readout->text : std::string();
        };
        const std::string input = dragged(mode == 4 ? Fet::blueInputX : Fet::blackInputX),
                          output = dragged(mode == 4 ? Fet::blueOutputX : Fet::blackOutputX);
        std::printf("FET readouts while dragged, mode %d: INPUT \"%s\", OUTPUT \"%s\"\n", mode, input.c_str(), output.c_str());
        check(!input.empty() && input.find("dB") == std::string::npos && output.find("dB") != std::string::npos,
              "FET INPUT reads without a unit, OUTPUT in dB");
    }
}

// A host that stops running the plug-in leaves every reading at its last block's. The editor must then draw what it
// drew before the sound, on every face and with every meter choice, and what it drew during the sound once blocks
// arrive again. Each phase lasts as long as the slowest display on the face: the level readouts (6 dB a second).
void metersFallWhenStopped()
{
    struct Face { const char* name; int mode; uint32_t choice; float value; float x, y; };   // x, y: a key to press
    using Vca = multicompp::ui_detail::VcaFaceplateLayout;
    using Modern = multicompp::ui_detail::ModernFaceLayout;
    constexpr uint32_t none = ~uint32_t(0);
    constexpr float vcaKeyY = 0.5f * (Vca::keyY0 + Vca::keyY1);
    const auto vcaKey = [](int i) { return Vca::keysX + (Vca::keyW + Vca::keyGap) * static_cast<float>(i) + 0.5f * Vca::keyW; };
    const Face faces[] = {
        {"Opto gain reduction", 0, pid(ParamId::OptoMeter), 0, 0, 0},
        {"Opto output +10", 0, pid(ParamId::OptoMeter), 1, 0, 0},
        {"Opto output +4", 0, pid(ParamId::OptoMeter), 2, 0, 0},
        {"FET gain reduction", 1, pid(ParamId::FetMeter), 0, 0, 0},
        {"FET output +8", 1, pid(ParamId::FetMeter), 1, 0, 0},
        {"VCA input", 2, none, 0, vcaKey(0), vcaKeyY},
        {"VCA output", 2, none, 0, vcaKey(1), vcaKeyY},
        {"VCA gain reduction", 2, none, 0, vcaKey(2), vcaKeyY},
        {"Bus", 3, pid(ParamId::BusFade), 1, 0, 0},   // the fade at its end: its lamp does not blink
        {"FET BLUE gain reduction", 4, pid(ParamId::FetMeter), 0, 0, 0},
        {"Studio VCA input", 5, pid(ParamId::StudioVcaMeter), 0, 0, 0},
        {"Studio VCA output", 5, pid(ParamId::StudioVcaMeter), 1, 0, 0},
        {"Digital VU", 6, none, 0, 0, 0},
        {"Digital history", 6, none, 0, 0.5f * (Modern::vuX0 + Modern::vuX1), 0.5f * (Modern::vuTop + Modern::vuBottom)},
        {"Multiband", 7, none, 0, 0, 0},
    };
    for (const Face& face : faces)
    {
        Host h(face.mode);
        auto& plugin = h.ui.state;
        h.ui.instance = &plugin;
        ImGui::GetIO().DeltaTime = 1.0f / 30.0f;
        if (face.choice != none) h.ui.parameter(face.choice, face.value);
        if (face.y > 0.0f) h.click(face.x, face.y);
        const auto draw = [&](float seconds, bool running, float reduction, float level) {
            plugin.reduction = reduction;
            plugin.level = level;
            for (int i = 0; i < static_cast<int>(seconds * 30.0f); ++i)
            {
                if (running) plugin.processed += 1.0 / 30.0;
                h.frame();
            }
            std::vector<ImDrawVert> vertices;
            const ImDrawData* const drawn = ImGui::GetDrawData();
            for (int list = 0; list < drawn->CmdListsCount; ++list)
                for (const ImDrawVert& vertex : drawn->CmdLists[list]->VtxBuffer) vertices.push_back(vertex);
            return vertices;
        };
        const auto same = [](const std::vector<ImDrawVert>& a, const std::vector<ImDrawVert>& b) {
            return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](const ImDrawVert& l, const ImDrawVert& r) {
                return l.col == r.col && std::abs(l.pos.x - r.pos.x) < 0.1f && std::abs(l.pos.y - r.pos.y) < 0.1f;
            });
        };
        const auto rest = draw(1.5f, true, 0.0f, -120.0f);
        const auto sound = draw(5.0f, true, -12.0f, -6.0f);
        const auto stopped = draw(11.0f, false, -12.0f, -6.0f);
        const auto resumed = draw(5.0f, true, -12.0f, -6.0f);
        std::printf("%s: the sound moves the meters %d, at rest after the last block %d, as before when it resumes %d\n",
                    face.name, !same(sound, rest), same(stopped, rest), same(resumed, sound));
        check(!same(sound, rest) && same(stopped, rest), "the meters fall to rest when the host stops running the plug-in");
        check(same(resumed, sound), "the meters read as before once blocks arrive again");
    }
}

// The opposite fault: blocks that arrive late must not make the meters dip. From the second block on, the readings
// show unchanged for every block length and frame rate a host uses, also when it hands a block over in slices, one
// after the other while it computes.
void metersHoldWhileRunning()
{
    int dips = 0;
    for (const double rate : {44100.0, 48000.0, 192000.0})
        for (const int frames : {16, 512, 2048, 4096, 8192, 16384, 32768})
            for (const double refresh : {15.0, 30.0, 60.0, 144.0})
            for (const int slice : {32768, 256})
            {
                if (slice != 32768 && slice >= frames) continue;
                multicompp::ui_detail::MeterShare meters;
                const double block = frames / rate;
                const int slices = std::max(1, frames / slice);
                float least = 1.0f;
                for (int i = 0; i < static_cast<int>(20.0 * refresh); ++i)
                {
                    // The slices of the running block are through after a third of its time.
                    const double blocks = i / refresh / block, whole = std::floor(blocks);
                    const double sliced = std::min(1.0, std::ceil(3.0 * (blocks - whole) * slices) / slices);
                    multicompp::ui_detail::advanceMeterShare(meters, (whole + sliced) * block, static_cast<float>(1.0 / refresh));
                    // After the first two blocks and the 200 ms in which a share that fell before them is back at 1.
                    if (i / refresh > 2.0 * block + 0.25) least = std::min(least, meters.share);
                }
                if (least == 1.0f) continue;
                std::printf("%d frames at %.0f Hz in %d slices, drawn at %.0f Hz: the readings fall to %.3f\n", frames, rate,
                            slices, refresh, static_cast<double>(least));
                ++dips;
            }
    check(dips == 0, "the meters never dip while blocks arrive");

    // Nor may the meters outlast the audio after a long run: an editor that stood still for a while, clocks that differ.
    struct Run { const char* name; double seconds, clocks, stall; };
    for (const Run& run : {Run{"a short run", 5.0, 1.0, 0.0}, Run{"an editor that stood still for 2 s", 60.0, 1.0, 2.0},
                           Run{"two hours, clocks 100 ppm apart", 7200.0, 1.0001, 0.0}})
    {
        multicompp::ui_detail::MeterShare meters;
        double now = 0.0;
        const auto draw = [&](double dt, double until) {
            const double block = 512.0 / 48000.0;
            now += dt;
            multicompp::ui_detail::advanceMeterShare(meters, std::floor(std::min(now, until) * run.clocks / block) * block,
                                                     static_cast<float>(dt));
        };
        while (now < run.seconds / 3.0) draw(1.0 / 60.0, run.seconds);
        if (run.stall > 0.0) draw(run.stall, run.seconds);
        while (now < run.seconds) draw(1.0 / 60.0, run.seconds);
        const bool shown = meters.share == 1.0f;
        while (now < run.seconds + 5.0 && meters.share > 0.5f) draw(1.0 / 60.0, run.seconds);
        std::printf("%s: the readings are down by half %.2f s after the last block\n", run.name, now - run.seconds);
        check(shown && now - run.seconds < 0.4, "the meters fall soon after the last block");
    }
}

// The mode row under a host's face mask (multiCompSetHostFaces), by its tabs' presses: the allowed modes' tabs from
// the left in mode order, none for a single mode, all eight for an empty mask and for an editor without the plugin.
// A press where no tab is drawn selects nothing, and AUTO MAKEUP stays where it is. The Mode a host sets outside the
// mask still shows its face.
void hostFaces()
{
    const uint32_t modeId = pid(ParamId::Mode), autoMakeup = pid(ParamId::AutoMakeup);
    struct Case { const char* name; bool reachable; uint32_t mask; int start; std::vector<float> tabs; };
    const Case cases[] = {
        {"no mask", true, 0xFFu, 7, {0, 1, 2, 3, 4, 5, 6, 7}},
        {"empty mask", true, 0u, 7, {0, 1, 2, 3, 4, 5, 6, 7}},
        {"editor without the plugin", false, 0x08u, 7, {0, 1, 2, 3, 4, 5, 6, 7}},
        {"Opto, FET Black, VCA", true, 0x07u, 2, {0, 1, 2}},
        {"Opto, FET Black, VCA with Bus running", true, 0x07u, 3, {0, 1, 2}},
        {"Bus, Multiband", true, 0x88u, 7, {3, 7}},
        {"Bus", true, 0x08u, 3, {}},
        {"Multiband", true, 0x80u, 7, {}},
        {"Bus with Opto running", true, 0x08u, 0, {}},
    };
    for (const Case& c : cases)
    {
        Host h(c.start);
        h.ui.state.faces = c.mask;
        if (c.reachable) h.ui.instance = &h.ui.state;
        h.frame();
        for (int slot = 0; slot < 8; ++slot) h.canvasClick(At::tabX(slot), At::rowY);
        std::vector<float> chosen;
        for (const auto& event : h.ui.writes) if (event.parameter == modeId) chosen.push_back(event.value);
        h.canvasClick(At::autoMakeupX, At::rowY);
        std::printf("host faces %s: %zu of %zu tabs answered, AUTO MAKEUP writes=%d\n", c.name, chosen.size(),
                    c.tabs.size(), h.writes(autoMakeup));
        check(chosen == c.tabs, "the mode row draws the allowed modes' tabs from the left, none for a single mode");
        check(h.writes(autoMakeup) == 1, "AUTO MAKEUP answers under a face mask");
    }
    // FET BLUE's face under a strip's mask: the mask narrows the tabs, not the faces.
    Host blue(4);
    blue.ui.state.faces = 0x07u; blue.ui.instance = &blue.ui.state;
    blue.frame();
    blue.drag(multicompp::ui_detail::FetFaceplateLayout::blueTrimX,
              multicompp::ui_detail::FetFaceplateLayout::blueHeadroomY);
    check(blue.writes(pid(ParamId::FetBlueHeadroom)) > 0, "a mode outside the mask still shows its face");
}

// The editor a host builds into its own window (MULTICOMP2_EMBEDDED_UI, the MultiCompEmbeddedUi build of this file):
// the window is the canvas without the header, the mode row at its top at any window size, and there is no SETTINGS,
// no drawer and no resize grip. Every other test here but the drawer's runs against that build too: the faces answer
// at the canvas positions they have in the plug-in.
void embeddedWindow()
{
    namespace ui = multicompp::ui_detail;
    const uint32_t modeId = pid(ParamId::Mode), distortion = pid(ParamId::Distortion), bypass = pid(ParamId::Bypass);
    const float top = ui::kCanvasTop, bypassX = 0.5f * (At::Row::bypassX0 + At::Row::bypassX1);
    std::printf("embedded window: %d x %d, the canvas from y=%.0f\n", DAF_UI_DEFAULT_WIDTH, DAF_UI_DEFAULT_HEIGHT,
                static_cast<double>(top));
    check(ui::kEmbeddedUi && top == ui::kHeaderHeight && ui::kWindowHeight == ui::kDesignHeight - ui::kHeaderHeight,
          "the embedded window is the canvas without its header");
    check(DAF_UI_DEFAULT_WIDTH == 1120 && DAF_UI_DEFAULT_HEIGHT == 336 && ui::kWindowHeight == 336.0f,
          "DafPluginInfo.h opens the embedded editor at 1120 x 336");
    {
        Host h(0);
        const bool atTop = At::Row::y0 - top >= 0.0f && At::Row::y0 - top < 4.0f;
        h.canvasClick(At::tabX(3), At::rowY);
        h.canvasClick(bypassX, At::rowY);
        std::printf("embedded mode row: top edge %.0f px into the window, BUS writes=%d, BYPASS writes=%d\n",
                    static_cast<double>(At::Row::y0 - top), h.count(h.ui.writes, modeId, 3), h.writes(bypass));
        check(atTop && h.count(h.ui.writes, modeId, 3) == 1 && h.writes(bypass) == 1,
              "the embedded mode row is at the window's top and answers there");
    }
    for (int mode = 0; mode < 8; ++mode)
    {
        Host h(mode);
        // The header band would be drawn above the window's top edge.
        float highest = 0.0f;
        const ImDrawData* const drawn = ImGui::GetDrawData();
        for (int list = 0; list < drawn->CmdListsCount; ++list)
            for (const ImDrawVert& vertex : drawn->CmdLists[list]->VtxBuffer) highest = std::min(highest, vertex.pos.y);
        check(highest > -1.0f, "the embedded editor draws no header");
        h.canvasClick(At::settingsX, At::rowY);                           // where SETTINGS is in the plug-in
        h.canvasClick(At::driveX(At::soft), At::driveY(At::soft));        // where the drawer's DRIVE would be
        h.canvasClick(At::closeX, At::closeY);
        const int drawerWrites = h.writes(distortion);
        // No drawer covers the editor: the mode row still takes the pointer.
        const int next = (mode + 1) % 8;
        h.canvasClick(At::tabX(next), At::rowY);
        const float gx = At::designW - 7.0f, gy = At::designH - 7.0f;     // the plug-in's resize grip, the corner
        h.canvas(gx, gy); h.canvas(gx, gy, true); h.canvas(gx + 40, gy + 25, true); h.canvas(gx + 40, gy + 25);
        h.canvas();
        std::printf("embedded mode=%d drawer writes=%d next mode writes=%d size requests=%u\n", mode, drawerWrites,
                    h.count(h.ui.writes, modeId, static_cast<float>(next)), h.ui.sizeRequests);
        check(drawerWrites == 0 && h.count(h.ui.writes, modeId, static_cast<float>(next)) == 1,
              "the embedded editor has no SETTINGS and no drawer");
        check(h.ui.sizeRequests == 0, "the embedded editor has no resize grip");
    }
    {
        // Twice the size, then a window taller than the canvas: the row scales and letterboxes with the faces.
        Host twice(0, 2 * DAF_UI_DEFAULT_WIDTH, 2 * DAF_UI_DEFAULT_HEIGHT);
        twice.canvasClick(2.0f * At::tabX(1), 2.0f * (At::rowY - top) + top);
        Host tall(0, DAF_UI_DEFAULT_WIDTH, DAF_UI_DEFAULT_HEIGHT + 100);
        tall.canvasClick(At::tabX(2), At::rowY + 50.0f);
        std::printf("embedded window at 2x: FET BLACK writes=%d; 100 px taller: VCA writes=%d\n",
                    twice.count(twice.ui.writes, modeId, 1), tall.count(tall.ui.writes, modeId, 2));
        check(twice.count(twice.ui.writes, modeId, 1) == 1 && tall.count(tall.ui.writes, modeId, 2) == 1,
              "the embedded canvas scales and letterboxes from the mode row down");
    }
}
// ImGui's own surfaces (the save dialog, a typed value, tooltips, menus) draw in ImGui's default font. The editor makes
// that its embedded Regular face at the value size (17), not the framework's 13 px DejaVu Sans. The faces are compiled
// in, so every build has them: the atlas holds the ten SemiBold sizes and the Regular one, and anything less is a
// broken embed.
void defaultFontIsTheValueFace()
{
    Host h(0);
    const ImGuiIO& io = ImGui::GetIO();
    const float size = io.FontDefault != nullptr ? io.FontDefault->FontSize : 0.0f;
    std::printf("default font: %d faces in the atlas, default %.1f px\n", io.Fonts->Fonts.Size,
                static_cast<double>(size));
    check(io.Fonts->Fonts.Size == 11, "the atlas holds the editor's eleven embedded faces");
    check(io.FontDefault != nullptr && size == 17.0f, "ImGui's default font is the editor's face at the value size");
    // ImGui keeps its own copy of font data it does not own, so the source is compared by its bytes.
    const ImFontConfig* const source = io.FontDefault != nullptr ? io.FontDefault->Sources : nullptr;
    check(source != nullptr && source->FontDataSize == static_cast<int>(kMcFontRegular_len)
              && std::memcmp(source->FontData, kMcFontRegular, kMcFontRegular_len) == 0,
          "ImGui's default font is the embedded Regular face, apart from the panel's SemiBold");
}
}

// The editor reads and writes user presets under the home folder: an empty one of this run's own, so that no test sees
// or touches the user's.
struct OwnHome
{
    std::filesystem::path path = std::filesystem::temp_directory_path()
        / ("multicomp-ui-test-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    OwnHome()
    {
        std::filesystem::create_directories(path);
       #if defined(_WIN32)
        _putenv_s("APPDATA", path.string().c_str());
       #else
        setenv("HOME", path.c_str(), 1);
        unsetenv("XDG_CONFIG_HOME");
       #endif
    }
    ~OwnHome()
    {
        std::error_code error;
        std::filesystem::remove_all(path, error);
    }
};

int main(int argc, char** argv)
{
    const OwnHome home;
    const char* only = argc > 1 ? argv[1] : "all";
    const auto run = [&](const char* name) { return std::strcmp(only, "all") == 0 || std::strcmp(only, name) == 0; };
    if (run("solo")) hiddenSolo();
    if (run("switch")) gestures(controls, true);
    if (run("drag")) gestures(controls, false);
    if (run("hardware-switch")) gestures(hardwareControls, true);
    if (run("hardware-drag")) gestures(hardwareControls, false);
    if (run("hardware-hidden")) hardwareHidden();
    if (run("editor-close")) editorClosedMidDrag();
    if (run("hidden")) hiddenControls();
    if (run("output")) outputAccess();
    if (run("pull-sc")) vcaPullScFirstValue();
    // The settings drawer is the plug-in's; a host that embeds the editor has its window checked instead.
    const bool embedded = multicompp::ui_detail::kEmbeddedUi;
    if (!embedded && run("drawer")) settingsDrawer();
    if (!embedded && run("drawer-keys")) drawerKeysAndCorner();
    if (embedded && run("embedded")) embeddedWindow();
    if (run("numeric")) numericOwnership();
    if (run("right-click")) rightClickDuringDrag();
    if (run("headroom-wheel")) headroomWheel();
    if (run("slow-wheel")) slowWheel();
    if (run("keys")) keysAreTheHosts();
    if (run("popup-keys")) keysInPopups();
    if (run("reset-click")) resetClick();
    if (run("typed-text")) typedText();
    if (run("typed-table")) typedEntriesComplete();
    if (run("typed-everywhere")) typedEverywhere();
    if (run("vca-readout")) vcaCompressionReadout();
    if (run("typed-host-change")) hostChangeDropsTypedText();
    if (!embedded && run("presets")) presetList(duskdaf::userPresetDirectory("MultiComp2"));
    if (!embedded && run("preset-names")) userPresetNamesAndArrows(duskdaf::userPresetDirectory("MultiComp2"));
    if (!embedded && run("preset-list-room")) presetListRoom(duskdaf::userPresetDirectory("MultiComp2"));
    if (!embedded && run("save-problems")) saveProblems(duskdaf::userPresetDirectory("MultiComp2"));
    if (!embedded && run("credits")) creditsPanel(home.path);
    if (run("band-meter")) bandMeterAtRest();
    if (run("negative-zero")) noNegativeZero();
    if (run("fet-input")) fetInputReadout();
    if (run("meters-stopped")) metersFallWhenStopped();
    if (run("meters-running")) metersHoldWhileRunning();
    if (run("host-faces")) hostFaces();
    if (run("restore")) restoredFace();
    if (run("default-font")) defaultFontIsTheValueFace();
    std::printf("modern UI failures=%d\n", failures);
    return failures == 0 ? 0 : 1;
}
