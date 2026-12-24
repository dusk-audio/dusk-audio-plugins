// DAF identity and format contract for Multi-Comp 2.
#pragma once

#define DAF_PLUGIN_BRAND        "Dusk Audio"
#define DAF_PLUGIN_NAME         "Multi-Comp 2"
#define DAF_PLUGIN_URI         "https://dusk-audio.github.io/plugins/multi-comp-2"
#define DAF_PLUGIN_CLAP_ID      "com.duskaudio.multicomp2"
#define DAF_PLUGIN_BRAND_ID     Dusk
#define DAF_PLUGIN_UNIQUE_ID    DsMc

// Main stereo input/output plus a second stereo input group marked as the
// optional sidechain. DAF maps this to LV2/VST3/CLAP sidechain buses where the
// format supports them; JACK exposes all four inputs as named ports.
#define DAF_PLUGIN_NUM_INPUTS   4
#define DAF_PLUGIN_NUM_OUTPUTS  2
// The three total-port layouts are stereo with external sidechain, plain
// stereo, and mono. DAF's AU wrapper projects these onto the main input bus for
// host channel-capability matching and exposes ports 2-3 on a separate input
// element. The processing width is the output count; run() picks the sidechain
// path when ioChanged() reports the sidechain pair on top of the main inputs.
#define DAF_PLUGIN_EXTRA_IO     { 2, 2 }, { 1, 1 },
// The sidechain element may run mono and join any main layout: Logic sets
// every input element of a mono track to one channel and abandons a unit that
// refuses one (no editor, no audio), then connects both elements; ioChanged()
// reports the main inputs plus the sidechain's width (2, 1 on a Logic mono
// track; 3, 1 when a stereo key drives a mono main). The sidechain stays on
// ports 2-3, a mono one on port 2.
#define DAF_PLUGIN_SIDECHAIN_ON_EXTRA_IO 1
#define DAF_PLUGIN_HAS_UI       1
#define DAF_PLUGIN_IS_RT_SAFE   1
#define DAF_PLUGIN_WANT_DIRECT_ACCESS 1
#define DAF_PLUGIN_WANT_LATENCY 1
#define DAF_PLUGIN_WANT_RESET 1
// Start each offline bounce with fresh envelopes and delay lines, even if the host keeps the instance active.
#define DAF_PLUGIN_VST3_RESET_ON_OFFLINE_START 1
#define DAF_PLUGIN_WANT_PROGRAMS 1
#define DAF_PLUGIN_WANT_STATE 1
#define DAF_PLUGIN_WANT_FULL_STATE 1
// The size LV2's event ports ask the host for: the state goes out in one message of more than 2 KB.
#define DAF_PLUGIN_MINIMUM_BUFFER_SIZE 8192
#define DAF_UI_USE_CUSTOM           1
#define DAF_UI_CUSTOM_INCLUDE_PATH  "DearImGui.hpp"
#define DAF_UI_CUSTOM_WIDGET_TYPE   DGL_NAMESPACE::ImGuiTopLevelWidget
#define DAF_UI_DEFAULT_WIDTH        1120
// A host that embeds the editor (MULTICOMP2_EMBEDDED_UI, see MultiCompUI.cpp) gets the canvas without its 44 px header.
#if defined(MULTICOMP2_EMBEDDED_UI) && MULTICOMP2_EMBEDDED_UI
#define DAF_UI_DEFAULT_HEIGHT       336
#else
#define DAF_UI_DEFAULT_HEIGHT       380
#endif
#define DAF_UI_USER_RESIZABLE       1
#define DAF_PLUGIN_CLAP_FEATURES "audio-effect", "compressor", "stereo"
#define DAF_PLUGIN_LV2_CATEGORY "lv2:CompressorPlugin"
#define DAF_PLUGIN_VST3_CATEGORIES "Fx|Dynamics|Compressor"
