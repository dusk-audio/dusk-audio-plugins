cmake_minimum_required(VERSION 3.15)

# Include version extraction module
include(${CMAKE_SOURCE_DIR}/cmake/PluginVersion.cmake)

# Get version from git tag or CI environment (fallback to default version)
set(MULTIQ_DEFAULT_VERSION "0.10.11")
get_plugin_version("multi-q" MULTIQ_VERSION)
if(NOT MULTIQ_VERSION OR MULTIQ_VERSION STREQUAL "0.0.0")
    set(MULTIQ_VERSION ${MULTIQ_DEFAULT_VERSION})
endif()

project(MultiQ VERSION ${MULTIQ_VERSION})

# Set C++ standard
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# JUCE is already added by parent CMakeLists.txt

# Build format options
option(BUILD_VST3 "Build VST3 format" ON)
option(BUILD_LV2 "Build LV2 format" ON)
# AU is only supported on macOS
if(APPLE)
    option(BUILD_AU "Build AU format" ON)
else()
    option(BUILD_AU "Build AU format" OFF)
endif()

# Determine which formats to build
set(PLUGIN_FORMATS "")
if(BUILD_VST3)
    list(APPEND PLUGIN_FORMATS VST3)
endif()
if(BUILD_LV2)
    list(APPEND PLUGIN_FORMATS LV2)
endif()
if(BUILD_AU)
    list(APPEND PLUGIN_FORMATS AU)
endif()

# Create plugin target
juce_add_plugin(MultiQ
    COMPANY_NAME "Dusk Audio"
    # Note: BUNDLE_ID changed from com.LunaCoAudio.MultiQ due to trademark rebrand.
    # Existing macOS installs must re-scan plugins in their DAW.
    BUNDLE_ID "com.DuskAudio.MultiQ"
    IS_SYNTH FALSE
    NEEDS_MIDI_INPUT FALSE
    NEEDS_MIDI_OUTPUT FALSE
    IS_MIDI_EFFECT FALSE
    EDITOR_WANTS_KEYBOARD_FOCUS TRUE
    COPY_PLUGIN_AFTER_BUILD ${DUSK_COPY_AFTER_BUILD}
    PLUGIN_MANUFACTURER_CODE Dusk
    PLUGIN_CODE MulQ
    FORMATS ${PLUGIN_FORMATS}
    # Note: LV2URI changed from lunacoaudio.com due to trademark rebrand.
    # LV2 hosts referencing the old URI will need to re-scan.
    LV2URI "https://dusk-audio.github.io/plugins/multi-q"
    PRODUCT_NAME "Multi-Q"
    DESCRIPTION "Professional 8-band parametric EQ with FFT Analyzer"
    VST3_CAN_REPLACE_VST2 TRUE
    VST3_AUTO_MANIFEST FALSE
)

apply_clap_extension(MultiQ multi-q audio-effect equalizer mono stereo)
dusk_clap_use_custom_adapter(MultiQ MultiQClapWrapper)

if(TARGET MultiQ_CLAP AND NOT CMAKE_CROSSCOMPILING AND (APPLE OR CMAKE_SYSTEM_NAME STREQUAL "Linux"))
    add_executable(MultiQClapRestoreTest tests/test_clap_restore.cpp)
    target_link_libraries(MultiQClapRestoreTest PRIVATE clap-core ${CMAKE_DL_LIBS})
    add_dependencies(MultiQClapRestoreTest MultiQ_CLAP)
    add_test(NAME MultiQClapRestore COMMAND MultiQClapRestoreTest $<TARGET_FILE:MultiQ_CLAP>)
endif()

juce_generate_juce_header(MultiQ)

# Add source files
target_sources(MultiQ
    PRIVATE
        MultiQ.cpp
        MultiQEditor.cpp
        EQGraphicDisplay.cpp
        FFTAnalyzer.cpp
        BritishEQCurveDisplay.cpp
        TubeEQCurveDisplay.cpp
        BandDetailPanel.cpp
        BandStripComponent.cpp
        ../shared/LEDMeter.cpp
        ../4k-eq/FourKLookAndFeel.cpp
)
# Set include directories
target_include_directories(MultiQ
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${CMAKE_CURRENT_SOURCE_DIR}/../shared
        ${CMAKE_CURRENT_SOURCE_DIR}/../4k-eq
)

