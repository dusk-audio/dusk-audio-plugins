// Copyright (C) 2026 Dusk Audio — GNU GPL v3.0 or later (see repository LICENSE).
//
// Multi-Q 2's own knobs (the Digital detail-panel knobs, and the British
// stepped filter and console detent knobs) and their inline value fields, on
// the production editor: a click inside an open field stays in the field
// (dusk-audio/plugins#337), and everything else the knobs do is unchanged. See
// DuskValueFieldTest.hpp for the cases.
#include "DafUI.hpp"   // the window-free host (shared-daf/ui/tests/daf-ui-test-host), first on the path
#include "MultiQUI.cpp"
#include "DuskValueFieldTest.hpp"

// The DSP bridge (MultiQAccess.hpp) as an out-of-process UI sees it. Defined
// because a weak reference must still resolve when an Apple binary links.
float multiQGetInputPeakL(void*) noexcept { return 0; }
float multiQGetInputPeakR(void*) noexcept { return 0; }
float multiQGetOutputPeakL(void*) noexcept { return 0; }
float multiQGetOutputPeakR(void*) noexcept { return 0; }
const duskaudio::SpectrumRing* multiQGetOutputSpectrum(void*) noexcept { return nullptr; }
const duskaudio::SpectrumRing* multiQGetInputSpectrum(void*) noexcept { return nullptr; }
float multiQGetBandDynGain(void*, int) noexcept { return 0; }
float multiQGetLimiterGR(void*) noexcept { return 0; }
void multiQSetSolo(void*, int, bool) noexcept {}
int multiQGetSoloBand(void*) noexcept { return -1; }
bool multiQGetSoloDelta(void*) noexcept { return false; }
void multiQMatchStartLearnCurrent(void*, bool) noexcept {}
void multiQMatchStartLearnReference(void*, bool) noexcept {}
bool multiQMatchCompute(void*) noexcept { return false; }
void multiQMatchClear(void*) noexcept {}
bool multiQMatchIsLearning(void*) noexcept { return false; }
bool multiQMatchIsLearningCurrent(void*) noexcept { return false; }
bool multiQMatchIsLearningReference(void*) noexcept { return false; }
int multiQMatchFrameCount(void*) noexcept { return 0; }
bool multiQMatchHasCurrent(void*) noexcept { return false; }
bool multiQMatchHasReference(void*) noexcept { return false; }
bool multiQMatchHasCorrection(void*) noexcept { return false; }
void multiQMatchGetCurrentDb(void*, float*, int) noexcept {}
void multiQMatchGetReferenceDb(void*, float*, int) noexcept {}
void multiQMatchGetCorrectionDb(void*, float*, int) noexcept {}
std::string multiQGetUiPresets(void*) noexcept { return {}; }

// Typed entry on the Tube face's frequency switches (parseTubeSwitch): a printed
// position, a frequency with its unit, and a bare number read as Hz or kHz, whichever
// lands nearer a position.
void tubeSwitchTyping()
{
    static const char* const kKcs[] = { "3", "4", "5", "8", "10", "12", "16" };
    static const char* const kAttSel[] = { "5", "10", "20" };
    static const char* const kLowPk[] = { "200", "300", "500", "700", "1000" };
    static const char* const kCps[] = { "20", "30", "60", "100" };
    static const char* const kDip[] = { "200", "300", "500", "700", "1", "1.5", "2", "3", "4", "5", "7" };
    using DAF::TubeSwitchTyping;
    TubeSwitchTyping kcs { kKcs, mqp::kHfBoostHz, 7 }, attSel { kAttSel, mqp::kHfAttenHz, 3 },
                     lowPk { kLowPk, mqp::kMidLowHz, 5 }, cps { kCps, mqp::kLfBoostHz, 4 },
                     dip { kDip, mqp::kMidDipHz, 11 };
    struct Entry { TubeSwitchTyping* sw; const char* typed; int position; };   // -1: refused
    const Entry entries[] = {
        { &kcs, "8", 3 }, { &kcs, "6", 2 }, { &kcs, "12k", 5 }, { &kcs, "3 kHz", 0 }, { &kcs, "9500", 4 },
        { &kcs, "15 KCS", 6 }, { &attSel, "15", 2 }, { &attSel, "20", 2 }, { &lowPk, "0.7", 3 },
        { &lowPk, "1", 4 }, { &lowPk, "450 Hz", 2 }, { &cps, "100", 3 }, { &cps, "45", 2 },
        { &dip, "1.5", 5 }, { &dip, "250", 1 }, { &dip, "6k", 10 }, { &dip, "0.25 khz", 1 },
        { &kcs, "abc", -1 }, { &kcs, "-5", -1 }, { &kcs, "0", -1 }, { &kcs, "5 volts", -1 }, { &kcs, "", -1 },
    };
    for (const Entry& e : entries)
    {
        float out = -1.0f;
        const bool ok = DAF::parseTubeSwitch(e.typed, 0, e.sw, out);
        const bool pass = e.position < 0 ? ! ok : (ok && (int) out == e.position);
        dusktest::guards(pass, std::string("Tube switch typing \"") + e.typed + "\" -> "
                         + (e.position < 0 ? std::string("refused") : std::to_string(e.position)));
    }
}

