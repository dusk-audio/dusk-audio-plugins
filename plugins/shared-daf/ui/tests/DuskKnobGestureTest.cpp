// Copyright (C) 2026 Dusk Audio — GNU GPL v3.0 or later.
#include "DearImGui/imgui.h"
#include "../DuskImGuiWidgets.hpp"
#include <cmath>
#include <cstdio>
#include <cstring>

struct Host final : duskdaf::ParamHost
{
    int begins = 0, ends = 0, edits = 0;
    void beginEdit(uint32_t) override { ++begins; }
    void endEdit(uint32_t) override { ++ends; }
    void setParam(uint32_t, float) override { ++edits; }
};

int main()
{
    int failures = 0;
    const auto check = [&](bool ok, const char* message) {
        std::printf("%s %s\n", ok ? "PASS" : "FAIL", message);
        failures += !ok;
    };
    for (float previousY : {20.0f, 200.0f, 260.0f})
    {
        ImGui::CreateContext();
        auto& io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.DisplaySize = ImVec2(400, 300);
        io.DeltaTime = 1.0f / 60.0f;
        unsigned char* pixels; int width, height;
        io.Fonts->GetTexDataAsRGBA32(&pixels, &width, &height);
        Host host;
        duskdaf::DuskPanel panel;
        float value = 0.5f;
        const auto frame = [&] {
            ImGui::NewFrame();
            ImGui::SetNextWindowPos(ImVec2(0, 0));
            ImGui::SetNextWindowSize(ImVec2(400, 300));
            ImGui::Begin("test", nullptr, ImGuiWindowFlags_NoTitleBar
                | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove
                | ImGuiWindowFlags_NoSavedSettings);
            panel.begin(1.0f, ImVec2(0, 0), ImGui::GetFont(), &host);
            panel.knob("knob", 0, 0, 1, 100, 100, 30, value, 0.5f);
            ImGui::End();
            ImGui::Render();
        };
        io.AddMousePosEvent(200, previousY);
        frame(); frame();
        // Real backends can deliver both events before the next UI frame.
        io.AddMousePosEvent(100, 100);
        io.AddMouseButtonEvent(0, true);
        frame();
        check(value == 0.5f && host.edits == 0,
              "coalesced approach and press do not change the value");
        check(host.begins == 1, "press opens exactly one host gesture");
        io.AddMousePosEvent(100, 88);
        frame();
        check(std::abs(value - 0.56f) < 1.0e-6f,
              "drag uses only the twelve pixels after the press");
        io.AddKeyEvent(ImGuiMod_Shift, true);
        frame();
        io.AddMousePosEvent(100, 78);
        frame();
        check(std::abs(value - 0.568f) < 1.0e-6f,
              "shift fine adjustment keeps its existing sensitivity");
        io.AddMouseButtonEvent(0, false);
        frame();
        check(host.ends == 1, "release closes exactly one host gesture");
        ImGui::DestroyContext();
    }

    // A caller's own entry target (the read-out under a knob) opens the inline
    // field. A second click on that target while the field is open is not a
    // click-away: the field stays open and keeps what was typed. A click
    // anywhere else still closes it.
    {
        ImGui::CreateContext();
        auto& io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.DisplaySize = ImVec2(400, 300);
        io.DeltaTime = 1.0f / 60.0f;
        unsigned char* pixels; int width, height;
        io.Fonts->GetTexDataAsRGBA32(&pixels, &width, &height);
        Host host;
        duskdaf::DuskPanel panel;
        float value = 0.5f;
        const auto frame = [&] {
            ImGui::NewFrame();
            ImGui::SetNextWindowPos(ImVec2(0, 0));
            ImGui::SetNextWindowSize(ImVec2(400, 300));
            ImGui::Begin("test", nullptr, ImGuiWindowFlags_NoTitleBar
                | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove
                | ImGuiWindowFlags_NoSavedSettings);
            panel.begin(1.0f, ImVec2(0, 0), ImGui::GetFont(), &host);
            ImGui::SetCursorScreenPos(ImVec2(60, 150));
            ImGui::InvisibleButton("##entry", ImVec2(80, 20));
            if (ImGui::IsItemClicked()) panel.openValueEdit("knob", value);
            panel.knob("knob", 0, 0, 1, 100, 100, 30, value, 0.5f);
            ImGui::End();
            ImGui::Render();
        };
        const auto click = [&](float x, float y) {
            io.AddMousePosEvent(x, y);
            frame();
            io.AddMouseButtonEvent(0, true);
            frame();
            io.AddMouseButtonEvent(0, false);
            frame();
            frame();
        };
        frame();
        click(100, 160);
        check(panel.isEditingValue("knob"), "a click on the entry target opens the field");
        click(100, 160);
        check(panel.isEditingValue("knob"), "a second click on the entry target keeps the field open");
        io.AddInputCharactersUTF8("0.7");
        frame();
        click(100, 160);
        check(panel.isEditingValue("knob"), "a re-click after typing keeps the field open");
        io.AddKeyEvent(ImGuiKey_Enter, true);
        frame();
        io.AddKeyEvent(ImGuiKey_Enter, false);
        frame();
        check(std::abs(value - 0.7f) < 1.0e-6f && !panel.isEditingValue("knob"),
              "text typed before a re-click commits on Enter");
        click(100, 160);
        click(300, 260);
        check(!panel.isEditingValue("knob"), "a click elsewhere still closes the field");

        // Text kept across a re-click still commits when focus leaves the field:
        // ImGui forgets the edit when it re-activates the field, the text does not.
        click(100, 160);
        io.AddInputCharactersUTF8("0.3");
        frame();
        click(100, 160);
        click(300, 260);
        check(std::abs(value - 0.3f) < 1.0e-6f && !panel.isEditingValue("knob"),
              "text kept across a re-click commits on a click elsewhere");
        ImGui::DestroyContext();
    }

    // Two knobs, each with its entry target drawn just before it. Moving from one
    // open field to the other knob's entry target commits the open field first,
    // whichever of the two is drawn earlier, and a click inside the open field
    // stays in the field: it is not a press on the knob underneath.
    {
        ImGui::CreateContext();
        auto& io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.DisplaySize = ImVec2(400, 300);
        io.DeltaTime = 1.0f / 60.0f;
        unsigned char* pixels; int width, height;
        io.Fonts->GetTexDataAsRGBA32(&pixels, &width, &height);
        Host host;
        duskdaf::DuskPanel panel;
        float a = 0.5f, b = 0.5f;
        bool drawA = true;
        const auto frame = [&] {
            ImGui::NewFrame();
            ImGui::SetNextWindowPos(ImVec2(0, 0));
            ImGui::SetNextWindowSize(ImVec2(400, 300));
            ImGui::Begin("test", nullptr, ImGuiWindowFlags_NoTitleBar
                | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove
                | ImGuiWindowFlags_NoSavedSettings);
            panel.begin(1.0f, ImVec2(0, 0), ImGui::GetFont(), &host);
            if (drawA)
            {
                ImGui::SetCursorScreenPos(ImVec2(60, 150));
                ImGui::InvisibleButton("##entryA", ImVec2(80, 20));
                if (ImGui::IsItemClicked()) panel.openValueEdit("A", a);
                panel.knob("A", 0, 0, 1, 100, 100, 30, a, 0.5f);
            }
            ImGui::SetCursorScreenPos(ImVec2(260, 150));
            ImGui::InvisibleButton("##entryB", ImVec2(80, 20));
            if (ImGui::IsItemClicked()) panel.openValueEdit("B", b);
            panel.knob("B", 1, 0, 1, 300, 100, 30, b, 0.5f);
            ImGui::End();
            ImGui::Render();
        };
        const auto click = [&](float x, float y) {
            io.AddMousePosEvent(x, y);
            frame();
            io.AddMouseButtonEvent(0, true);
            frame();
            io.AddMouseButtonEvent(0, false);
            frame();
            frame();
        };
        frame();
        click(300, 160);                       // open B (drawn later)
        io.AddInputCharactersUTF8("0.2");
        frame();
        click(100, 160);                       // A's entry is drawn before B's field
        check(std::abs(b - 0.2f) < 1.0e-6f, "the open field commits before an earlier knob's field opens");
        check(panel.isEditingValue("A"), "the earlier knob's field opens after the commit");
        io.AddInputCharactersUTF8("0.8");
        frame();
        click(300, 160);                       // B's entry is drawn after A's field
        check(std::abs(a - 0.8f) < 1.0e-6f, "the open field commits before a later knob's field opens");
        check(panel.isEditingValue("B"), "the later knob's field opens after the commit");

        const int begins = host.begins, ends = host.ends;
        const float before = b;
        click(300, 100);                       // inside B's field, over B's knob
        check(panel.isEditingValue("B"), "a click inside the open field keeps it open");
        check(host.begins == begins && host.ends == ends && b == before,
              "a click inside the open field is not a gesture on the knob under it");

        // An open field that does not draw any more (its knob went away) hands
        // over to the field asked for.
        io.AddKeyEvent(ImGuiKey_Escape, true);
        frame();
        io.AddKeyEvent(ImGuiKey_Escape, false);
        frame();
        click(100, 160);
        check(panel.isEditingValue("A"), "A opens again");
        drawA = false;
        click(300, 160);
        check(panel.isEditingValue("B"), "a field asked for while an undrawn one is open still opens");
        drawA = true;
        frame();

        // An open field whose text does not parse hands over too, dropping that
        // text, and a double-click on another knob in that state leaves no host
        // gesture open and drags nothing.
        io.AddKeyEvent(ImGuiKey_Escape, true);
        frame();
        io.AddKeyEvent(ImGuiKey_Escape, false);
        frame();
        click(100, 160);
        io.AddInputCharactersUTF8("abc");
        io.AddKeyEvent(ImGuiKey_Enter, true);
        frame();
        io.AddKeyEvent(ImGuiKey_Enter, false);
        frame();
        check(panel.isEditingValue("A"), "unparseable text keeps its field open");
        const float aBefore = a, bBefore = b;
        const int openBegins = host.begins, openEnds = host.ends;
        io.AddMousePosEvent(300, 100);
        frame();
        io.AddMouseButtonEvent(0, true);   // double-click B's knob
        frame();
        io.AddMouseButtonEvent(0, false);
        frame();
        io.AddMouseButtonEvent(0, true);
        frame();
        io.AddMousePosEvent(300, 60);      // and drag while still holding
        frame();
        io.AddMouseButtonEvent(0, false);
        frame();
        frame();
        check(panel.isEditingValue("B"), "a double-click on another knob opens its field");
        check(a == aBefore && b == bBefore, "the dropped text and the held press change nothing");
        check(host.begins - openBegins == host.ends - openEnds,
              "every host gesture the double-click opened is closed exactly once");
        ImGui::DestroyContext();
    }
    for (float scale : {1.0f, 1.5f})
        for (bool external : {false, true})
    {
        ImGui::CreateContext();
        auto& io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.DisplaySize = ImVec2(600, 450);
        io.DeltaTime = 1.0f / 60.0f;
        unsigned char* pixels; int width, height;
        io.Fonts->GetTexDataAsRGBA32(&pixels, &width, &height);
        Host host;
        duskdaf::DuskPanel panel;
        float value = 0.5f;
        const ImVec2 entry(100, 180);
        ImVec2 fieldMin, fieldMax;
        const auto frame = [&] {
            ImGui::NewFrame();
            ImGui::SetNextWindowPos(ImVec2(0, 0));
            ImGui::SetNextWindowSize(io.DisplaySize);
            ImGui::Begin("entry", nullptr, ImGuiWindowFlags_NoTitleBar
                | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove);
            panel.begin(scale, ImVec2(0, 0), ImGui::GetFont(), &host);
            panel.knob("knob", 0, 0, 1, 100, 100, 30, value, 0.5f,
                false, true, "%.2f", "", 0, false, false, nullptr,
                false, 1, 0, nullptr, false, nullptr, external, 0, 0,
                false, false, 9.5f, false, false, nullptr, nullptr,
                nullptr, false, nullptr, external ? &entry : nullptr);
            fieldMin = ImGui::GetItemRectMin();
            fieldMax = ImGui::GetItemRectMax();
            ImGui::End();
            ImGui::Render();
        };
        frame();
        panel.openValueEdit("knob", value, "0.50");
        frame(); frame();
        const float expectedY = (external ? entry.y : 100.0f) * scale;
        check(std::abs(fieldMin.x - (100.0f - 29.0f) * scale) < 0.01f
              && std::abs(fieldMin.y - (expectedY - 11.0f * scale)) < 0.01f,
              "inline field uses the requested readout position; default stays at the knob");
        io.AddInputCharactersUTF8("0.75"); frame();
        io.AddKeyEvent(ImGuiKey_Enter, true); frame();
        io.AddKeyEvent(ImGuiKey_Enter, false); frame();
        check(value == 0.75f && host.begins == 1 && host.ends == 1 && host.edits == 1,
              "typed entry commits one balanced host gesture");
        panel.openValueEdit("knob", value, "0.75"); frame(); frame();
        io.AddInputCharactersUTF8("invalid"); frame();
        io.AddKeyEvent(ImGuiKey_Enter, true); frame();
        io.AddKeyEvent(ImGuiKey_Enter, false); frame();
        check(panel.isEditingValue("knob") && value == 0.75f && host.edits == 1,
              "invalid entry remains editable without changing the host");
        io.AddKeyEvent(ImGuiKey_Escape, true); frame();
        check(!panel.isEditingValue("knob") && value == 0.75f && host.edits == 1,
              "Escape cancels the field without a host edit");
        ImGui::DestroyContext();
    }

    // With keyboard navigation on, as the framework runs ImGui, an arrow key and then Space activate the knob clicked
    // last. That is no press: there is no pointer to drag it, and it used to jump to the end of its range. The knob
    // still takes a press after it.
    //
    // A press with the reset modifier returns the knob to its default and drags nothing: Alt everywhere, with Cmd on
    // macOS and Ctrl elsewhere. ImGui swaps Cmd and Ctrl on macOS, and makes a left click with Ctrl a right one there.
    struct Modifier { const char* name; ImGuiKey key; bool mac, resets; };
    for (const Modifier& modifier : {Modifier{"no modifier", ImGuiKey_None, false, false},
                                     Modifier{"Alt", ImGuiMod_Alt, false, true}, Modifier{"Ctrl", ImGuiMod_Ctrl, false, true},
                                     Modifier{"Option on macOS", ImGuiMod_Alt, true, true},
                                     Modifier{"Cmd on macOS", ImGuiMod_Super, true, true},
                                     Modifier{"Ctrl on macOS", ImGuiMod_Ctrl, true, false}})
    {
        ImGui::CreateContext();
        auto& io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.DisplaySize = ImVec2(400, 300);
        io.DeltaTime = 1.0f / 60.0f;
        io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
        io.ConfigMacOSXBehaviors = modifier.mac;
        unsigned char* pixels; int width, height;
        io.Fonts->GetTexDataAsRGBA32(&pixels, &width, &height);
        Host host;
        duskdaf::DuskPanel panel;
        float value = 0.3f;
        const auto frame = [&] {
            ImGui::NewFrame();
            ImGui::SetNextWindowPos(ImVec2(0, 0));
            ImGui::SetNextWindowSize(ImVec2(400, 300));
            ImGui::Begin("keys", nullptr, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize
                | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings);
            panel.begin(1.0f, ImVec2(0, 0), ImGui::GetFont(), &host);
            panel.knob("knob", 0, 0, 1, 100, 100, 30, value, 0.5f);
            ImGui::End();
            ImGui::Render();
        };
        io.AddMousePosEvent(100, 100); frame(); frame();
        if (modifier.key != ImGuiKey_None) io.AddKeyEvent(modifier.key, true);
        frame();
        io.AddMouseButtonEvent(0, true); frame();
        const float pressed = value;
        io.AddMousePosEvent(100, 80); frame(); frame();
        io.AddMouseButtonEvent(0, false); frame(); frame();
        if (modifier.key != ImGuiKey_None) io.AddKeyEvent(modifier.key, false);
        frame();
        std::printf("press with %s: 0.30 to %.2f, %.2f after moving, begins=%d ends=%d edits=%d\n", modifier.name,
                    static_cast<double>(pressed), static_cast<double>(value), host.begins, host.ends, host.edits);
        if (modifier.resets)
            check(pressed == 0.5f && value == 0.5f && host.begins == 1 && host.ends == 1 && host.edits == 1,
                  "a press with the reset modifier returns the knob to its default and drags nothing");
        else if (modifier.key != ImGuiKey_None)
            check(value == 0.3f && host.begins == 0 && host.ends == 0 && host.edits == 0,
                  "a click with Ctrl on macOS edits nothing");
        else
        {
            check(std::abs(value - 0.4f) < 1.0e-6f && host.begins == 1 && host.ends == 1,
                  "a press without a modifier drags");
            const int edits = host.edits;
            io.AddMousePosEvent(-FLT_MAX, -FLT_MAX); frame();
            for (const ImGuiKey key : {ImGuiKey_DownArrow, ImGuiKey_Space, ImGuiKey_LeftArrow, ImGuiKey_Enter})
            {
                io.AddKeyEvent(key, true); frame(); frame(); frame();
                io.AddKeyEvent(key, false); frame();
            }
            check(std::abs(value - 0.4f) < 1.0e-6f && host.edits == edits && host.begins == 1 && host.ends == 1,
                  "an arrow key and then Space or Enter leave the knob alone");
            io.AddMousePosEvent(100, 100); frame(); frame();
            io.AddMouseButtonEvent(0, true); frame();
            io.AddMousePosEvent(100, 80); frame();
            io.AddMouseButtonEvent(0, false); frame();
            check(std::abs(value - 0.5f) < 1.0e-6f && host.begins == 2 && host.ends == 2,
                  "the knob takes a press after the keys");
        }
        ImGui::DestroyContext();
    }

    // The wheel on a stepped knob: whole steps as before, fractions of a step added up. The rest ends with the gesture (a
    // second's pause, another knob), survives a finger that trembles, and does not take a step back that came early.
    {
        ImGui::CreateContext();
        auto& io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.DisplaySize = ImVec2(400, 300);
        io.DeltaTime = 1.0f / 60.0f;
        unsigned char* pixels; int width, height;
        io.Fonts->GetTexDataAsRGBA32(&pixels, &width, &height);
        Host host;
        duskdaf::DuskPanel panel;
        float left = 0.0f, right = 0.0f, smooth = 0.5f;
        const auto frame = [&] {
            ImGui::NewFrame();
            ImGui::SetNextWindowPos(ImVec2(0, 0));
            ImGui::SetNextWindowSize(ImVec2(400, 300));
            ImGui::Begin("wheel", nullptr, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize
                | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoScrollWithMouse);
            panel.begin(1.0f, ImVec2(0, 0), ImGui::GetFont(), &host);
            panel.knob("left", 0, 0, 10, 100, 100, 30, left, 0, true);
            panel.knob("right", 1, 0, 10, 250, 100, 30, right, 0, true);
            panel.knob("smooth", 2, 0, 1, 350, 100, 30, smooth, 0);
            ImGui::End();
            ImGui::Render();
        };
        const auto wheel = [&](float x, float amount, int events) {
            io.AddMousePosEvent(x, 100); frame();
            for (int i = 0; i < events; ++i) { io.AddMouseWheelEvent(0, amount); frame(); }
        };
        frame();
        wheel(100, 1.0f, 3);
        check(left == 3.0f && host.edits == 3, "three whole wheel steps move a stepped knob three steps");
        wheel(100, 0.05f, 60);
        check(left == 6.0f && host.edits == 6, "sixty twentieths of a step move it three more");
        const auto pause = [&] { for (int i = 0; i < 90; ++i) frame(); };
        pause();
        wheel(100, 0.05f, 9);
        check(left == 6.0f, "under half a step moves nothing");
        wheel(100, -0.02f, 1); wheel(100, 0.05f, 2);
        check(left == 7.0f, "a finger that trembles does not start the scroll again");
        wheel(100, -0.1f, 1);
        check(left == 7.0f, "a step that came after half of it is not taken back at the turn");
        pause();
        wheel(100, 1.3f, 1); wheel(100, -1.0f, 1);
        check(left == 7.0f && host.edits == 9, "a whole notch back moves the knob, whatever is left of the last one");
        wheel(100, 1.0f, 1); wheel(100, -1.7f, 1);
        const float before = left;
        wheel(100, 0.1f, 1);
        check(before == 6.0f && left == 6.0f, "an event never moves the knob against its direction");
        pause();
        wheel(100, 1.0f, 1); wheel(100, -0.6f, 1); wheel(100, -1.0f, 1);
        check(left == 6.0f, "a whole notch after a turn that was held back is one step");
        wheel(100, 0.6f, 1); wheel(100, -1.0f, 1);
        check(left == 5.0f, "a whole notch the same way as before is one step too");
        wheel(100, 1.0f, 1);
        pause();
        wheel(100, 0.2f, 10); wheel(100, -0.2f, 5);
        check(left == 7.0f, "a notch sent in five parts counts as one, both ways");
        pause();
        wheel(100, 0.4f, 1); wheel(350, 1.0f, 1); wheel(100, 0.2f, 1);
        check(left == 7.0f && smooth > 0.5f, "a knob without steps ends the gesture as well");
        pause();
        wheel(100, 0.05f, 9); wheel(250, 0.05f, 9);
        check(left == 7.0f && right == 0.0f, "one knob's left-over does not count on another");
        pause();
        wheel(250, 0.05f, 9);
        check(right == 0.0f, "a left-over ends when the wheel pauses");
        wheel(250, 0.05f, 2);
        check(right == 1.0f && host.begins == host.ends && host.begins == host.edits,
              "half a step rounds to one, with one host gesture for each step");
        ImGui::DestroyContext();
    }

    // A value just under zero is not printed with a sign.
    struct Printed { const char* text; bool plus; const char* wanted; };
    const Printed prints[] = {{"-0.0", false, "0.0"}, {"-0.00 dB", false, "0.00 dB"}, {"-0", false, "0"},
                              {"-0,0", false, "0,0"}, {"-0.0", true, "+0.0"}, {"-0.1", false, "-0.1"},
                              {"-0.01 dB", true, "-0.01 dB"}, {"-10.0", false, "-10.0"}, {"0.0", false, "0.0"},
                              {"-inf", false, "-inf"}, {"-", false, "-"}, {"", false, ""}};
    for (const auto& [text, plus, wanted] : prints)
    {
        char printed[16];
        std::snprintf(printed, sizeof(printed), "%s", text);
        duskdaf::dropNegativeZero(printed, plus);
        std::printf("\"%s\" -> \"%s\"\n", text, printed);
        check(std::strcmp(printed, wanted) == 0, "a printed zero carries no minus sign");
    }
    return failures ? 1 : 0;
}
