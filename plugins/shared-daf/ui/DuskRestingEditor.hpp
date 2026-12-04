// Copyright (C) 2026 Dusk Audio — GNU GPL v3.0 or later (see repository LICENSE).
// Third-party components in the built plugins (DAF — ISC; Dear ImGui — MIT; and
// others) are attributed in plugins/shared-daf/THIRD_PARTY_LICENSES.md.
//
// DuskRestingEditor.hpp — an ImGui editor that draws only when what it shows moves.
//
// DAF's ImGui widget asks for a frame on every idle tick, sixty a second, whether
// or not anything changed. An editor built on RestingEditor<UI> asks for one when
//
//   * input arrived, and for kInputHold after it, so a hover highlight, a tooltip's
//     delay and a click's release are drawn;
//   * Dear ImGui is in the middle of something: an item held, a list open, a field
//     being typed in, a button or key down, a drag;
//   * the picture changed within kLinger: a needle's ballistics, a peak hold, a
//     blink, any animation the frame itself advances;
//   * the editor's outsideStamp() moved: what it reads from outside its own frames,
//     the parameter values the host sends and the meters it reads from the plugin;
//   * kRestFloor passed, so a change outsideStamp() misses is late rather than lost.
//
// Include it after DafUI.hpp. Against the window-free test hosts, which stand in for
// DafUI.hpp without defining DAF_UI_HPP_INCLUDED, it adds outsideStamp() and nothing
// else, so the editors under test draw exactly as before.

#pragma once

#include <chrono>
#include <cstdint>
#include <cstring>
#include <string>
#include <type_traits>

namespace duskdaf
{
// Folds plain values into a stamp.
struct StampHash
{
    std::uint64_t value = 1469598103934665603ull;

    template <typename T>
    StampHash& add(const T& item) noexcept
    {
        static_assert(std::is_trivially_copyable<T>::value, "hash the bytes of plain values only");
        return bytes(&item, sizeof(T));
    }

    StampHash& add(const std::string& text) noexcept
    {
        add(text.size());
        return bytes(text.data(), text.size());
    }

    // Eight bytes at a time: a frame's vertices run to hundreds of kilobytes.
    StampHash& bytes(const void* data, std::size_t size) noexcept
    {
        const auto* at = static_cast<const unsigned char*>(data);
        for (; size >= 8; at += 8, size -= 8)
        {
            std::uint64_t word;
            std::memcpy(&word, at, 8);
            value = (value ^ word) * 1099511628211ull;
        }
        for (; size > 0; ++at, --size)
            value = (value ^ *at) * 1099511628211ull;
        return *this;
    }
};

#ifdef DAF_UI_HPP_INCLUDED
template <class Base>
class RestingEditor : public Base
{
public:
    using Base::Base;

protected:
    // What the editor draws from outside its own frames, read between them.
    virtual std::uint64_t outsideStamp() = 0;

    void idleCallback() override
    {
        if (frameWanted())
            Base::idleCallback();
    }

    void onDisplay() override
    {
        drawnStamp = outsideStamp();
        Base::onDisplay();
        // DAF makes the widget's context current for the frame and leaves it so.
        context = ImGui::GetCurrentContext();
        const auto now = Clock::now();
        const std::uint64_t picture = pictureOf(ImGui::GetDrawData());
        if (picture != lastPicture)
        {
            lastPicture = picture;
            pictureChangedAt = now;
        }
        drawnAt = now;
        if (framesOwed > 0)
            --framesOwed;
    }

    bool onKeyboard(const typename Base::KeyboardEvent& event) override
    {
        noteInput();
        return Base::onKeyboard(event);
    }

    bool onCharacterInput(const typename Base::CharacterInputEvent& event) override
    {
        noteInput();
        return Base::onCharacterInput(event);
    }

    bool onMouse(const typename Base::MouseEvent& event) override
    {
        noteInput();
        return Base::onMouse(event);
    }

    bool onMotion(const typename Base::MotionEvent& event) override
    {
        noteInput();
        return Base::onMotion(event);
    }

    bool onScroll(const typename Base::ScrollEvent& event) override
    {
        noteInput();
        return Base::onScroll(event);
    }

    void onResize(const typename Base::ResizeEvent& event) override
    {
        noteInput();
        Base::onResize(event);
    }

    void onFocusChanged(const typename Base::FocusEvent& event) override
    {
        noteInput();
        Base::onFocusChanged(event);
    }

private:
    using Clock = std::chrono::steady_clock;
    static constexpr auto kInputHold = std::chrono::milliseconds(750);
    static constexpr int kFramesAfterInput = 3;
    static constexpr auto kLinger = std::chrono::milliseconds(1000);
    static constexpr auto kRestFloor = std::chrono::milliseconds(250);

    void noteInput() noexcept
    {
        inputAt = Clock::now();
        framesOwed = kFramesAfterInput;
    }

    bool frameWanted()
    {
        const auto now = Clock::now();
        if (context == nullptr || framesOwed > 0 || now - inputAt < kInputHold || now - pictureChangedAt < kLinger)
            return true;
        if (imguiBusy() || outsideStamp() != drawnStamp)
            return true;
        return now - drawnAt >= kRestFloor;
    }

    // Asked between frames, so Dear ImGui's state is what the last frame left.
    bool imguiBusy() const
    {
        ImGuiContext* const previous = ImGui::GetCurrentContext();
        ImGui::SetCurrentContext(context);
        const ImGuiIO& io = ImGui::GetIO();
        bool busy = ImGui::IsAnyItemActive() || io.WantTextInput || ImGui::IsAnyMouseDown()
                 || ImGui::GetDragDropPayload() != nullptr
                 || ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel);
        // Not the modifier entries: a pointer leaving the window takes their release with it.
        for (int key = ImGuiKey_NamedKey_BEGIN; ! busy && key < ImGuiKey_ReservedForModCtrl; ++key)
            busy = ImGui::IsKeyDown(static_cast<ImGuiKey>(key));
        ImGui::SetCurrentContext(previous);
        return busy;
    }

    static std::uint64_t pictureOf(const ImDrawData* data) noexcept
    {
        StampHash hash;
        if (data == nullptr || ! data->Valid)
            return hash.value;
        hash.add(data->DisplaySize).add(data->FramebufferScale);
        for (const ImDrawList* list : data->CmdLists)
        {
            hash.bytes(list->VtxBuffer.Data, static_cast<std::size_t>(list->VtxBuffer.Size) * sizeof(ImDrawVert));
            hash.bytes(list->IdxBuffer.Data, static_cast<std::size_t>(list->IdxBuffer.Size) * sizeof(ImDrawIdx));
            for (const ImDrawCmd& command : list->CmdBuffer)
                hash.add(command.ClipRect).add(command.GetTexID()).add(command.ElemCount).add(command.IdxOffset)
                    .add(command.VtxOffset);
        }
        return hash.value;
    }

    ImGuiContext* context = nullptr;
    Clock::time_point inputAt {}, pictureChangedAt {}, drawnAt {};
    std::uint64_t drawnStamp = 0, lastPicture = 0;
    int framesOwed = 0;
};
#else
template <class Base>
class RestingEditor : public Base
{
public:
    using Base::Base;

protected:
    virtual std::uint64_t outsideStamp() = 0;
};
#endif
} // namespace duskdaf