// The units' IN switches and the mid-range unit's POWER, on the faceplates, from every host
// state (both parked mid network settings included): one click writes that one parameter,
// turned over, inside its own gesture (begin, write, end), and nothing else.
void tubePlateSwitches()
{
    dusktest::EditorHost<DAF::MultiQUI> host(960, 680, {{kParamEqType, 3.f}});
    struct Switch { const char* name; float x, y; uint32_t parameter; };
    const Switch switches[] = {
        {"program IN", 205.f, 414.f, kParamTubeEqProgramIn},
        {"mid-range IN", 108.f, 566.f, kParamTubeEqMidIn},
        {"mid-range POWER", 784.f, 590.f, kParamTubeEqMidEnabled},
    };
    int passed = 0;
    for (const Switch& sw : switches)
        for (int state = 0; state < 8; ++state)
        {
            const bool program = (state & 1) != 0, midPower = (state & 2) != 0, midEq = (state & 4) != 0;
            host.ui.parameter(kParamTubeEqProgramIn, program);
            host.ui.parameter(kParamTubeEqMidEnabled, midPower);
            host.ui.parameter(kParamTubeEqMidIn, midEq);
            host.frame();
            host.ui.hostEvents.clear();
            host.click(sw.x, sw.y);
            host.frame();
            const bool was = sw.parameter == kParamTubeEqProgramIn ? program
                           : sw.parameter == kParamTubeEqMidIn ? midEq : midPower;
            float value = -1.f;
            if (host.eventsSince(0) == 3 && host.protocolOk(0) && host.lastWrite(0, sw.parameter, value)
                && value == float(!was))
                ++passed;
            else
                std::printf("Tube %s: wrong host writes from host state %d\n", sw.name, state);
        }
    dusktest::guards(passed == 24, "Tube faceplate switches: " + std::to_string(passed) + "/24 clicks from every host state");
}

