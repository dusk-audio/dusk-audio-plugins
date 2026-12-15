# Copyright (C) 2026 Dusk Audio — GNU GPL v3.0 or later (see repository LICENSE).
# Third-party components (DAF — ISC; Dear ImGui — MIT; and others) are attributed
# in plugins/shared-daf/THIRD_PARTY_LICENSES.md.
#
# Standalone CMake for the DAF-based TapeMachine 2 plugin.
#   cmake -B build -GNinja [-DDAF_PATH=/path/to/DAF]
#   cmake --build build

cmake_minimum_required(VERSION 3.15)
project(TapeMachine2DAF VERSION 1.0.14)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release)
endif()

include("${CMAKE_CURRENT_SOURCE_DIR}/../../shared-daf/cmake/DuskDafPlugin.cmake")

daf_add_plugin(tapemachine-2
    TARGETS clap vst3 lv2 jack au # au builds on macOS only, silently skipped elsewhere
    MONOLITHIC
    UI_TYPE opengl
    FILES_DSP
        TapeMachinePlugin.cpp
        ../core/TapeMachineDSP.cpp
        ../core/TapeMachineSwitcher.cpp
    FILES_UI
        TapeMachineUI.cpp
        ${DUSK_DAF_UI_SOURCES})

target_include_directories(tapemachine-2 PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}"
    "${CMAKE_CURRENT_SOURCE_DIR}/../core"
    ${DUSK_DAF_INCLUDE_DIRS})

# Single source of truth for the plugin version: the project() VERSION above is
# plumbed into getVersion() and the UI version display via these macros (see
# TapeMachineVersion.hpp). Bumped by the /release-plugin skill (slug
# tapemachine-2). PUBLIC because DAF compiles the UI in a separate
# tapemachine-2-ui target that links this one and must see the same values —
# PRIVATE would leave the UI on the header's stale fallback.
target_compile_definitions(tapemachine-2 PUBLIC
    TM2_VERSION_MAJOR=${PROJECT_VERSION_MAJOR}
    TM2_VERSION_MINOR=${PROJECT_VERSION_MINOR}
    TM2_VERSION_PATCH=${PROJECT_VERSION_PATCH})

dusk_daf_install_local(tapemachine-2 LV2_PROGRAMS)

# VU L/R are output parameters; guard them against reaching the host as
# parameter edits, in both VST3 (dusk-audio/plugins#233) and CLAP (#231). The
# harnesses dlopen() the built binaries, so they only run where they are built.
dusk_daf_add_output_param_tests(tapemachine-2)
dusk_daf_add_ui_drag_test(tapemachine-2 72 330)   # INPUT knob
dusk_daf_add_resize_test(tapemachine-2)
dusk_daf_add_clap_preset_test(tapemachine-2)

# A session saved before a parameter existed reopens with that parameter at its default, which
# plays as the build that saved it did (the calibration parameters added in 1.0.1 and 1.0.14); a
# 1.0.14 session and a factory preset loaded by the host keep the calibration
# (DAF_PLUGIN_DEFAULT_MISSING_PARAMETERS_ON_RESTORE, DafPluginInfo.h). Through the built CLAP and
# VST3 and, on macOS, the built AU, which the test dlopen()s.
if(NOT CMAKE_CROSSCOMPILING AND NOT WIN32)
    enable_testing()
    add_executable(TapeMachine2SessionRecallTest tests/TapeMachineSessionRecallTest.cpp)
    target_include_directories(TapeMachine2SessionRecallTest PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}"
        "${DAF_PATH}/daf/src")
    target_compile_features(TapeMachine2SessionRecallTest PRIVATE cxx_std_17)
    target_link_libraries(TapeMachine2SessionRecallTest PRIVATE ${CMAKE_DL_LIBS})
    add_dependencies(TapeMachine2SessionRecallTest tapemachine-2-clap tapemachine-2-vst3)
    add_test(NAME TapeMachine2SessionRecallClap
             COMMAND TapeMachine2SessionRecallTest clap "$<TARGET_FILE:tapemachine-2-clap>")
    set_tests_properties(TapeMachine2SessionRecallClap PROPERTIES TIMEOUT 300)
    add_test(NAME TapeMachine2SessionRecallVst3
             COMMAND TapeMachine2SessionRecallTest vst3 "$<TARGET_FILE:tapemachine-2-vst3>")
    set_tests_properties(TapeMachine2SessionRecallVst3 PROPERTIES TIMEOUT 300)
    if(APPLE)
        target_link_libraries(TapeMachine2SessionRecallTest PRIVATE
            "-framework AudioToolbox" "-framework CoreFoundation")
        add_dependencies(TapeMachine2SessionRecallTest tapemachine-2-au)
        add_test(NAME TapeMachine2SessionRecallAu
                 COMMAND TapeMachine2SessionRecallTest au "$<TARGET_FILE:tapemachine-2-au>")
        set_tests_properties(TapeMachine2SessionRecallAu PROPERTIES TIMEOUT 300)
    endif()
endif()

option(DUSK_TAPEMACHINE_ASAN "Build the TapeMachine 2 oversized-block regression with AddressSanitizer" OFF)

