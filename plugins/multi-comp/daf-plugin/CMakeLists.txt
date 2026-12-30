cmake_minimum_required(VERSION 3.15)
project(MultiComp2DAF VERSION 1.0.0)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()
include("${CMAKE_CURRENT_SOURCE_DIR}/../../shared-daf/cmake/DuskDafPlugin.cmake")
# The editor bundles the family's face, Barlow Condensed, so its metrics (and the readability floor checked on macOS)
# are the same on every OS; a system font differed by OS. dusk_daf_embed_font writes the C arrays under the build tree,
# so nothing hex-encoded is committed.
set(MULTICOMP_GENERATED_DIR "${CMAKE_CURRENT_BINARY_DIR}/generated")
dusk_daf_embed_font(kMcFontSemiBold
    "${CMAKE_CURRENT_SOURCE_DIR}/../../shared-daf/fonts/BarlowCondensed/BarlowCondensed-SemiBold.ttf"
    "${MULTICOMP_GENERATED_DIR}/MultiCompFontSemiBold.inc")
dusk_daf_embed_font(kMcFontRegular
    "${CMAKE_CURRENT_SOURCE_DIR}/../../shared-daf/fonts/BarlowCondensed/BarlowCondensed-Regular.ttf"
    "${MULTICOMP_GENERATED_DIR}/MultiCompFontRegular.inc")
# Bit-identical DSP on every platform: no fused multiply-add. Clang fuses
# a*b+c within an expression by default and GCC on arm64 across statements,
# while x86-64 without FMA fuses nothing, so the same source rendered audio
# that differed by ~70 float ulps between macOS and Linux and broke the
# captured witnesses there. MSVC's default /fp:precise already does not
# contract. Applies to the plugin and every test target below.
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
  add_compile_options(-ffp-contract=off)
endif()
daf_add_plugin(multi-comp-2
  TARGETS clap vst3 lv2 jack au
  # Keep MONOLITHIC: the UI uses the same-process meter bridge and LV2 must
  # advertise the embedded UI alongside the DSP binary.
  MONOLITHIC
  UI_TYPE opengl
  FILES_DSP MultiCompPlugin.cpp ../core/MultiCompDSP.cpp
  FILES_UI MultiCompUI.cpp ${DUSK_DAF_UI_SOURCES})
target_include_directories(multi-comp-2 PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}" "${CMAKE_CURRENT_SOURCE_DIR}/../core"
  "${MULTICOMP_GENERATED_DIR}" ${DUSK_DAF_INCLUDE_DIRS})
target_compile_definitions(multi-comp-2 PUBLIC MULTICOMP2_VERSION_MAJOR=${PROJECT_VERSION_MAJOR} MULTICOMP2_VERSION_MINOR=${PROJECT_VERSION_MINOR} MULTICOMP2_VERSION_PATCH=${PROJECT_VERSION_PATCH})
if(APPLE)
  # DAF's generic AU path lookup can resolve the remote host executable in
  # AUHostingService. Resolve from code linked into this component instead.
  target_sources(multi-comp-2-au PRIVATE MultiCompAUComponentBundlePath.mm)