// Keyboard navigation reaches the same three switches, as it reached the routing menu they
// replaced. Tab from the header's BYPASS walks the face until each switch holds the navigation
// focus (a control that navigation skips is never reached; setting the focus by hand would not
// tell, since activation does not check the flag). There Space turns it off and Enter on again,
// each in one gesture. The focus shows as the switch's own ring, and ImGui's cursor is drawn
// neither round the switch nor round the header's BYPASS (which draws its own focus mark).
void tubePlateSwitchesByKeyboard()
{
    dusktest::EditorHost<DAF::MultiQUI> host(960, 680, {{kParamEqType, 3.f}});
    ImGuiWindow* window = ImGui::FindWindowByName("MultiQ2");
    ImGuiContext& ctx = *ImGui::GetCurrentContext();
    struct Switch { const char* id; uint32_t parameter; float x, y; };
    const Switch switches[] = {
        {"tprgin", kParamTubeEqProgramIn, 205.f, 414.f},
        {"tmidin", kParamTubeEqMidIn, 108.f, 566.f},
        {"tmidpw", kParamTubeEqMidEnabled, 784.f, 590.f},
    };
    auto countNear = [](ImU32 colour, auto&& near) {
        int n = 0;
        for (const auto* list : ImGui::GetDrawData()->CmdLists)
            for (const auto& vertex : list->VtxBuffer)
                if (vertex.col == colour && near(vertex.pos)) ++n;
        return n;
    };
    int passed = 0;
    for (const Switch& sw : switches)
    {
        ImGui::SetFocusID(window->GetID("rackbypass"), window);
        ctx.NavCursorVisible = true;
        host.frame();
        const ImU32 imguiCursor = ImGui::GetColorU32(ImGuiCol_NavCursor);
        const int headerCursor = countNear(imguiCursor, [](ImVec2 p) {
            return p.x > 844.f && p.x < 952.f && p.y > 40.f && p.y < 82.f; });   // round BYPASS
        const ImGuiID target = window->GetID(sw.id);
        bool reached = false;
        for (int step = 0; step < 400 && !reached; ++step)
        {
            host.key(ImGuiKey_Tab);
            reached = ctx.NavId == target;
        }
        host.frame();
        const int cursorVertices = countNear(imguiCursor, [&](ImVec2 p) {
            return std::abs(p.x - sw.x) < 24.f && std::abs(p.y - sw.y) < 36.f; });
        const int ringVertices = countNear(DAF::tubeTheme::focus, [&](ImVec2 p) {
            const float dx = p.x - sw.x, dy = p.y - sw.y;
            return dx * dx + dy * dy > 10.f * 10.f && dx * dx + dy * dy < 16.f * 16.f; });   // the 13 px ring
        auto turns = [&](ImGuiKey key, float to) {
            host.ui.hostEvents.clear();
            host.key(key);
            float value = -1.f;
            return host.eventsSince(0) == 3 && host.protocolOk(0) && host.lastWrite(0, sw.parameter, value) && value == to;
        };
        const bool space = reached && turns(ImGuiKey_Space, 0.f);
        const bool enter = space && turns(ImGuiKey_Enter, 1.f);
        if (headerCursor == 0 && reached && cursorVertices == 0 && ringVertices > 0 && space && enter)
            ++passed;
        else
            std::printf("Tube switch %s: ImGui cursor round BYPASS %d, reached by Tab %d, ImGui cursor vertices %d, "
                        "ring vertices %d, Space %d, Enter %d\n", sw.id, headerCursor, (int)reached, cursorVertices,
                        ringVertices, (int)space, (int)enter);
    }
    dusktest::guards(passed == 3, "Tube faceplate switches by keyboard: " + std::to_string(passed)
                     + "/3 reached by Tab, focus ring shown, turned by Space and Enter");
}