if(NOT CMAKE_CROSSCOMPILING)
    # LocalAAStage (the anti-aliasing stage around the soft limiter and the shaper)
    # skips the FIR sum on its zero-stuffed phases. The test holds that shortcut to
    # the bits of the full sum, zero sign included. TapeMachine 2 is the only user
    # of the stage, so the test is registered here.
    enable_testing()
    add_executable(TapeMachine2OversamplerTest
        ../../shared-daf/dsp/tests/DuskOversamplerTest.cpp)
    target_include_directories(TapeMachine2OversamplerTest PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/../../shared-daf/dsp")
    target_compile_features(TapeMachine2OversamplerTest PRIVATE cxx_std_17)
    add_test(NAME TapeMachine2Oversampler COMMAND TapeMachine2OversamplerTest)

    # OversizeBlock must still instrument its own DSP under ASan. The
    # switcher also has separate includes.
    add_library(TapeMachine2TestDSP OBJECT ../core/TapeMachineDSP.cpp)
    target_include_directories(TapeMachine2TestDSP PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/../core"
        "${CMAKE_CURRENT_SOURCE_DIR}/../../shared-daf/dsp")
    target_compile_features(TapeMachine2TestDSP PRIVATE cxx_std_17)

    # Gain Link is the exact inverse of Input Gain (a linked instance gives the bits of an
    # unlinked one with Output = -Input), and a preset-sized change starts from a clean
    # state: no burst, no hole, no click. Links the core directly, no plugin or host.
    add_executable(TapeMachine2CleanChangeTest
        ../core/tests/CleanChangeTest.cpp
        $<TARGET_OBJECTS:TapeMachine2TestDSP>)
    target_include_directories(TapeMachine2CleanChangeTest PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/../core"
        "${CMAKE_CURRENT_SOURCE_DIR}/../../shared-daf/dsp")
    target_compile_features(TapeMachine2CleanChangeTest PRIVATE cxx_std_17)
    add_test(NAME TapeMachine2CleanChange COMMAND TapeMachine2CleanChangeTest)

    # copySettingsFrom() carries every setting: an instance set up through a copy of another
    # one's settings renders the same bits, setter by setter. Links the core directly.
    add_executable(TapeMachine2SettingsCopyTest
        ../core/tests/SettingsCopyTest.cpp
        $<TARGET_OBJECTS:TapeMachine2TestDSP>)
    target_include_directories(TapeMachine2SettingsCopyTest PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/../core"
        "${CMAKE_CURRENT_SOURCE_DIR}/../../shared-daf/dsp")
    target_compile_features(TapeMachine2SettingsCopyTest PRIVATE cxx_std_17)
    add_test(NAME TapeMachine2SettingsCopy COMMAND TapeMachine2SettingsCopyTest)

    # restart() leaves the state prepare() leaves (the render after it is that of an instance
    # prepared afresh, bit for bit) and does not allocate. Links the core directly.
    add_executable(TapeMachine2RestartTest
        ../core/tests/RestartTest.cpp
        $<TARGET_OBJECTS:TapeMachine2TestDSP>)
    target_include_directories(TapeMachine2RestartTest PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/../core"
        "${CMAKE_CURRENT_SOURCE_DIR}/../../shared-daf/dsp")
    target_compile_features(TapeMachine2RestartTest PRIVATE cxx_std_17)
    add_test(NAME TapeMachine2Restart COMMAND TapeMachine2RestartTest)

    # A direct core call with a block larger than the prepared one used to write past the
    # scratch buffers (#430). The core splits it into prepared-size pieces; the test holds that
    # to the same samples rendered in pieces, after a clean start, reset() and restart().
    # -DDUSK_TAPEMACHINE_ASAN=ON builds this target with AddressSanitizer, so the old write is
    # a hard failure rather than a quiet corruption.
    add_executable(TapeMachine2OversizeBlockTest
        ../core/tests/OversizeBlockTest.cpp
        ../core/TapeMachineDSP.cpp)
    target_include_directories(TapeMachine2OversizeBlockTest PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/../core"
        "${CMAKE_CURRENT_SOURCE_DIR}/../../shared-daf/dsp")
    target_compile_features(TapeMachine2OversizeBlockTest PRIVATE cxx_std_17)
    add_test(NAME TapeMachine2OversizeBlock COMMAND TapeMachine2OversizeBlockTest)
    if(DUSK_TAPEMACHINE_ASAN)
        if(MSVC)
            message(FATAL_ERROR "DUSK_TAPEMACHINE_ASAN is not supported with MSVC")
        endif()
        target_compile_options(TapeMachine2OversizeBlockTest PRIVATE -fsanitize=address -fno-omit-frame-pointer)
        target_link_options(TapeMachine2OversizeBlockTest PRIVATE -fsanitize=address)
    endif()

    # The switcher: one path while nothing is switched (bit for bit), and at a switch of the
    # deck the old path and a new one mixed along a raised cosine, then the new one alone.
    add_executable(TapeMachine2SwitcherTest
        ../core/tests/SwitcherTest.cpp
        ../core/TapeMachineDSP.cpp
        ../core/TapeMachineSwitcher.cpp)
    target_include_directories(TapeMachine2SwitcherTest PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}"
        "${CMAKE_CURRENT_SOURCE_DIR}/../core"
        "${CMAKE_CURRENT_SOURCE_DIR}/../../shared-daf/dsp")
    target_compile_features(TapeMachine2SwitcherTest PRIVATE cxx_std_17)
    dusk_daf_test_groups(TapeMachine2Switcher TapeMachine2SwitcherTest 5)
    dusk_daf_parallel_tests(TapeMachine2Oversampler TapeMachine2CleanChange
        TapeMachine2SettingsCopy TapeMachine2Restart)
endif()