# Compiler definitions
target_compile_definitions(MultiQ
    PUBLIC
        JUCE_WEB_BROWSER=0
        JUCE_USE_CURL=0
        JUCE_VST3_CAN_REPLACE_VST2=1
        JUCE_FORCE_USE_LEGACY_PARAM_IDS=1
)

# Set version compile definitions (from git tag or CI)
set_plugin_version_defines(MultiQ ${MULTIQ_VERSION})

# Link libraries
target_link_libraries(MultiQ
    PRIVATE
        juce::juce_audio_utils
        juce::juce_dsp
    PUBLIC
        juce::juce_recommended_config_flags
        # Note: juce_recommended_lto_flags removed - causes Windows CI builds to hang
        # during vst3_helper moduleinfo.json generation (25+ min with no output)
        juce::juce_recommended_warning_flags
)

# Platform-specific compile options
if(MSVC)
    # MSVC optimization and warning flags
    target_compile_options(MultiQ PRIVATE /W4)
    if(CMAKE_BUILD_TYPE MATCHES "^(Release|RelWithDebInfo|MinSizeRel)$")
        target_compile_options(MultiQ PRIVATE /O2 /fp:fast)
    endif()
else()
    # GCC/Clang optimization and warning flags
    target_compile_options(MultiQ PRIVATE -Wall -Wextra -Wpedantic)
    if(CMAKE_BUILD_TYPE MATCHES "^(Release|RelWithDebInfo|MinSizeRel)$")
        target_compile_options(MultiQ PRIVATE -O3 -ffast-math -fno-finite-math-only)
    endif()
endif()

# Set binary output directory (required for CI validation to find built plugins)
set_target_properties(MultiQ PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)

# --- Match EQ Test (standalone, no plugin wrapper) ---
if(NOT CMAKE_CROSSCOMPILING AND NOT WIN32)
    add_executable(MultiQMatchTest
        tests/test_match_eq.cpp
    )

    target_include_directories(MultiQMatchTest PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${CMAKE_CURRENT_BINARY_DIR}/MultiQ_artefacts/JuceLibraryCode
    )

    target_compile_definitions(MultiQMatchTest PRIVATE
        JUCE_WEB_BROWSER=0
        JUCE_USE_CURL=0
        JUCE_DISPLAY_SPLASH_SCREEN=0
        JUCE_STANDALONE_APPLICATION=1
    )

    target_link_libraries(MultiQMatchTest
        PRIVATE
            juce::juce_core
            juce::juce_audio_basics
            juce::juce_audio_formats
            juce::juce_audio_processors
            juce::juce_audio_utils
            juce::juce_data_structures
            juce::juce_dsp
            juce::juce_events
            juce::juce_graphics
            juce::juce_gui_basics
            juce::juce_gui_extra
    )

    add_dependencies(MultiQMatchTest MultiQ_All)
endif()

# --- DSP Coefficient Test (standalone, no JUCE dependency) ---
if(NOT CMAKE_CROSSCOMPILING)
    add_executable(MultiQDSPTest
        tests/test_multiq_dsp.cpp
    )
    target_compile_features(MultiQDSPTest PRIVATE cxx_std_17)

    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        target_link_libraries(MultiQDSPTest PRIVATE m)
    endif()
endif()

# --- Mode & Integration Tests (standalone, no JUCE dependency) ---
if(NOT CMAKE_CROSSCOMPILING)
    add_executable(MultiQModesTest
        tests/test_multiq_modes.cpp
    )
    target_compile_features(MultiQModesTest PRIVATE cxx_std_17)

    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        target_link_libraries(MultiQModesTest PRIVATE m)
    endif()
endif()