// Under the credits card the keyboard reaches nothing beneath it, in every mode. An arrow key
// moved the navigation focus and showed the cursor at the start of the next frame, ahead of the
// activation check, so a Space pressed in that frame worked the control under the card (BYPASS,
// a Tube switch); and the shortcuts ran under it (Down lowered the selected Digital band's gain,
// B toggled the bypass). Each key, then Space in the frame it lands, with BYPASS focused before
// the card opened: no host event, no activation, no navigation cursor, no popup.
void creditsBlockKeyboard()
{
    int writes = 0, activations = 0, cursors = 0, popups = 0, closed = 0;
    const ImGuiKey keys[] = {ImGuiKey_DownArrow, ImGuiKey_UpArrow, ImGuiKey_RightArrow, ImGuiKey_LeftArrow,
                             ImGuiKey_Tab, ImGuiKey_B, ImGuiKey_D, ImGuiKey_E, ImGuiKey_S, ImGuiKey_A,
                             ImGuiKey_Delete, ImGuiKey_1};
    for (int mode = 0; mode != 4; ++mode)
    {
        dusktest::EditorHost<DAF::MultiQUI> host(960, 680, {{kParamEqType, float(mode)}});
        ImGuiWindow* window = ImGui::FindWindowByName("MultiQ2");
        ImGuiContext& ctx = *ImGui::GetCurrentContext();
        ImGuiIO& io = ImGui::GetIO();
        for (ImGuiKey key : keys)
        {
            ImGui::SetFocusID(window->GetID("rackbypass"), window);
            ctx.NavCursorVisible = true;
            host.frame();
            host.click(100.f, 22.f);                 // the nameplate opens the credits card
            host.frame();
            host.ui.hostEvents.clear();
            io.AddKeyEvent(key, true);
            host.frame();
            activations += ctx.NavActivateId != 0;
            cursors += ImGui::GetIO().NavVisible;   // as this frame's navigation left it, before the editor hides the cursor
            io.AddKeyEvent(key, false);
            io.AddKeyEvent(ImGuiKey_Space, true);    // in the frame the key lands
            host.frame();
            activations += ctx.NavActivateId != 0;
            cursors += ImGui::GetIO().NavVisible;   // as this frame's navigation left it, before the editor hides the cursor
            io.AddKeyEvent(ImGuiKey_Space, false);
            host.frame();
            popups += !ctx.OpenPopupStack.empty();
            writes += host.eventsSince(0);
            host.key(ImGuiKey_Escape);               // closes the card
            host.frame();
            host.ui.hostEvents.clear();
            host.key(ImGuiKey_B);                    // and the shortcuts are back
            closed += host.eventsSince(0) == 3;
            host.key(ImGuiKey_B);
        }
    }
    const int cases = 4 * (int)(sizeof(keys) / sizeof(keys[0]));
    dusktest::guards(writes == 0 && activations == 0 && cursors == 0 && popups == 0 && closed == cases,
                     "Credits card, every mode: " + std::to_string(writes) + " host events, " + std::to_string(activations)
                     + " activations, " + std::to_string(cursors) + " cursors, " + std::to_string(popups)
                     + " popups under it; B works again after Escape in " + std::to_string(closed) + "/"
                     + std::to_string(cases));
}

void tubeMasterPower()
{
    dusktest::EditorHost<DAF::MultiQUI> host(960, 680, {{kParamEqType, 3.f}});
    int passed = 0;
    for (int routing = 0; routing < 8; ++routing)
    {
        host.ui.parameter(kParamTubeEqProgramIn, (routing & 1) != 0);
        host.ui.parameter(kParamTubeEqMidEnabled, (routing & 2) != 0);
        host.ui.parameter(kParamTubeEqMidIn, (routing & 4) != 0);
        for (bool bypass : {true, false})
        {
            host.ui.hostEvents.clear();
            host.click(900.f, 61.f);
            host.frame();
            // The program unit's lamp (left of the plates' middle) is lit while the plug-in
            // runs; the mid-range unit's (right of it) only while that unit is powered too.
            int programHighlights = 0, midHighlights = 0;
            ImRect program(FLT_MAX, FLT_MAX, -FLT_MAX, -FLT_MAX), mid(FLT_MAX, FLT_MAX, -FLT_MAX, -FLT_MAX);
            for (const auto* list : ImGui::GetDrawData()->CmdLists)
                for (const auto& vertex : list->VtxBuffer)
                    if (vertex.col == DAF::tubeTheme::lampHot)
                    {
                        if (vertex.pos.x < 436.f) { program.Add(vertex.pos); ++programHighlights; }
                        else                      { mid.Add(vertex.pos); ++midHighlights; }
                    }
            auto oneLamp = [](const ImRect& r, int highlights, float x0, float x1, float y0, float y1) {
                return highlights > 0 && r.Min.x > x0 && r.Max.x < x1 && r.Min.y > y0 && r.Max.y < y1
                    && r.GetWidth() < 8.f && r.GetHeight() < 8.f;
            };
            const bool midPowered = (routing & 2) != 0;
            const bool lamps = bypass ? programHighlights + midHighlights == 0
                                      : oneLamp(program, programHighlights, 100.f, 170.f, 345.f, 415.f)
                                        && (midPowered ? oneLamp(mid, midHighlights, 750.f, 815.f, 485.f, 555.f)
                                                       : midHighlights == 0);
            float value = -1.f;
            // Three events, every write inside an open gesture on its own parameter: begin,
            // write and end on Bypass, in that order.
            if (host.eventsSince(0) == 3 && host.protocolOk(0) && host.lastWrite(0, kParamBypass, value)
                && value == float(bypass) && lamps)
                ++passed;
        }
    }
    dusktest::guards(passed == 16, "Tube faceplate lamps and master bypass: " + std::to_string(passed) + "/16 routing and bypass states");
}