endif()
if(TARGET multi-comp-2-lv2)
  # DAF writes full sessions for factory presets. Keep its manifest and preset
  # URIs, but write only the ports the corresponding program changes (#475).
  add_executable(MultiCompLv2Presets MultiCompLv2Presets.cpp)
  set_property(TARGET multi-comp-2-lv2 APPEND PROPERTY LINK_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/MultiCompLv2Presets.cpp")
  # Use the same emulator command as DAF's preceding lv2_ttl_generator
  # (including toolchains which pass a space-separated command line).
  set(_mc2_emulator "${CMAKE_CROSSCOMPILING_EMULATOR}")
  separate_arguments(_mc2_emulator)
  add_custom_command(TARGET multi-comp-2-lv2 POST_BUILD
    COMMAND ${_mc2_emulator} "$<TARGET_FILE:MultiCompLv2Presets>"
            "$<TARGET_FILE_DIR:multi-comp-2-lv2>/presets.ttl"
    COMMENT "Writing Multi-Comp 2 LV2 factory preset ports"
    VERBATIM)
endif()
dusk_daf_bundle_info(multi-comp-2 IDENTIFIER com.duskaudio.multicomp2 VERSION ${PROJECT_VERSION})
dusk_daf_install_local(multi-comp-2 LV2_PROGRAMS)
dusk_daf_add_build_id(multi-comp-2-dsp multi-comp-2-ui)   # the targets of MultiCompPlugin.cpp and MultiCompUI.cpp

if(NOT CMAKE_CROSSCOMPILING)
  enable_testing()
  # These core tests use identical flags. The plugin, host-access and LV2
  # builds have their own definitions or include paths and stay separate.
  add_library(MultiCompTestDSP OBJECT ../core/MultiCompDSP.cpp)
  target_include_directories(MultiCompTestDSP PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/../core"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../shared-daf/dsp")
  target_compile_features(MultiCompTestDSP PRIVATE cxx_std_17)

  add_executable(MultiCompCoreTest
    ../core/tests/MultiCompCoreTests.cpp
    $<TARGET_OBJECTS:MultiCompTestDSP>)
  target_include_directories(MultiCompCoreTest PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/../core"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../shared-daf/dsp")
  target_compile_features(MultiCompCoreTest PRIVATE cxx_std_17)
  dusk_daf_test_groups(MultiCompCore MultiCompCoreTest 4)
  foreach(regression IN ITEMS DigitalRegression ModernRegression ControlRegression)
    add_executable(MultiComp${regression}Test
      ../core/tests/MultiComp${regression}Tests.cpp $<TARGET_OBJECTS:MultiCompTestDSP>)
    target_include_directories(MultiComp${regression}Test PRIVATE
      "${CMAKE_CURRENT_SOURCE_DIR}/../core"
      "${CMAKE_CURRENT_SOURCE_DIR}/../../shared-daf/dsp")
    target_compile_features(MultiComp${regression}Test PRIVATE cxx_std_17)
    add_test(NAME MultiComp${regression} COMMAND MultiComp${regression}Test)
  endforeach()
  # Accuracy against the measured reference units: runs every such assertion
  # and reports each failure, but is not a release gate (CI excludes the
  # report-only label). See runParityTests() in MultiCompCoreTests.cpp.
  dusk_daf_test_groups(MultiCompParity MultiCompCoreTest 4 ARGS --parity LABEL report-only)
  dusk_daf_parallel_tests(MultiCompDigitalRegression MultiCompModernRegression MultiCompControlRegression
    MultiCompBusControl MultiCompBusDynamics MultiCompBusFrequency MultiCompBusProgramme
    MultiCompBusMeter MultiCompBusCompletion MultiCompBusWitness MultiCompBusMix
    MultiCompBusCeiling MultiCompNonFinite)

  add_executable(MultiCompBusControlTest ../core/tests/MultiCompBusControlTests.cpp $<TARGET_OBJECTS:MultiCompTestDSP>)
  target_include_directories(MultiCompBusControlTest PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../core" "${CMAKE_CURRENT_SOURCE_DIR}/../../shared-daf/dsp")
  target_compile_features(MultiCompBusControlTest PRIVATE cxx_std_17)
  add_test(NAME MultiCompBusControl COMMAND MultiCompBusControlTest)

  add_executable(MultiCompBusDynamicsTest ../core/tests/MultiCompBusDynamicsTests.cpp $<TARGET_OBJECTS:MultiCompTestDSP>)
  target_include_directories(MultiCompBusDynamicsTest PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../core" "${CMAKE_CURRENT_SOURCE_DIR}/../../shared-daf/dsp")
  target_compile_features(MultiCompBusDynamicsTest PRIVATE cxx_std_17)
  add_test(NAME MultiCompBusDynamics COMMAND MultiCompBusDynamicsTest)

  add_executable(MultiCompBusFrequencyTest ../core/tests/MultiCompBusFrequencyTests.cpp $<TARGET_OBJECTS:MultiCompTestDSP>)
  target_include_directories(MultiCompBusFrequencyTest PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../core" "${CMAKE_CURRENT_SOURCE_DIR}/../../shared-daf/dsp")
  target_compile_features(MultiCompBusFrequencyTest PRIVATE cxx_std_17)
  add_test(NAME MultiCompBusFrequency COMMAND MultiCompBusFrequencyTest)

  add_executable(MultiCompBusProgrammeTest ../core/tests/MultiCompBusProgrammeTests.cpp $<TARGET_OBJECTS:MultiCompTestDSP>)
  target_include_directories(MultiCompBusProgrammeTest PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../core" "${CMAKE_CURRENT_SOURCE_DIR}/../../shared-daf/dsp")
  target_compile_features(MultiCompBusProgrammeTest PRIVATE cxx_std_17)
  add_test(NAME MultiCompBusProgramme COMMAND MultiCompBusProgrammeTest)

  add_executable(MultiCompBusMeterTest ../core/tests/MultiCompBusMeterTests.cpp $<TARGET_OBJECTS:MultiCompTestDSP>)
  target_include_directories(MultiCompBusMeterTest PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../core" "${CMAKE_CURRENT_SOURCE_DIR}/../../shared-daf/dsp")
  target_compile_features(MultiCompBusMeterTest PRIVATE cxx_std_17)
  add_test(NAME MultiCompBusMeter COMMAND MultiCompBusMeterTest)

  add_executable(MultiCompBusCompletionTest ../core/tests/MultiCompBusCompletionTests.cpp $<TARGET_OBJECTS:MultiCompTestDSP>)
  target_include_directories(MultiCompBusCompletionTest PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../core" "${CMAKE_CURRENT_SOURCE_DIR}/../../shared-daf/dsp")
  target_compile_features(MultiCompBusCompletionTest PRIVATE cxx_std_17)
  add_test(NAME MultiCompBusCompletion COMMAND MultiCompBusCompletionTest)

  # One executable, two independently reported gates: the dry/wet mix and the
  # compressed output ceiling share the native programme and scoring helpers.
  # Pins the known, unfixed BUS drive-law divergence so it cannot grow silently.
  # This is a witness, not a parity gate: see the header of the test source.
  add_executable(MultiCompBusWitnessTest ../core/tests/MultiCompBusWitnessTests.cpp $<TARGET_OBJECTS:MultiCompTestDSP>)
  target_include_directories(MultiCompBusWitnessTest PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../core" "${CMAKE_CURRENT_SOURCE_DIR}/../../shared-daf/dsp")
  target_compile_features(MultiCompBusWitnessTest PRIVATE cxx_std_17)
  add_test(NAME MultiCompBusWitness COMMAND MultiCompBusWitnessTest)

  add_executable(MultiCompBusOutputTest ../core/tests/MultiCompBusOutputTests.cpp $<TARGET_OBJECTS:MultiCompTestDSP>)
  target_include_directories(MultiCompBusOutputTest PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../core" "${CMAKE_CURRENT_SOURCE_DIR}/../../shared-daf/dsp")
  target_compile_features(MultiCompBusOutputTest PRIVATE cxx_std_17)
  add_test(NAME MultiCompBusMix COMMAND MultiCompBusOutputTest --mix)
  add_test(NAME MultiCompBusCeiling COMMAND MultiCompBusOutputTest --ceiling)

  # One inf/NaN sample, or a finite burst that overflows a stage, must not latch:
  # every mode stays finite and recovers, from the main input and the sidechain.
  add_executable(MultiCompNonFiniteTest ../core/tests/MultiCompNonFiniteTests.cpp $<TARGET_OBJECTS:MultiCompTestDSP>)
  target_include_directories(MultiCompNonFiniteTest PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../core" "${CMAKE_CURRENT_SOURCE_DIR}/../../shared-daf/dsp")
  target_compile_features(MultiCompNonFiniteTest PRIVATE cxx_std_17)
  add_test(NAME MultiCompNonFinite COMMAND MultiCompNonFiniteTest)

  add_executable(MultiCompPluginLayerTest
    MultiCompPluginLayerTests.cpp $<TARGET_OBJECTS:MultiCompTestDSP>)
  target_include_directories(MultiCompPluginLayerTest PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}"
    "${CMAKE_CURRENT_SOURCE_DIR}/../core"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../shared-daf/dsp")
  target_compile_features(MultiCompPluginLayerTest PRIVATE cxx_std_17)
  add_test(NAME MultiCompPluginLayer COMMAND MultiCompPluginLayerTest)

  # Hosts the built LV2 through lilv: DAF's LV2 port handling, the exported
  # presets and the LV2 state interface, which the VST3, CLAP and pluginval
  # runs never reach. Needs lilv. On Linux, where CI runs the tests, an LV2
  # build without it fails to configure rather than going green with the
  # test unregistered.
  find_package(PkgConfig QUIET)
  if(PkgConfig_FOUND)
    pkg_check_modules(MULTICOMP_LILV QUIET IMPORTED_TARGET lilv-0)
  endif()
  if(TARGET multi-comp-2-lv2 AND NOT MULTICOMP_LILV_FOUND)
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
      message(FATAL_ERROR
        "multi-comp-2: the LV2 host test needs the lilv-0 development files "
        "(liblilv-dev). Install them, or build without the LV2 format.")
    endif()
    message(STATUS "MultiCompLv2 not registered: lilv-0 development files not found")
  endif()
  if(TARGET multi-comp-2-lv2 AND MULTICOMP_LILV_FOUND)
    add_executable(MultiCompLv2Test MultiCompLv2Tests.cpp ../core/MultiCompDSP.cpp)
    # The local host library may have only the native slice. Keep the plugin
    # universal and run this host in the build machine's architecture.
    if("arm64" IN_LIST CMAKE_OSX_ARCHITECTURES AND "x86_64" IN_LIST CMAKE_OSX_ARCHITECTURES
       AND CMAKE_HOST_SYSTEM_PROCESSOR IN_LIST CMAKE_OSX_ARCHITECTURES)
      set_property(TARGET MultiCompLv2Test PROPERTY OSX_ARCHITECTURES "${CMAKE_HOST_SYSTEM_PROCESSOR}")
    endif()
    target_include_directories(MultiCompLv2Test PRIVATE
      "${CMAKE_CURRENT_SOURCE_DIR}"
      "${CMAKE_CURRENT_SOURCE_DIR}/../core"
      "${CMAKE_CURRENT_SOURCE_DIR}/../../shared-daf/dsp")
    target_compile_features(MultiCompLv2Test PRIVATE cxx_std_17)
    target_link_libraries(MultiCompLv2Test PRIVATE PkgConfig::MULTICOMP_LILV)
    add_dependencies(MultiCompLv2Test multi-comp-2-lv2)
    add_test(NAME MultiCompLv2
             COMMAND MultiCompLv2Test "${CMAKE_BINARY_DIR}/bin/multi-comp-2.lv2")
  endif()

  add_executable(MultiCompVintageControlTest MultiCompVintageControlTests.cpp)
  target_include_directories(MultiCompVintageControlTest PRIVATE ${DUSK_DAF_INCLUDE_DIRS})
  add_test(NAME MultiCompVintageControls COMMAND MultiCompVintageControlTest)

  add_executable(MultiCompMeterRenderTest MultiCompMeterRenderTests.cpp
    "${DAFWIDGETS_PATH}/imgui/DearImGui/imgui.cpp"
    "${DAFWIDGETS_PATH}/imgui/DearImGui/imgui_draw.cpp"
    "${DAFWIDGETS_PATH}/imgui/DearImGui/imgui_tables.cpp"
    "${DAFWIDGETS_PATH}/imgui/DearImGui/imgui_widgets.cpp")
  target_include_directories(MultiCompMeterRenderTest PRIVATE ${DUSK_DAF_INCLUDE_DIRS})
  add_test(NAME MultiCompMeterRender COMMAND MultiCompMeterRenderTest)

  # MultiCompEmbeddedUi is the same file against the editor a host builds into its own window
  # (MULTICOMP2_EMBEDDED_UI): the canvas without the header, no settings drawer, and every face answering at the
  # canvas positions it has in the plug-in.
  foreach(editor IN ITEMS ModernUi EmbeddedUi)
    add_executable(MultiComp${editor}Test MultiCompModernUiTests.cpp
      "${DAFWIDGETS_PATH}/imgui/DearImGui/imgui.cpp"
      "${DAFWIDGETS_PATH}/imgui/DearImGui/imgui_draw.cpp"
      "${DAFWIDGETS_PATH}/imgui/DearImGui/imgui_tables.cpp"
      "${DAFWIDGETS_PATH}/imgui/DearImGui/imgui_widgets.cpp")
    target_include_directories(MultiComp${editor}Test PRIVATE "${MULTICOMP_GENERATED_DIR}" ${DUSK_DAF_INCLUDE_DIRS})
    target_compile_features(MultiComp${editor}Test PRIVATE cxx_std_17)
    target_compile_definitions(MultiComp${editor}Test PRIVATE IMGUI_ENABLE_TEST_ENGINE)   # the items a frame lays out
    add_test(NAME MultiComp${editor} COMMAND MultiComp${editor}Test)
  endforeach()
  target_compile_definitions(MultiCompEmbeddedUiTest PRIVATE MULTICOMP2_EMBEDDED_UI=1)
  target_compile_definitions(MultiCompModernUiTest PRIVATE "DUSK_BUILD_SUFFIX=\" (0123abcd.4567cdef)\"")

  # The plug-in as a host builds it into its own binary: DAF's static target and the embedded-editor macro on every
  # source, the instance driven through MultiCompAccess.hpp (the editor's face mask, the host's channel layout).
  add_executable(MultiCompHostAccessTest MultiCompHostAccessTests.cpp MultiCompPlugin.cpp ../core/MultiCompDSP.cpp
    "${DAF_PATH}/daf/DafPluginMain.cpp")
  target_compile_definitions(MultiCompHostAccessTest PRIVATE DAF_PLUGIN_TARGET_STATIC MULTICOMP2_EMBEDDED_UI=1)
  target_include_directories(MultiCompHostAccessTest PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}"
    "${CMAKE_CURRENT_SOURCE_DIR}/../core"
    "${DAF_PATH}/daf"
    "${DAF_PATH}/daf/src"
    ${DUSK_DAF_INCLUDE_DIRS})
  target_compile_features(MultiCompHostAccessTest PRIVATE cxx_std_17)
  target_link_libraries(MultiCompHostAccessTest PRIVATE ${CMAKE_DL_LIBS})
  add_test(NAME MultiCompHostAccess COMMAND MultiCompHostAccessTest)

  if(APPLE)
    add_test(NAME MultiCompMacClassNames
             COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/../tests/check_macos_classes.sh"
                     "$<TARGET_FILE:multi-comp-2-au>" "$<TARGET_FILE:multi-comp-2-clap>"
                     "$<TARGET_FILE:multi-comp-2-vst3>" "$<TARGET_FILE:multi-comp-2-lv2>")
    add_test(NAME MultiCompBundleInfo
             COMMAND bash "${DUSK_SHARED_DAF_DIR}/tests/check_bundle_info.sh"
                     com.duskaudio.multicomp2 "${PROJECT_VERSION}"
                     "${CMAKE_BINARY_DIR}/bin/multi-comp-2.component"
                     "${CMAKE_BINARY_DIR}/bin/multi-comp-2.vst3" "${CMAKE_BINARY_DIR}/bin/multi-comp-2.clap")
    add_executable(MultiCompAUTest MultiCompAUTests.cpp)
    target_compile_features(MultiCompAUTest PRIVATE cxx_std_17)
    target_compile_definitions(MultiCompAUTest PRIVATE
      MULTICOMP_AU_BINARY="$<TARGET_FILE:multi-comp-2-au>")
    target_link_libraries(MultiCompAUTest PRIVATE
      "-framework AudioToolbox"
      "-framework AudioUnit")
    add_dependencies(MultiCompAUTest multi-comp-2-au)
    add_test(NAME MultiCompAU COMMAND MultiCompAUTest)
  endif()

  # Restores sessions through the built VST3, CLAP and AU as each host format
  # restores one: the "parameters" state, then the wrapper's parameter list.
  # An alpha session (state version 6, mode 4) must reopen in FET, a factory
  # program must come back, and a newer state must be refused. Loads the
  # binaries directly, without installing them.
  add_executable(MultiCompSessionRestoreTest MultiCompSessionRestoreTests.cpp)
  target_include_directories(MultiCompSessionRestoreTest PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}"
    "${CMAKE_CURRENT_SOURCE_DIR}/../core"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../shared-daf/dsp"
    "${DAF_PATH}/daf/src")
  target_compile_features(MultiCompSessionRestoreTest PRIVATE cxx_std_17)
  target_link_libraries(MultiCompSessionRestoreTest PRIVATE ${CMAKE_DL_LIBS})
  add_dependencies(MultiCompSessionRestoreTest multi-comp-2-vst3 multi-comp-2-clap)
  add_test(NAME MultiCompVst3SessionRestore
           COMMAND MultiCompSessionRestoreTest --vst3 "$<TARGET_FILE:multi-comp-2-vst3>")
  add_test(NAME MultiCompClapSessionRestore
           COMMAND MultiCompSessionRestoreTest --clap "$<TARGET_FILE:multi-comp-2-clap>")
  add_test(NAME MultiCompVst3QuitWithoutShutdown
           COMMAND MultiCompSessionRestoreTest --vst3-quit "$<TARGET_FILE:multi-comp-2-vst3>")
  add_test(NAME MultiCompClapQuitWithoutShutdown
           COMMAND MultiCompSessionRestoreTest --clap-quit "$<TARGET_FILE:multi-comp-2-clap>")
  if(APPLE)
    target_link_libraries(MultiCompSessionRestoreTest PRIVATE
      "-framework AudioToolbox" "-framework AudioUnit" "-framework CoreFoundation")
    add_dependencies(MultiCompSessionRestoreTest multi-comp-2-au)
    add_test(NAME MultiCompAUSessionRestore
             COMMAND MultiCompSessionRestoreTest --au "$<TARGET_FILE:multi-comp-2-au>")
  endif()

  add_executable(DuskUserPresetStoreTest
    ../../shared-daf/ui/tests/DuskUserPresetStoreTest.cpp)
  target_include_directories(DuskUserPresetStoreTest PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/../../shared-daf/ui")
  target_compile_features(DuskUserPresetStoreTest PRIVATE cxx_std_17)
  add_test(NAME DuskUserPresetStore COMMAND DuskUserPresetStoreTest)

  add_executable(DuskCrashLogReportTest
    ../../shared-daf/util/tests/CrashLogReportTest.cpp)
  target_compile_features(DuskCrashLogReportTest PRIVATE cxx_std_17)
  target_link_libraries(DuskCrashLogReportTest PRIVATE ${CMAKE_DL_LIBS})
  add_test(NAME DuskCrashLogReport COMMAND DuskCrashLogReportTest)

  # Which build a report is about: how the ID is made, and that the built plugins carry it.
  if(NOT WIN32)
    add_test(NAME DuskBuildId
             COMMAND bash "${DUSK_SHARED_DAF_DIR}/tests/check_build_id.sh" "${CMAKE_COMMAND}")
  endif()
  add_test(NAME MultiCompBuildId
           COMMAND "${CMAKE_COMMAND}" "-DHEADER=${CMAKE_CURRENT_BINARY_DIR}/build-id/DuskBuildId.h"
                   "-DVERSION=${PROJECT_VERSION}"
                   "-DBINARIES=$<TARGET_FILE:multi-comp-2-vst3>;$<TARGET_FILE:multi-comp-2-clap>"
                   -P "${DUSK_SHARED_DAF_DIR}/tests/check_build_id.cmake")
endif()

# Fleet gates. Multi-Comp 2 had none of these: nothing opened its editor. The
# drag gate exists because a DAF-Widgets bump broke dragging in every plugin's
# editor and shipped through four green releases, so a plugin outside it is
# exactly the one that would ship broken.
#
# The output-parameter gates arm Opto Peak Reduction first. Multi-Comp 2's five GR
# meters correctly report nothing at the default preset, where
# opto_peak_reduction is 0 and the Opto cell does not compress, so a run that
# only feeds noise cannot tell working meters from dead ones.
dusk_daf_add_output_param_tests(multi-comp-2 "Opto Peak Reduction=0.8")
dusk_daf_add_ui_drag_test(multi-comp-2 306 228)   # Opto GAIN knob (default face), design coordinates of the 1120 x 380 canvas
dusk_daf_add_resize_test(multi-comp-2)
dusk_daf_add_clap_preset_test(multi-comp-2)