# --- Integration Test (JUCE-linked, processes audio through plugin) ---
if(NOT CMAKE_CROSSCOMPILING)
    add_executable(MultiQIntegrationTest
        tests/test_multiq_integration.cpp
    )

    target_include_directories(MultiQIntegrationTest PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${CMAKE_CURRENT_BINARY_DIR}/MultiQ_artefacts/JuceLibraryCode
    )

    target_compile_definitions(MultiQIntegrationTest PRIVATE
        JUCE_WEB_BROWSER=0
        JUCE_USE_CURL=0
        JUCE_DISPLAY_SPLASH_SCREEN=0
        JUCE_STANDALONE_APPLICATION=1
        # On Windows START_JUCE_APPLICATION defines main only when _CONSOLE is set
        # (juce_add_console_app sets it); otherwise WinMain, which won't link here.
        $<$<PLATFORM_ID:Windows>:_CONSOLE=1>
    )

    target_compile_features(MultiQIntegrationTest PRIVATE cxx_std_17)

    target_link_libraries(MultiQIntegrationTest
        PRIVATE
            MultiQ
            juce::juce_core
            juce::juce_audio_basics
            juce::juce_audio_formats
            juce::juce_audio_processors
            juce::juce_audio_utils
            juce::juce_data_structures
            juce::juce_dsp
            juce::juce_events
            juce::juce_graphics
            juce::juce_gui_basics
            juce::juce_gui_extra
    )

    add_dependencies(MultiQIntegrationTest MultiQ_All)
endif()

# --- M/S Routing Test (JUCE-linked, verifies per-band mid/side routing) ---
if(NOT CMAKE_CROSSCOMPILING)
    add_executable(MultiQMSRoutingTest
        tests/test_ms_routing.cpp
    )

    target_include_directories(MultiQMSRoutingTest PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${CMAKE_CURRENT_BINARY_DIR}/MultiQ_artefacts/JuceLibraryCode
    )

    target_compile_definitions(MultiQMSRoutingTest PRIVATE
        JUCE_WEB_BROWSER=0
        JUCE_USE_CURL=0
        JUCE_DISPLAY_SPLASH_SCREEN=0
        JUCE_STANDALONE_APPLICATION=1
        # On Windows START_JUCE_APPLICATION defines main only when _CONSOLE is set
        # (juce_add_console_app sets it); otherwise WinMain, which won't link here.
        $<$<PLATFORM_ID:Windows>:_CONSOLE=1>
    )

    target_compile_features(MultiQMSRoutingTest PRIVATE cxx_std_17)

    target_link_libraries(MultiQMSRoutingTest
        PRIVATE
            MultiQ
            juce::juce_core
            juce::juce_audio_basics
            juce::juce_audio_formats
            juce::juce_audio_processors
            juce::juce_audio_utils
            juce::juce_data_structures
            juce::juce_dsp
            juce::juce_events
            juce::juce_graphics
            juce::juce_gui_basics
            juce::juce_gui_extra
    )

    add_dependencies(MultiQMSRoutingTest MultiQ_All)
endif()

# --- Transfer-to-Digital Test (JUCE-linked, verifies cross-mode EQ transfer) ---
if(NOT CMAKE_CROSSCOMPILING)
    add_executable(MultiQTransferTest
        tests/test_transfer_to_digital.cpp
    )

    target_include_directories(MultiQTransferTest PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${CMAKE_CURRENT_BINARY_DIR}/MultiQ_artefacts/JuceLibraryCode
    )

    target_compile_definitions(MultiQTransferTest PRIVATE
        JUCE_WEB_BROWSER=0
        JUCE_USE_CURL=0
        JUCE_DISPLAY_SPLASH_SCREEN=0
        JUCE_STANDALONE_APPLICATION=1
        # On Windows START_JUCE_APPLICATION defines main only when _CONSOLE is set
        # (juce_add_console_app sets it); otherwise WinMain, which won't link here.
        $<$<PLATFORM_ID:Windows>:_CONSOLE=1>
    )

    target_compile_features(MultiQTransferTest PRIVATE cxx_std_17)

    target_link_libraries(MultiQTransferTest
        PRIVATE
            MultiQ
            juce::juce_core
            juce::juce_audio_basics
            juce::juce_audio_formats
            juce::juce_audio_processors
            juce::juce_audio_utils
            juce::juce_data_structures
            juce::juce_dsp
            juce::juce_events
            juce::juce_graphics
            juce::juce_gui_basics
            juce::juce_gui_extra
    )

    add_dependencies(MultiQTransferTest MultiQ_All)