void masterBypassAcrossModes()
{
    int passed = 0;
    for (int mode = 0; mode != 4; ++mode)
    {
        dusktest::EditorHost<DAF::MultiQUI> host(960, 680, {{kParamEqType, float(mode)}});
        for (bool bypass : {true, false})
        {
            host.ui.hostEvents.clear();
            host.click(900.f, 61.f);
            float value = -1.f;
            if (host.eventsSince(0) == 3 && host.protocolOk(0) && host.lastWrite(0, kParamBypass, value)
                && value == float(bypass))
                ++passed;
        }
    }
    dusktest::guards(passed == 8, "Header bypass: " + std::to_string(passed) + "/8 mode and bypass states");
}

// Read the graph's clipped draw commands, then service the editor's actual
// host resize request. This exercises the toolbar and the repositioned knobs.
void graphVisibility()
{
    dusktest::EditorHost<DAF::MultiQUI> host(960, 680, {{kParamEqType, 3.f}});
    auto hasPlot = [](float width, float height) {
        for (const auto* list : ImGui::GetDrawData()->CmdLists)
            for (const auto& cmd : list->CmdBuffer)
                if (cmd.ElemCount && std::abs(cmd.ClipRect.z - cmd.ClipRect.x - width) < 0.1f
                                  && std::abs(cmd.ClipRect.w - cmd.ClipRect.y - height) < 0.1f)
                    return true;
        return false;
    };
    auto acceptHeight = [&](uint expected) {
        if (host.ui.sizeRequests.size() != 1) return false;
        const auto request = host.ui.sizeRequests.back();
        host.ui.sizeRequests.clear();
        host.ui.width = request.width;
        host.ui.height = request.height;
        host.io().DisplaySize = ImVec2((float)request.width, (float)request.height);
        host.frame();
        return request.width == 960 && request.height == expected;
    };
    bool ok = hasPlot(872, 126);
    host.click(697, 22);  // Tube Hide Graph
    ok &= acceptHeight(544);
    ok &= !hasPlot(872, 126);
    host.drag(255, 174, 0, -20); // LF Boost, in the reclaimed graph band
    bool boostMoved = false;
    for (const auto& event : host.ui.hostEvents)
        if (event.kind == dusktest::HostEvent::Write && event.parameter == kParamTubeEqLfBoostGain && event.value > 0)
            boostMoved = true;
    ok &= boostMoved;
    host.ui.hostEvents.clear();

    host.ui.parameter(kParamEqType, 2.f); host.frame();
    ok &= acceptHeight(680);
    ok &= hasPlot(942, 116); // hiding Tube left British open
    host.click(697, 22);    // British Hide Graph
    ok &= acceptHeight(556);
    ok &= !hasPlot(942, 116);
    host.ui.parameter(kParamEqType, 3.f); host.frame();
    ok &= acceptHeight(544);
    ok &= !hasPlot(872, 126); // Tube remembered the earlier click
    host.click(697, 22);
    ok &= acceptHeight(680);
    ok &= hasPlot(872, 126);
    host.ui.parameter(kParamEqType, 2.f); host.frame();
    ok &= acceptHeight(556);
    ok &= !hasPlot(942, 116);
    host.click(697, 22);
    ok &= acceptHeight(680);
    ok &= hasPlot(942, 116);
    ok &= host.ui.hostEvents.empty();
    dusktest::guards(ok, "British and Tube independently hide, resize, edit and restore their graphs");
}

