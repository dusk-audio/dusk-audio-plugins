# Copyright (C) 2026 Dusk Audio - GNU GPL v3.0 or later (see repository LICENSE).
# Third-party components (DAF - ISC; Dear ImGui - MIT; and others) are attributed
# in plugins/shared-daf/THIRD_PARTY_LICENSES.md.
#
# Standalone CMake for the DAF-based De-Esser plugin.
# Configure this directory directly:
#   cmake -B build -GNinja [-DDAF_PATH=/path/to/DAF]
#   cmake --build build
#   ctest --test-dir build --output-on-failure

cmake_minimum_required(VERSION 3.15)
project(DeEsserDAF VERSION 1.0.0)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
# The download is a plugin archive, without a VC++ runtime installer. Keep the
# runtime inside the plugin so a clean Windows installation can load it.
if(MSVC)
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
endif()
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release)
endif()

include("${CMAKE_CURRENT_SOURCE_DIR}/../../shared-daf/cmake/DuskDafPlugin.cmake")

# The editor bundles Barlow Condensed so its metrics are identical on every OS.
# The faces live once in plugins/shared-daf/fonts; dusk_daf_embed_font turns them
# into C arrays under the build tree, so nothing hex-encoded is committed.
set(DEESSER_GENERATED_DIR "${CMAKE_CURRENT_BINARY_DIR}/generated")
dusk_daf_embed_font(kDeFontSemiBold
    "${CMAKE_CURRENT_SOURCE_DIR}/../../shared-daf/fonts/BarlowCondensed/BarlowCondensed-SemiBold.ttf"
    "${DEESSER_GENERATED_DIR}/DeEsserFontSemiBold.inc")
dusk_daf_embed_font(kDeFontRegular
    "${CMAKE_CURRENT_SOURCE_DIR}/../../shared-daf/fonts/BarlowCondensed/BarlowCondensed-Regular.ttf"
    "${DEESSER_GENERATED_DIR}/DeEsserFontRegular.inc")

daf_add_plugin(de-esser
    TARGETS clap vst3 lv2 jack au # au builds on macOS only, silently skipped elsewhere
    # MONOLITHIC: DAF_PLUGIN_WANT_DIRECT_ACCESS makes DAF's LV2 TTL export
    # declare the UI inside the dsp binary; the LV2 build must match or hosts
    # fail to load. Single-object LV2 also gives the display direct access to
    # the engine (meters, gate, analyser tap).
    MONOLITHIC
    UI_TYPE opengl
    FILES_DSP
        DeEsserPlugin.cpp
        ../core/DeEsserDSP.cpp
    FILES_UI
        DeEsserUI.cpp
        ${DUSK_DAF_UI_SOURCES})

target_include_directories(de-esser PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}"
    "${DEESSER_GENERATED_DIR}"
    "${CMAKE_CURRENT_SOURCE_DIR}/../core"
    ${DUSK_DAF_INCLUDE_DIRS})   # shared-daf dsp/ui + DAF widgets

# Single source of truth for the plugin version: the project() VERSION above is
# plumbed into getVersion() and the UI nameplate via these macros (see
# DeEsserVersion.hpp). Bumped by the /release-plugin skill. PUBLIC because DAF
# compiles the UI in a separate de-esser-ui target that links this one and must
# see the same values.
target_compile_definitions(de-esser PUBLIC
    DE_VERSION_MAJOR=${PROJECT_VERSION_MAJOR}
    DE_VERSION_MINOR=${PROJECT_VERSION_MINOR}
    DE_VERSION_PATCH=${PROJECT_VERSION_PATCH})

# Copies the built CLAP/VST3/LV2/AU into the user plugin dirs after each build
# when configured with -DDUSK_DAF_INSTALL_LOCAL=ON.
dusk_daf_install_local(de-esser LV2_PROGRAMS)

if(NOT CMAKE_CROSSCOMPILING)
    # enable_testing() + add_test() are what make this reachable from ctest.
    enable_testing()
    add_executable(DeEsserCoreTest
        ../core/tests/DeEsserDSPTest.cpp
        ../core/DeEsserDSP.cpp)
    target_include_directories(DeEsserCoreTest PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/../core"
        "${CMAKE_CURRENT_SOURCE_DIR}/../../shared-daf/dsp")
    target_compile_features(DeEsserCoreTest PRIVATE cxx_std_17)
    add_test(NAME DeEsserCore COMMAND DeEsserCoreTest)

    # User preset files: a truncated or partly corrupt file must be rejected
    # whole rather than loaded with defaults filled in.
    add_executable(DeEsserPresetTest tests/DeEsserPresetTest.cpp)
    target_include_directories(DeEsserPresetTest PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}"
        "${CMAKE_CURRENT_SOURCE_DIR}/../core"
        "${CMAKE_CURRENT_SOURCE_DIR}/../../shared-daf/dsp")
    target_compile_features(DeEsserPresetTest PRIVATE cxx_std_17)
    add_test(NAME DeEsserPreset COMMAND DeEsserPresetTest)
endif()

# The four meters are output parameters; guard them against reaching the host
# as parameter edits, in both VST3 (dusk-audio/plugins#233) and CLAP (#231).
# Noise through the plugin at default settings moves the level meters.
dusk_daf_add_output_param_tests(de-esser)
dusk_daf_add_ui_drag_test(de-esser 187 482)   # THRESHOLD knob
dusk_daf_add_resize_test(de-esser)
dusk_daf_add_clap_preset_test(de-esser)