endif()

# --- Oversampling Test (JUCE-linked, verifies oversampling frequency response) ---
if(NOT CMAKE_CROSSCOMPILING AND NOT WIN32)
    add_executable(MultiQOversamplingTest
        tests/test_multiq_oversampling.cpp
    )

    target_include_directories(MultiQOversamplingTest PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${CMAKE_CURRENT_BINARY_DIR}/MultiQ_artefacts/JuceLibraryCode
    )

    target_compile_definitions(MultiQOversamplingTest PRIVATE
        JUCE_WEB_BROWSER=0
        JUCE_USE_CURL=0
        JUCE_DISPLAY_SPLASH_SCREEN=0
        JUCE_STANDALONE_APPLICATION=1
    )

    target_compile_features(MultiQOversamplingTest PRIVATE cxx_std_17)

    target_link_libraries(MultiQOversamplingTest
        PRIVATE
            MultiQ
            juce::juce_core
            juce::juce_audio_basics
            juce::juce_audio_formats
            juce::juce_audio_processors
            juce::juce_audio_utils
            juce::juce_data_structures
            juce::juce_dsp
            juce::juce_events
            juce::juce_graphics
            juce::juce_gui_basics
            juce::juce_gui_extra
    )

    add_dependencies(MultiQOversamplingTest MultiQ_All)
endif()

# --- Stress Test (JUCE-linked, rapid parameter changes and NaN/Inf safety) ---
if(NOT CMAKE_CROSSCOMPILING AND NOT WIN32)
    add_executable(MultiQStressTest
        tests/test_multiq_stress.cpp
    )

    target_include_directories(MultiQStressTest PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${CMAKE_CURRENT_BINARY_DIR}/MultiQ_artefacts/JuceLibraryCode
    )

    target_compile_definitions(MultiQStressTest PRIVATE
        JUCE_WEB_BROWSER=0
        JUCE_USE_CURL=0
        JUCE_DISPLAY_SPLASH_SCREEN=0
        JUCE_STANDALONE_APPLICATION=1
    )

    target_compile_features(MultiQStressTest PRIVATE cxx_std_17)

    target_link_libraries(MultiQStressTest
        PRIVATE
            MultiQ
            juce::juce_core
            juce::juce_audio_basics
            juce::juce_audio_formats
            juce::juce_audio_processors
            juce::juce_audio_utils
            juce::juce_data_structures
            juce::juce_dsp
            juce::juce_events
            juce::juce_graphics
            juce::juce_gui_basics
            juce::juce_gui_extra
    )

    add_dependencies(MultiQStressTest MultiQ_All)
endif()

