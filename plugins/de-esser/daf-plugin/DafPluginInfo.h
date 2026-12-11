// Copyright (C) 2026 Dusk Audio - GNU GPL v3.0 or later (see repository LICENSE).
// Third-party components in the built plugins (DAF - ISC; Dear ImGui - MIT; and
// others) are attributed in plugins/shared-daf/THIRD_PARTY_LICENSES.md.
//
// DafPluginInfo.h - DAF compile-time plugin configuration for De-Esser.

#pragma once

#define DAF_PLUGIN_BRAND        "Dusk Audio"
#define DAF_PLUGIN_NAME         "De-Esser"
#define DAF_PLUGIN_URI          "https://dusk-audio.github.io/plugins/de-esser"
#define DAF_PLUGIN_CLAP_ID      "com.duskaudio.de-esser"

#define DAF_PLUGIN_BRAND_ID     Dusk
#define DAF_PLUGIN_UNIQUE_ID    DsEs

#define DAF_PLUGIN_NUM_INPUTS   2
#define DAF_PLUGIN_NUM_OUTPUTS  2
// Most de-essing happens on a mono vocal track, so expose a true mono instance
// as well; AU hosts filter insert menus by channel layout. Trailing comma required.
#define DAF_PLUGIN_EXTRA_IO     { 1, 1 },
#define DAF_PLUGIN_HAS_UI       1
#define DAF_PLUGIN_IS_RT_SAFE   1
// The UI reads the meters and the analyser tap straight off the DSP when
// same-process (MONOLITHIC build); see DeEsserAccess.hpp.
#define DAF_PLUGIN_WANT_DIRECT_ACCESS 1
#define DAF_PLUGIN_WANT_TIMEPOS       0
// Below 80 kHz the engine runs at twice the host rate (23 samples of latency).
// The latency follows only the sample rate: bypass delays the input by the same
// amount, so it never changes while the plugin is active.
#define DAF_PLUGIN_WANT_LATENCY       1
// A CLAP or AU host reset clears the engine in place (DeEsserPlugin::reset()).
// Without it DAF answers a CLAP reset with a restart request, and REAPER, which
// resets at the start of every render, restarted the plugin seconds into it:
// a 6-30 ms glitch per bounce.
#define DAF_PLUGIN_WANT_RESET         1
#define DAF_PLUGIN_WANT_PROGRAMS      1
#define DAF_PLUGIN_WANT_STATE         0

// Dear ImGui UI via DAF-Widgets: UI base class becomes ImGuiTopLevelWidget.
#define DAF_UI_USE_CUSTOM           1
#define DAF_UI_CUSTOM_INCLUDE_PATH  "DearImGui.hpp"
#define DAF_UI_CUSTOM_WIDGET_TYPE   DGL_NAMESPACE::ImGuiTopLevelWidget
#define DAF_UI_DEFAULT_WIDTH        1040
#define DAF_UI_DEFAULT_HEIGHT       640
#define DAF_UI_USER_RESIZABLE       1

#define DAF_PLUGIN_CLAP_FEATURES   "audio-effect", "de-esser", "mono", "stereo"
#define DAF_PLUGIN_LV2_CATEGORY    "lv2:DynamicsPlugin"
#define DAF_PLUGIN_VST3_CATEGORIES "Fx|Dynamics|Stereo"