// The hardware faces and Digital all expose the same four tab hit targets.
void modeTabs()
{
    dusktest::EditorHost<DAF::MultiQUI> host(DAF_UI_DEFAULT_WIDTH, DAF_UI_DEFAULT_HEIGHT, {});
    int passed = 0;
    for (int from = 0; from < 4; ++from)
        for (int to = 0; to < 4; ++to)
        {
            host.ui.parameter(kParamEqType, float(from));
            host.frame();
            host.ui.hostEvents.clear();
            const float x = 20.f + 96.f * to; // just inside each tab at the rack's left edge
            host.move(x, 61.f);
            char id[16];
            std::snprintf(id, sizeof(id), "char%d", to);
            const bool tab = ImGui::GetCurrentContext()->HoveredId == ImGui::FindWindowByName("MultiQ2")->GetID(id);
            host.click(x, 61.f);
            const auto& events = host.ui.hostEvents;
            using Event = dusktest::HostEvent;
            const bool change = events.size() == 3 &&
                events[0].kind == Event::Begin && events[1].kind == Event::Write && events[2].kind == Event::End &&
                events[0].parameter == kParamEqType && events[1].parameter == kParamEqType &&
                events[2].parameter == kParamEqType && events[1].value == float(to);
            if (tab && (from == to ? events.empty() : change)) ++passed;
        }
    dusktest::guards(passed == 16, "Fixed mode tabs: " + std::to_string(passed) + "/16 source and destination pairs");
}

void minimumRackSize()
{
    dusktest::EditorHost<DAF::MultiQUI> host(DAF_UI_DEFAULT_WIDTH, DAF_UI_DEFAULT_HEIGHT, {});
    host.drag(float(host.ui.width) - 5, float(host.ui.height) - 5, -600, -450);
    const auto size = host.ui.sizeRequests.empty() ? DAF::UI::SizeRequest{} : host.ui.sizeRequests.back();
    dusktest::guards(size.width == 576 && size.height == 408,
                     "Resize grip reaches the 60% face: " + std::to_string(size.width) + " x " + std::to_string(size.height));
}

// The '?' overlay covers the face for the keyboard as well as the pointer. With the header's
// BYPASS focused by keyboard navigation, Space toggles it; with the overlay up, the Space that
// closes the overlay reaches nothing beneath it; once it is closed, Space works the button again.
void helpOverlayBlocksKeyboard()
{
    dusktest::EditorHost<DAF::MultiQUI> host(960, 680, {});
    ImGuiWindow* window = ImGui::FindWindowByName("MultiQ2");
    const ImGuiID bypassId = window->GetID("rackbypass");
    auto focusBypass = [&] {
        ImGui::SetFocusID(bypassId, window);                    // where Tab or the arrows leave it
        ImGui::GetCurrentContext()->NavCursorVisible = true;    // with the cursor shown
        host.frame();
    };
    auto spaceToggles = [&](float to) {
        host.ui.hostEvents.clear();
        host.key(ImGuiKey_Space);
        float value = -1.f;
        return host.eventsSince(0) == 3 && host.protocolOk(0) && host.lastWrite(0, kParamBypass, value) && value == to;
    };
    focusBypass();
    const bool keyboardWorks = spaceToggles(1.f) && spaceToggles(0.f);

    host.modifier(ImGuiMod_Shift, true);
    host.key(ImGuiKey_Slash);                                   // '?' opens the overlay
    host.modifier(ImGuiMod_Shift, false);
    host.ui.hostEvents.clear();
    host.key(ImGuiKey_Space);                                   // closes it, and nothing else
    const bool blocked = host.eventsSince(0) == 0;
    host.key(ImGuiKey_Space);                                   // the cursor stays hidden after it
    const bool staysHidden = host.eventsSince(0) == 0;
    host.key(ImGuiKey_Tab);                                     // until navigation brings it back
    const bool shownByTab = ImGui::GetCurrentContext()->NavCursorVisible;

    focusBypass();
    const bool worksAfter = spaceToggles(1.f);
    dusktest::guards(keyboardWorks && blocked && staysHidden && shownByTab && worksAfter,
                     std::string("Help overlay: Space on a focused BYPASS ") + (keyboardWorks ? "toggles it" : "does NOT toggle it")
                     + ", under the overlay " + (blocked ? "reaches nothing" : "STILL TOGGLES IT")
                     + ", after it closes " + (staysHidden ? "reaches nothing" : "TOGGLES IT")
                     + " until Tab " + (shownByTab ? "shows the cursor" : "does NOT show the cursor")
                     + ", and on BYPASS " + (worksAfter ? "toggles it again" : "does NOT toggle it"));
}