# --- Benchmark (JUCE-linked, CPU performance measurement - informational only) ---
if(NOT CMAKE_CROSSCOMPILING AND NOT WIN32)
    add_executable(MultiQBenchmark
        tests/test_multiq_benchmark.cpp
    )

    target_include_directories(MultiQBenchmark PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${CMAKE_CURRENT_BINARY_DIR}/MultiQ_artefacts/JuceLibraryCode
    )

    target_compile_definitions(MultiQBenchmark PRIVATE
        JUCE_WEB_BROWSER=0
        JUCE_USE_CURL=0
        JUCE_DISPLAY_SPLASH_SCREEN=0
        JUCE_STANDALONE_APPLICATION=1
    )

    target_compile_features(MultiQBenchmark PRIVATE cxx_std_17)

    target_link_libraries(MultiQBenchmark
        PRIVATE
            MultiQ
            juce::juce_core
            juce::juce_audio_basics
            juce::juce_audio_formats
            juce::juce_audio_processors
            juce::juce_audio_utils
            juce::juce_data_structures
            juce::juce_dsp
            juce::juce_events
            juce::juce_graphics
            juce::juce_gui_basics
            juce::juce_gui_extra
    )

    add_dependencies(MultiQBenchmark MultiQ_All)

    add_executable(MultiQPresetAudioTest
        tests/test_preset_audio.cpp
    )

    target_include_directories(MultiQPresetAudioTest PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${CMAKE_CURRENT_BINARY_DIR}/MultiQ_artefacts/JuceLibraryCode
    )

    target_compile_definitions(MultiQPresetAudioTest PRIVATE
        JUCE_WEB_BROWSER=0
        JUCE_USE_CURL=0
        JUCE_DISPLAY_SPLASH_SCREEN=0
        JUCE_STANDALONE_APPLICATION=1
    )

    target_compile_features(MultiQPresetAudioTest PRIVATE cxx_std_17)

    target_link_libraries(MultiQPresetAudioTest
        PRIVATE
            MultiQ
            juce::juce_core
            juce::juce_audio_basics
            juce::juce_audio_formats
            juce::juce_audio_processors
            juce::juce_audio_utils
            juce::juce_data_structures
            juce::juce_dsp
            juce::juce_events
            juce::juce_graphics
            juce::juce_gui_basics
            juce::juce_gui_extra
    )

    add_dependencies(MultiQPresetAudioTest MultiQ_All)

    # --- Analog Accuracy & Production Test ---
    add_executable(MultiQAnalogAccuracyTest
        tests/test_multiq_analog_accuracy.cpp
    )

    target_include_directories(MultiQAnalogAccuracyTest PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${CMAKE_CURRENT_BINARY_DIR}/MultiQ_artefacts/JuceLibraryCode
    )

    target_compile_definitions(MultiQAnalogAccuracyTest PRIVATE
        JUCE_WEB_BROWSER=0
        JUCE_USE_CURL=0
        JUCE_DISPLAY_SPLASH_SCREEN=0
        JUCE_STANDALONE_APPLICATION=1
    )

    target_compile_features(MultiQAnalogAccuracyTest PRIVATE cxx_std_17)

    target_link_libraries(MultiQAnalogAccuracyTest
        PRIVATE
            MultiQ
            juce::juce_core
            juce::juce_audio_basics
            juce::juce_audio_formats
            juce::juce_audio_processors
            juce::juce_audio_utils
            juce::juce_data_structures
            juce::juce_dsp
            juce::juce_events
            juce::juce_graphics
            juce::juce_gui_basics
            juce::juce_gui_extra
    )

    add_dependencies(MultiQAnalogAccuracyTest MultiQ_All)
endif()

# Coefficient interpolation regression: compile the actual JUCE filter types.
if(NOT CMAKE_CROSSCOMPILING)
    add_executable(MultiQSmoothingJuceTest tests/test_multiq_smoothing.cpp)
    target_compile_definitions(MultiQSmoothingJuceTest PRIVATE
        MULTIQ_TEST_JUCE=1 $<TARGET_PROPERTY:MultiQ,COMPILE_DEFINITIONS>)
    target_include_directories(MultiQSmoothingJuceTest PRIVATE
        "${CMAKE_CURRENT_BINARY_DIR}/MultiQ_artefacts/JuceLibraryCode"
        $<TARGET_PROPERTY:MultiQ,INCLUDE_DIRECTORIES>)
    target_link_libraries(MultiQSmoothingJuceTest PRIVATE MultiQ)
    add_test(NAME MultiQSmoothingJuce COMMAND MultiQSmoothingJuceTest)
endif()

# Exercise the actual JUCE auto-gain path, including a return to neutral.
if(NOT CMAKE_CROSSCOMPILING)
    add_executable(MultiQAutoGainJuceTest tests/test_multiq_auto_gain.cpp)
    target_compile_definitions(MultiQAutoGainJuceTest PRIVATE
        MULTIQ_TEST_JUCE=1 $<TARGET_PROPERTY:MultiQ,COMPILE_DEFINITIONS>)
    target_include_directories(MultiQAutoGainJuceTest PRIVATE
        "${CMAKE_CURRENT_BINARY_DIR}/MultiQ_artefacts/JuceLibraryCode"
        $<TARGET_PROPERTY:MultiQ,INCLUDE_DIRECTORIES>)
    target_link_libraries(MultiQAutoGainJuceTest PRIVATE MultiQ)
    add_test(NAME MultiQAutoGainJuce COMMAND MultiQAutoGainJuceTest)
endif()

