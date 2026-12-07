#pragma once
#include "DuskAccessBridge.hpp"
#include <cstddef>
#include <cstdint>
DUSK_ACCESS_DECL(float, multiCompGetGainReduction);
DUSK_WEAK float multiCompGetBandGainReduction(void* pluginInstancePointer, int band) noexcept;
DUSK_ACCESS_DECL(float, multiCompGetInputLevel);
DUSK_ACCESS_DECL(float, multiCompGetOutputLevel);
DUSK_ACCESS_DECL(float, multiCompGetOutputVuLevel);
DUSK_ACCESS_DECL(float, multiCompGetExternalSidechainActive);
DUSK_ACCESS_DECL(float, multiCompGetGainReductionNeedle);
DUSK_ACCESS_DECL(float, multiCompGetVcaGainReductionNeedle);
DUSK_ACCESS_DECL(float, multiCompGetStudioVcaInputLevel);
DUSK_ACCESS_DECL(float, multiCompGetStudioVcaOutputLevel);
DUSK_WEAK float multiCompGetInputChannelLevel(void* pluginInstancePointer, int channel) noexcept;
DUSK_WEAK float multiCompGetOutputChannelLevel(void* pluginInstancePointer, int channel) noexcept;
DUSK_ACCESS_DECL(float, multiCompGetBusFadePosition);
DUSK_ACCESS_DECL(float, multiCompGetBusMeterReading);

// For a host that builds the plug-in and its editor into its own binary and holds the instance itself.
//
// The faces the editor's mode row offers: bit n of the mask allows mode n (duskaudio::MultiCompMode), and a mask with
// none of the eight set allows them all, the default. With one mode allowed the row draws no tabs. The editor alone
// reads it: the Mode parameter, the state and the DSP take every mode whatever the mask.
DUSK_WEAK void multiCompSetHostFaces(void* pluginInstancePointer, uint32_t modeMask) noexcept;
DUSK_ACCESS_DECL(uint32_t, multiCompGetHostFaces);
// The main layout, 1 or 2 channels (anything else is 2) and no sidechain: what ioChanged(channels, channels) does
// for a format wrapper. run() then reads inputs[0 .. channels - 1] and writes outputs[0 .. channels - 1] only.
// Call it only while the plug-in is deactivated.
DUSK_WEAK void multiCompSetHostChannels(void* pluginInstancePointer, int channels) noexcept;
// The same main layout with an external key of sidechainChannels (0, 1 or 2; anything else is held to that), as a
// format wrapper's ioChanged(channels + sidechainChannels, channels). The key keeps its ports, inputs[2] and, for a
// stereo key, inputs[3], whatever the main width. The detectors take it only while External Sidechain is on and the
// host passes non-null key pointers in that block: a null inputs[2] (or inputs[3] on a stereo key) keys the instance
// from its own input, so a host may declare the key once and feed it block by block. A mono key keys both channels
// of a stereo instance; a stereo key keys a mono instance by its mid. Call it only while the plug-in is deactivated.
DUSK_WEAK void multiCompSetHostLayout(void* pluginInstancePointer, int channels, int sidechainChannels) noexcept;
// The state deactivate() leaves, without deactivating: every delay, filter, envelope, meter and needle at rest, the
// parameters, the layout and the prepared buffers kept, so the next run() starts as the first one after activate().
// Real-time safe (no allocation, no lock, no I/O, time bounded by the prepared buffers): it may be called on the
// audio thread between two run() calls, never concurrently with run(). It does not move the reported latency.
DUSK_WEAK void multiCompResetHost(void* pluginInstancePointer) noexcept;
// A button a host adds to the editor's mode row, left of AUTO MAKEUP, for a host that builds the plug-in and its
// editor into its own binary. The plug-in's own formats never set one, and the editor draws none until a host does.
// The editor calls both functions on its own thread, the one that runs its idle and draw: state as it draws and as
// its idle checks whether to redraw, pressed when the button is pressed. It hands back `context` unchanged. Take the
// button away on that thread, or while no editor exists, and keep `context` valid until then.
struct MultiCompHostButton
{
    void* context = nullptr;
    // Writes the caption, NUL-terminated within captionSize bytes, and returns true while the button is lit (drawn
    // red). An empty caption hides the button.
    bool (*state)(void* context, char* caption, std::size_t captionSize) = nullptr;
    // The button was pressed at (x, y), in pixels of the editor's window, which is width x height pixels.
    void (*pressed)(void* context, float x, float y, float width, float height) = nullptr;
};
// Copies the button into the instance. A null button, or one without a state function, takes it away.
DUSK_WEAK void multiCompSetHostButton(void* pluginInstancePointer, const MultiCompHostButton* button) noexcept;
// The button the host set; an empty one (no state function) when there is none or no instance.
DUSK_WEAK MultiCompHostButton multiCompGetHostButton(void* pluginInstancePointer) noexcept;