// Ctrl+0 asks for the default size of the layout the frame ends on, and that is the frame's only
// size request. A layout change in the same frame (here the character, with Tube's graph hidden)
// used to request its own size after the reset and undo it.
void resetSizeWinsTheFrame()
{
    dusktest::EditorHost<DAF::MultiQUI> host(960, 680, {{kParamEqType, 3.f}});
    auto accept = [&] {
        if (host.ui.sizeRequests.empty()) return;
        const auto request = host.ui.sizeRequests.back();
        host.ui.sizeRequests.clear();
        host.ui.width = request.width;
        host.ui.height = request.height;
        host.io().DisplaySize = ImVec2((float) request.width, (float) request.height);
        host.idle(2);
    };
    host.click(697, 22);                                        // Tube Hide Graph: 960 x 544
    accept();
    host.drag(float(host.ui.width) - 5, float(host.ui.height) - 5, 240, 136);   // grow the window with the grip
    accept();
    const auto zoomed = std::to_string(host.ui.width) + " x " + std::to_string(host.ui.height);
    // io.KeyCtrl: ImGui swaps Cmd and Ctrl on macOS (AddKeyEvent), so there it is Cmd+0.
    const ImGuiKey ctrl = host.io().ConfigMacOSXBehaviors ? ImGuiMod_Super : ImGuiMod_Ctrl;
    auto resetWithCharacter = [&](float character) {
        host.modifier(ctrl, true);
        host.ui.parameter(kParamEqType, character);             // lands in the same frame as the 0
        host.key(ImGuiKey_0);
        host.modifier(ctrl, false);
        const auto requests = host.ui.sizeRequests;
        accept();
        return requests;
    };
    const auto toDigital = resetWithCharacter(0.f);             // the full layout: 960 x 680
    host.drag(float(host.ui.width) - 5, float(host.ui.height) - 5, 240, 170);
    accept();
    const auto toTube = resetWithCharacter(3.f);                // Tube's graph still hidden: 960 x 544
    auto only = [](const std::vector<DAF::UI::SizeRequest>& r, uint w, uint h) {
        return r.size() == 1 && r[0].width == w && r[0].height == h;
    };
    auto describe = [](const std::vector<DAF::UI::SizeRequest>& r) {
        std::string s;
        for (const auto& q : r) s += " " + std::to_string(q.width) + " x " + std::to_string(q.height);
        return s.empty() ? std::string(" none") : s;
    };
    dusktest::guards(only(toDigital, 960, 680) && only(toTube, 960, 544),
                     "Ctrl+0 with a layout change in the frame (from " + zoomed + "): requests" + describe(toDigital)
                     + " to Digital (960 x 680 alone),"+ describe(toTube) + " to Tube (960 x 544 alone)");
}