# Band dynamics on the actual JUCE processor: block size, stereo linking at any
# phase, routing, RMS detection and its window (also across an Oversampling
# change), the gain grid, bad input and re-activation, held to the same values
# as Multi-Q 2.
if(NOT CMAKE_CROSSCOMPILING)
    add_executable(MultiQDynamicsJuceTest tests/test_multiq_dynamics.cpp)
    target_compile_definitions(MultiQDynamicsJuceTest PRIVATE
        MULTIQ_TEST_JUCE=1 $<TARGET_PROPERTY:MultiQ,COMPILE_DEFINITIONS>)
    target_include_directories(MultiQDynamicsJuceTest PRIVATE
        "${CMAKE_CURRENT_BINARY_DIR}/MultiQ_artefacts/JuceLibraryCode"
        $<TARGET_PROPERTY:MultiQ,INCLUDE_DIRECTORIES>)
    target_link_libraries(MultiQDynamicsJuceTest PRIVATE MultiQ)
    add_test(NAME MultiQDynamicsJuce COMMAND MultiQDynamicsJuceTest)
endif()

# #165 / #359: type a value into Multi-Q's knobs and close the field every way a
# host can. Fails on a destroyed callback, a non-finite parameter, or a value
# written into the wrong band. No CI job runs it. Without a sanitizer it detects
# the pre-0.10.8 use-after-free only where the allocator makes the stale read
# visible (measured on macOS: a time-out); build with -fsanitize=address to prove
# it absent. See the test's header.
#
# Windows (MSVC 19.44, VS 2022 Build Tools, x64, Ninja, Release): built and
# passed with the macOS counts (1403 fields, 10057 checks, 0 failures). That
# run had CLAP off (no submodules); CI builds with CLAP on, so there the test
# also gets clap_juce_extensions and HAS_CLAP_JUCE_EXTENSIONS=1 through MultiQ,
# as on Linux and macOS. No pull-request job compiles it on Windows: the first
# Windows compile in CI is a full-fleet build.yml run ("all"). The test has a
# plain main (no START_JUCE_APPLICATION, so no dependence on _CONSOLE in
# juce_events). Its private home there is USERPROFILE: with it set, JUCE's
# AppData folder was %USERPROFILE%\AppData\Roaming (a .NET probe of the shell's
# folder lookup also ignored APPDATA alone). That holds only while AppData sits
# in its default place under the profile (folder redirection by policy would
# defeat it; not tried). The folder is created below; the run had it in place,
# and a run without it was not tried.
# Not proven on Windows: with the two #359 fixes taken out, only the wrong-band
# checks failed there (84 failures). The non-finite checks passed even without
# their fix, so a Windows run does not show that defect.
if(NOT CMAKE_CROSSCOMPILING)
    add_executable(MultiQValueEntryTest tests/test_multiq_value_entry.cpp)
    target_compile_definitions(MultiQValueEntryTest PRIVATE
        $<TARGET_PROPERTY:MultiQ,COMPILE_DEFINITIONS>)
    target_include_directories(MultiQValueEntryTest PRIVATE
        "${CMAKE_CURRENT_BINARY_DIR}/MultiQ_artefacts/JuceLibraryCode"
        $<TARGET_PROPERTY:MultiQ,INCLUDE_DIRECTORIES>)
    target_link_libraries(MultiQValueEntryTest PRIVATE MultiQ)
    add_test(NAME MultiQValueEntry COMMAND MultiQValueEntryTest)
    # Private home (CFFIXED_USER_HOME on macOS, HOME on Linux, USERPROFILE on
    # Windows) so the editor's saved window size and the crash-log folder stay
    # in the build tree. Exit 77 means skipped (Linux without an X display).
    set(_multiq_value_entry_home "${CMAKE_CURRENT_BINARY_DIR}/value-entry-home")
    file(MAKE_DIRECTORY "${_multiq_value_entry_home}")
    if(WIN32)
        file(MAKE_DIRECTORY "${_multiq_value_entry_home}/AppData/Roaming")
    endif()
    set_tests_properties(MultiQValueEntry PROPERTIES
        ENVIRONMENT "CFFIXED_USER_HOME=${_multiq_value_entry_home};HOME=${_multiq_value_entry_home};USERPROFILE=${_multiq_value_entry_home}"
        SKIP_RETURN_CODE 77)
endif()