int main()
{
    dusktest::isolateHome(MULTIQ_UI_TEST_HOME);
    tubeSwitchTyping();
    helpOverlayBlocksKeyboard();
    resetSizeWinsTheFrame();
    tubePlateSwitches();
    tubePlateSwitchesByKeyboard();
    creditsBlockKeyboard();
    tubeMasterPower();
    masterBypassAcrossModes();
    graphVisibility();
    modeTabs();
    minimumRackSize();
    using dusktest::ValueFieldKnob;

    // Digital (the default character): the detail panel of the selected band
    // (band 5, "Mid", by default). drawDetailPanel: knob row centre DPY0 + 58,
    // radius 34, FREQ at x 128, Q at x 206.
    const int band = 4;
    ValueFieldKnob freq;
    freq.name = "Digital FREQ knob";
    freq.x = 128.0f; freq.y = 618.0f; freq.radius = 34.0f; freq.aboveField = -20.0f;
    freq.outside = ImVec2(167.0f, 662.0f);   // under the gap between FREQ and Q
    freq.parameters = { (uint32_t) mqidx::freq(band) };
    freq.valueParameter = (uint32_t) mqidx::freq(band);
    freq.start = { { freq.valueParameter, 500.0f } };
    freq.typed = "2000"; freq.committed = 2000.0f;
    freq.resetModifier = ImGuiMod_Super;   // Cmd (macOS) / Ctrl+click
    freq.resetParameter = freq.valueParameter; freq.resetValue = DAF::mqDef(freq.valueParameter);
    freq.hover = ValueFieldKnob::Hover::Nothing;   // the value is always drawn in the cap

    ValueFieldKnob q = freq;
    q.name = "Digital Q knob";
    q.x = 206.0f;
    q.parameters = { (uint32_t) mqidx::q(band) };
    q.valueParameter = (uint32_t) mqidx::q(band);
    q.start = { { q.valueParameter, 2.0f } };
    q.typed = "4"; q.committed = 4.0f;
    q.resetParameter = q.valueParameter; q.resetValue = DAF::mqDef(q.valueParameter);

    // British: the FourKEQUI layout (drawColumns), graph shown: cY(y) = y.
    const dusktest::Values british = { { kParamEqType, (float) DAF::kBritishModeIndex } };
    ValueFieldKnob hpf;
    hpf.name = "British HPF knob";
    hpf.x = 113.0f; hpf.y = 314.0f; hpf.radius = 28.0f; hpf.aboveField = -18.0f;
    hpf.outside = ImVec2(113.0f, 383.0f);   // between the HPF and LPF knobs
    hpf.parameters = { kParamBritishHpfEnabled, kParamBritishHpfFreq };
    hpf.valueParameter = kParamBritishHpfFreq;
    hpf.start = british;
    hpf.start.push_back({ kParamBritishHpfEnabled, 1.0f });
    hpf.start.push_back({ kParamBritishHpfFreq, 120.0f });   // the 120 detent, mid-travel
    hpf.typed = "200"; hpf.committed = 200.0f;
    hpf.resetModifier = ImGuiMod_Super;   // back to OUT
    hpf.resetParameter = kParamBritishHpfEnabled; hpf.resetValue = 0.0f;

    ValueFieldKnob lfGain;
    lfGain.name = "British LF GAIN knob";
    lfGain.x = 258.5f; lfGain.y = 314.0f; lfGain.radius = 28.0f; lfGain.aboveField = -18.0f;
    lfGain.outside = ImVec2(258.5f, 383.0f);   // between LF GAIN and LF FREQ
    lfGain.parameters = { kParamBritishLfGain };
    lfGain.valueParameter = kParamBritishLfGain;
    lfGain.start = british;
    lfGain.start.push_back({ kParamBritishLfGain, 3.0f });
    lfGain.typed = "6"; lfGain.committed = 6.0f;
    lfGain.resetModifier = ImGuiMod_Super;
    lfGain.resetParameter = kParamBritishLfGain; lfGain.resetValue = DAF::mqDef(kParamBritishLfGain);

    ValueFieldKnob lfFreq = lfGain;
    lfFreq.name = "British LF FREQ knob";
    lfFreq.y = 452.0f;
    lfFreq.parameters = { kParamBritishLfFreq };
    lfFreq.valueParameter = kParamBritishLfFreq;
    lfFreq.start = british;
    lfFreq.start.push_back({ kParamBritishLfFreq, 300.0f });   // a detent away from the 100 Hz default
    lfFreq.typed = "150"; lfFreq.committed = 150.0f;
    lfFreq.resetParameter = kParamBritishLfFreq; lfFreq.resetValue = DAF::mqDef(kParamBritishLfFreq);

    // The design size (DAF_UI_DEFAULT_WIDTH is wider and letterboxes).
    dusktest::ValueFieldSuite<DAF::MultiQUI> suite(960, 680);
    suite.run(freq, q);
    suite.run(q, freq);
    suite.run(hpf, lfGain);
    suite.run(lfGain, hpf);
    suite.run(lfFreq, hpf);

    return dusktest::summary();
}
