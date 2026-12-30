# Copyright (C) 2026 Dusk Audio — GNU GPL v3.0 or later (see repository LICENSE).
# Third-party components (DAF — ISC; Dear ImGui — MIT; and others) are attributed
# in plugins/shared-daf/THIRD_PARTY_LICENSES.md.
#
# DuskDafPlugin.cmake — shared DAF wiring for Dusk Audio DAF plugins.
#
# include() this from a plugin's CMakeLists after project(). It locates the
# DAF checkout (a sibling by default, overridable with -DDAF_PATH=...), adds DAF
# as a subdirectory, and exposes DUSK_DAF_UI_SOURCES (the DearImGui wrapper), DUSK_DAF_WIDGET_SOURCES
# (the Dusk console widget set, opt-in) and DUSK_DAF_INCLUDE_DIRS (shared-daf
# dsp/ui + DAF widgets) for the caller to attach. Plugins still call
# daf_add_plugin themselves so per-plugin TARGETS/FILES stay local.

if(NOT DEFINED DUSK_SHARED_DAF_DIR)
    set(DUSK_SHARED_DAF_DIR "${CMAKE_CURRENT_LIST_DIR}/..")
endif()
set(DUSK_SHARED_DAF_CMAKE_DIR "${CMAKE_CURRENT_LIST_DIR}")
include("${CMAKE_CURRENT_LIST_DIR}/DuskDafTests.cmake")

# repo root is three levels up from plugins/<name>/daf-plugin
set(_dusk_repo_root "${CMAKE_CURRENT_SOURCE_DIR}/../../..")
set(DAF_PATH        "${_dusk_repo_root}/../DAF"         CACHE PATH "Path to Dusk Audio Framework")
set(DAFWIDGETS_PATH "${DAF_PATH}/widgets")

if(NOT EXISTS "${DAF_PATH}/CMakeLists.txt")
    message(FATAL_ERROR "DAF not found at ${DAF_PATH} — clone https://github.com/dusk-audio/DAF (our fork; do not use upstream DISTRHO/DPF) or pass -DDAF_PATH=...")
endif()
if(NOT EXISTS "${DAFWIDGETS_PATH}/imgui/DearImGui.cpp")
    message(FATAL_ERROR "DAF widgets not found at ${DAFWIDGETS_PATH} — use a DAF checkout with its in-tree widgets/ directory selected by -DDAF_PATH=...")
endif()

# The Windows download is the plugin alone, so the C++ runtime goes into the plugin:
# one that imports MSVCP140.dll or VCRUNTIME140.dll does not load on a computer where
# no other program has installed them (#539). Set before the framework, whose static
# libraries have to use the same runtime. A project that adds a plugin to its own
# build keeps its own choice. .github/scripts/check_windows_runtime.py checks the
# built files.
if(MSVC AND NOT DEFINED CMAKE_MSVC_RUNTIME_LIBRARY
   AND CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
endif()

# A Windows crash log gives offsets into the plugin, which only the symbol file (.pdb) of
# the same link turns into functions (#547), so a Release build writes one as well:
# dusk_daf_install_local() says where. /DEBUG makes the linker keep unused and identical
# functions, so both are asked for again: the plugin's code is the one it had without.
if(MSVC AND CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    string(APPEND CMAKE_C_FLAGS_RELEASE " /Z7")
    string(APPEND CMAKE_CXX_FLAGS_RELEASE " /Z7")
    string(APPEND CMAKE_MODULE_LINKER_FLAGS_RELEASE " /DEBUG /OPT:REF /OPT:ICF")
endif()

if(NOT TARGET daf)
    add_subdirectory("${DAF_PATH}" daf EXCLUDE_FROM_ALL)
endif()

set(DUSK_DAF_UI_SOURCES  "${DAFWIDGETS_PATH}/imgui/DearImGui.cpp")

# The Dusk console widget set (DAF widgets/dusk/DuskWidgets.hpp): the knob with
# its baked dome, the fader, the meters, the needle meter, the button bank and the
# rest. Its header is not header-only, so a plugin that includes it and does not
# compile this fails to link -- which is what dusk-audio/DAF-Widgets#6 reports.
#
# Named rather than folded into DUSK_DAF_UI_SOURCES, because it is opt-in. The
# plugins in this repository draw with the header-only toolkit in shared-daf/ui
# instead, and none of them includes DuskWidgets.hpp today; adding a thousand
# lines to all six for a kit they do not call would cost build time and binary
# size for nothing. A plugin that does draw with the kit appends this to its
# FILES_UI next to DUSK_DAF_UI_SOURCES.
set(DUSK_DAF_WIDGET_SOURCES "${DAFWIDGETS_PATH}/dusk/DuskWidgets.cpp")

set(DUSK_DAF_INCLUDE_DIRS
    "${DUSK_SHARED_DAF_DIR}"
    "${DUSK_SHARED_DAF_DIR}/dsp"
    "${DUSK_SHARED_DAF_DIR}/ui"
    "${DAFWIDGETS_PATH}/imgui"
    "${DAFWIDGETS_PATH}/dusk")

# ---------------------------------------------------------------------------------------------------------------------
# Embed a TTF face as a C byte array, at configure time, into the build tree.
#
# The UIs bundle their typeface so metrics are identical on every OS
# (DuskImGuiFont.hpp's loadEmbeddedCrispFontSets takes a pointer + length). The
# faces themselves already live in the repository once, under
# plugins/shared-daf/fonts; generating the C array here means a plugin does not
# have to commit a second, hex-encoded copy of the same bytes (Tape Echo 2's two
# checked-in .inc files are 1.3 MB of exactly that).
#
# Generated next to the build, never into the source tree, and written through
# copy_if_different so a reconfigure does not force a rebuild of the UI.
#
#   dusk_daf_embed_font(kMyFontSemiBold
#       "${DUSK_SHARED_DAF_DIR}/fonts/BarlowCondensed/BarlowCondensed-SemiBold.ttf"
#       "${CMAKE_CURRENT_BINARY_DIR}/generated/MyFontSemiBold.inc")
#
# Costs about 0.15 s per face at configure time.
function(dusk_daf_embed_font symbol ttf out)
    if(NOT EXISTS "${ttf}")
        message(FATAL_ERROR "dusk_daf_embed_font(${symbol}): no such font file: ${ttf}")
    endif()
    get_filename_component(_dusk_font_dir "${out}" DIRECTORY)
    file(MAKE_DIRECTORY "${_dusk_font_dir}")
    get_filename_component(_dusk_font_name "${ttf}" NAME)

    file(READ "${ttf}" _dusk_font_hex HEX)
    file(SIZE "${ttf}" _dusk_font_size)
    string(REGEX REPLACE "(..)" "0x\\1," _dusk_font_bytes "${_dusk_font_hex}")
    # CMake's regex has no {n} repetition, so the 16-byte row is spelled out.
    string(REGEX REPLACE "(0x..,0x..,0x..,0x..,0x..,0x..,0x..,0x..,0x..,0x..,0x..,0x..,0x..,0x..,0x..,0x..,)" "\\1\n  " _dusk_font_bytes "${_dusk_font_bytes}")

    file(WRITE "${out}.tmp"
"// GENERATED at configure time by dusk_daf_embed_font() from ${_dusk_font_name}.
// SIL Open Font License 1.1 - see plugins/shared-daf/fonts/BarlowCondensed/OFL.txt.
// Lives in the build tree. Do not edit and do not commit.
static const unsigned char ${symbol}[] = {
  ${_dusk_font_bytes}
};
static const unsigned int ${symbol}_len = ${_dusk_font_size}u;
")
    execute_process(COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${out}.tmp" "${out}")
    file(REMOVE "${out}.tmp")
endfunction()

# Let the named targets include "DuskBuildId.h", which defines DUSK_BUILD_SUFFIX: the text
# after the version that says which build this is (DuskBuildId.cmake). Written before they
# compile, on every build. The plugin's own targets need it and nothing else, so its folder
# is only on their include path: what compiles the same sources elsewhere, a test or a
# project of its own, finds no header and has to do without (MultiCompVersion.hpp).
function(dusk_daf_add_build_id)
    set(_dusk_id_dir "${CMAKE_CURRENT_BINARY_DIR}/build-id")
    add_custom_target(dusk-build-id
        COMMAND "${CMAKE_COMMAND}"
            "-DOUTPUT=${_dusk_id_dir}/DuskBuildId.h"
            "-DSOURCE_DIR=${DUSK_SHARED_DAF_DIR}/.."
            "-DDAF_DIR=${DAF_PATH}"
            -P "${DUSK_SHARED_DAF_CMAKE_DIR}/DuskBuildId.cmake"
        BYPRODUCTS "${_dusk_id_dir}/DuskBuildId.h"
        COMMENT "Naming the build"
        VERBATIM)
    foreach(_dusk_id_target ${ARGN})
        add_dependencies(${_dusk_id_target} dusk-build-id)
        target_include_directories(${_dusk_id_target} PRIVATE "${_dusk_id_dir}")
    endforeach()
endfunction()

# Say in the macOS VST3 and CLAP bundles which plugin and which release they are, as DAF does
# for the AU. DAF writes one file for both formats, with an identifier of its own and version
# 1.0, and that is what Finder and crash reports show (#550). Call AFTER daf_add_plugin:
#   dusk_daf_bundle_info(my-plugin IDENTIFIER com.duskaudio.myplugin VERSION ${PROJECT_VERSION})
# IDENTIFIER is the AU's; the others append their format, so that no two bundles share one.
function(dusk_daf_bundle_info plugin_name)
    cmake_parse_arguments(_dusk_info "" "IDENTIFIER;VERSION" "" ${ARGN})
    if(NOT (APPLE AND CMAKE_HOST_APPLE))
        return()
    endif()
    foreach(_format vst3 clap)
        if(NOT TARGET ${plugin_name}-${_format})
            continue()
        endif()
        foreach(_entry
                "CFBundleIdentifier;${_dusk_info_IDENTIFIER}.${_format}"
                "CFBundleShortVersionString;${_dusk_info_VERSION}"
                "CFBundleVersion;${_dusk_info_VERSION}")
            list(GET _entry 0 _key)
            list(GET _entry 1 _value)
            execute_process(
                COMMAND /usr/bin/plutil -replace "${_key}" -string "${_value}"
                    "${PROJECT_BINARY_DIR}/bin/${plugin_name}.${_format}/Contents/Info.plist"
                RESULT_VARIABLE _result)
            if(NOT _result EQUAL 0)
                message(FATAL_ERROR "${plugin_name}.${_format}: cannot set ${_key} in its Info.plist")
            endif()
        endforeach()
    endforeach()
endfunction()

# Copy the built CLAP/VST3/LV2 (and AU) artefacts into the user plugin dirs after
# each build, so hosts load the freshly built binary (DAF's ninja target only
# writes to <build>/bin). Call AFTER daf_add_plugin with the plugin base name.
# Opt-in, as JUCE's COPY_PLUGIN_AFTER_BUILD is: a build must not change what the
# hosts on this machine load unless asked to. Enable with
# -DDUSK_DAF_INSTALL_LOCAL=ON.
option(DUSK_DAF_INSTALL_LOCAL "Copy built DAF plugins into the user plugin dirs after build" OFF)

function(dusk_daf_install_local plugin_name)
    cmake_parse_arguments(DUSK_DAF "LV2_PROGRAMS" "" "" ${ARGN})

    # The symbol files beside bin/, not in it: the linker would put the VST3's inside the
    # bundle that ships. .github/scripts/collect_windows_symbols.py takes them from there.
    if(MSVC)
        file(MAKE_DIRECTORY "${CMAKE_BINARY_DIR}/symbols")
        foreach(_format vst3 clap lv2)
            if(TARGET ${plugin_name}-${_format})
                set_target_properties(${plugin_name}-${_format} PROPERTIES
                    PDB_NAME "${plugin_name}-${_format}"
                    PDB_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/symbols/$<0:>")
            endif()
        endforeach()
    endif()

    # DAF's preset exporter can prematurely close an lv2:port list when an
    # output parameter appears before later input parameters. Repair the
    # generated Turtle before validation, packaging, or local installation.
    if(TARGET ${plugin_name}-lv2)
        add_custom_command(TARGET ${plugin_name}-lv2 POST_BUILD
            COMMAND ${CMAKE_COMMAND}
                "-DPRESETS_FILE=${CMAKE_BINARY_DIR}/bin/${plugin_name}.lv2/presets.ttl"
                "-DEXPECT_PRESETS=${DUSK_DAF_LV2_PROGRAMS}"
                -P "${DUSK_SHARED_DAF_CMAKE_DIR}/DuskFixLv2Presets.cmake"
            COMMENT "Checking ${plugin_name}.lv2 factory-preset metadata"
            VERBATIM)
    endif()

    # Apple's AU registrar validates the signature of the completed component
    # bundle, including Info.plist.  The arm64 linker only ad-hoc signs the
    # executable, which leaves a bundle that codesign --strict (and Logic) will
    # reject once DAF adds the remaining bundle files.  Re-sign the finished AU
    # before either validation or local installation.
    # The verify pass is not decoration: a stale resource left in the bundle, or a
    # post-sign edit of Info.plist, breaks the seal in a way that only shows up as
    # the component silently missing from the host's plugin menu. Fail the build
    # instead, matching the identical sign+verify pair in .github/workflows/daf-build.yml.
    if(CMAKE_HOST_APPLE AND TARGET ${plugin_name}-au)
        add_custom_command(TARGET ${plugin_name}-au POST_BUILD
            COMMAND /usr/bin/codesign --force --deep --sign -
                "${CMAKE_BINARY_DIR}/bin/${plugin_name}.component"
            COMMAND /usr/bin/codesign --verify --deep --strict --verbose=2
                "${CMAKE_BINARY_DIR}/bin/${plugin_name}.component"
            COMMENT "Signing ${plugin_name}.component"
            VERBATIM)
    endif()

    if(NOT DUSK_DAF_INSTALL_LOCAL)
        return()
    endif()
    if(NOT DEFINED ENV{HOME} OR "$ENV{HOME}" STREQUAL "")
        message(STATUS "DUSK_DAF_INSTALL_LOCAL: HOME unset, skipping local install of ${plugin_name}")
        return()
    endif()

    if(CMAKE_HOST_APPLE)
        set(_clap "$ENV{HOME}/Library/Audio/Plug-Ins/CLAP")
        set(_vst3 "$ENV{HOME}/Library/Audio/Plug-Ins/VST3")
        set(_lv2  "$ENV{HOME}/Library/Audio/Plug-Ins/LV2")
        set(_au   "$ENV{HOME}/Library/Audio/Plug-Ins/Components")  # AU is macOS-only
    else()
        set(_clap "$ENV{HOME}/.clap")
        set(_vst3 "$ENV{HOME}/.vst3")
        set(_lv2  "$ENV{HOME}/.lv2")
    endif()
    set(_bin "${CMAKE_BINARY_DIR}/bin")

    # Remove the installed copy before copying, as JUCE's copyDir.cmake does:
    # copy_directory merges, so a file an older build installed and this one no
    # longer produces would stay in the bundle. (A host with the plugin loaded keeps
    # its mapped binary either way: CMake's copy writes a new file, where cp would
    # rewrite the loaded one in place.)
    # Before 3.16, `cmake -E remove_directory` follows a symlink to a directory and
    # empties what it points at, so an installed bundle linked into a build tree
    # would lose the very files about to be copied. 3.16 removes just the link.
    if(CMAKE_VERSION VERSION_GREATER_EQUAL 3.17)
        set(_rm_dir ${CMAKE_COMMAND} -E rm -rf)
        set(_rm_file ${CMAKE_COMMAND} -E rm -f)
    elseif(CMAKE_VERSION VERSION_GREATER_EQUAL 3.16)
        set(_rm_dir ${CMAKE_COMMAND} -E remove_directory)
        set(_rm_file ${CMAKE_COMMAND} -E remove -f)
    else()
        message(FATAL_ERROR
            "DUSK_DAF_INSTALL_LOCAL needs CMake 3.16 or newer (this is ${CMAKE_VERSION}): "
            "older `cmake -E remove_directory` deletes through symlinks. Configure with "
            "-DDUSK_DAF_INSTALL_LOCAL=OFF, or use a newer CMake.")
    endif()

    if(TARGET ${plugin_name}-clap)
        # macOS emits a .clap BUNDLE (directory, like VST3/LV2); Linux/Windows a
        # single-file .clap. Copy accordingly so the macOS install isn't a
        # truncated single-file copy of a bundle.
        if(CMAKE_HOST_APPLE)
            add_custom_command(TARGET ${plugin_name}-clap POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E make_directory "${_clap}"
                COMMAND ${_rm_dir} "${_clap}/${plugin_name}.clap"
                COMMAND ${CMAKE_COMMAND} -E copy_directory "${_bin}/${plugin_name}.clap" "${_clap}/${plugin_name}.clap"
                COMMENT "Installing ${plugin_name}.clap -> ${_clap}"
                VERBATIM)
        else()
            add_custom_command(TARGET ${plugin_name}-clap POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E make_directory "${_clap}"
                COMMAND ${_rm_file} "${_clap}/${plugin_name}.clap"
                COMMAND ${CMAKE_COMMAND} -E copy "${_bin}/${plugin_name}.clap" "${_clap}/${plugin_name}.clap"
                COMMENT "Installing ${plugin_name}.clap -> ${_clap}"
                VERBATIM)
        endif()
    endif()
    if(TARGET ${plugin_name}-vst3)
        add_custom_command(TARGET ${plugin_name}-vst3 POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E make_directory "${_vst3}"
            COMMAND ${_rm_dir} "${_vst3}/${plugin_name}.vst3"
            COMMAND ${CMAKE_COMMAND} -E copy_directory "${_bin}/${plugin_name}.vst3" "${_vst3}/${plugin_name}.vst3"
            COMMENT "Installing ${plugin_name}.vst3 -> ${_vst3}"
            VERBATIM)
    endif()
    if(TARGET ${plugin_name}-lv2)
        add_custom_command(TARGET ${plugin_name}-lv2 POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E make_directory "${_lv2}"
            COMMAND ${_rm_dir} "${_lv2}/${plugin_name}.lv2"
            COMMAND ${CMAKE_COMMAND} -E copy_directory "${_bin}/${plugin_name}.lv2" "${_lv2}/${plugin_name}.lv2"
            COMMENT "Installing ${plugin_name}.lv2 -> ${_lv2}"
            VERBATIM)
    endif()
    # AU is a macOS-only .component bundle; DAF only creates the -au target when
    # building on macOS, so this branch is inert (target absent) elsewhere.
    # The AU has a second reason to be removed first: it is code-signed, and a file
    # an older build left behind is absent from the fresh _CodeSignature seal and
    # makes `codesign --verify` report "a sealed resource is missing or invalid",
    # which Apple's AU registrar turns into a component that loads nowhere.
    if(TARGET ${plugin_name}-au)
        add_custom_command(TARGET ${plugin_name}-au POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E make_directory "${_au}"
            COMMAND ${_rm_dir} "${_au}/${plugin_name}.component"
            COMMAND ${CMAKE_COMMAND} -E copy_directory "${_bin}/${plugin_name}.component" "${_au}/${plugin_name}.component"
            COMMAND /usr/bin/codesign --verify --deep --strict --verbose=2 "${_au}/${plugin_name}.component"
            COMMENT "Installing ${plugin_name}.component -> ${_au}"
            VERBATIM)
    endif()
endfunction()

# Register the shared output-parameter regression tests for a plugin that
# exposes meters (dusk-audio/plugins#233 for VST3, #231 for CLAP). Each builds a
# minimal host, runs noise through the plugin's own binary for that format, and
# fails if any output parameter reaches the host as a parameter event -- or if
# the meters stopped moving, which is what keeps the first assertion from being
# satisfiable by simply freezing them.
#
# Call AFTER daf_add_plugin, with the plugin base name. Inert where it cannot
# run: the harnesses dlopen() the plugin binary directly, so Windows and cross
# builds are skipped rather than failed.
#
# Wired for 4k-eq, TapeMachine and tape-echo. multi-comp and sunset-circuits
# also declare kParameterIsOutput meters and are covered by the same wrapper
# fixes, but not by these harnesses: multi-comp's gain-reduction meters only
# move once the compressor is actually compressing, and sunset-circuits is a
# synth with no audio input at all, so neither can satisfy the "meters still
# move" assertion from noise at default settings. Driving them would need
# per-plugin parameter and note setup; the three wired plugins already fail the
# moment either shared wrapper regresses.
#
# A macro, not a function, and deliberately so: enable_testing() called from
# inside a function() sets nothing -- no CTestTestfile.cmake is written and
# ctest reports "No tests were found" while the targets still build, which
# would leave these guards silently dead in a CI job that treats zero tests as a
# pass. A macro expands into the caller's own directory scope, where
# enable_testing() takes effect, so callers cannot forget it. Being a macro is
# also why the body is wrapped in if() rather than guarded with return(): a
# return() here would return from the caller's CMakeLists.
macro(dusk_daf_add_output_param_tests _dusk_op_plugin)   # [<param name>=<normalised> ...]
    # A missing target is a typo or a rename, not a platform the harness cannot
    # run on, and the two must not share a branch: silently skipping it would
    # register no test, leave enable_testing() uncalled, and let CI -- which
    # passes a build that reports zero tests -- go green with these guards dead.
    if(NOT CMAKE_CROSSCOMPILING AND NOT WIN32)
        foreach(_dusk_op_fmt vst3 clap)
            if(NOT TARGET ${_dusk_op_plugin}-${_dusk_op_fmt})
                message(FATAL_ERROR
                    "dusk_daf_add_output_param_tests(${_dusk_op_plugin}): no target "
                    "${_dusk_op_plugin}-${_dusk_op_fmt}. Call this after daf_add_plugin, "
                    "with the plugin base name, and with both formats in TARGETS.")
            endif()
        endforeach()
    endif()

    if(CMAKE_CROSSCOMPILING OR WIN32)
        message(STATUS "Output-parameter tests skipped for ${_dusk_op_plugin} (unsupported platform)")
    else()
        enable_testing()

        # travesty/ and clap/ are DAF's own vendored interfaces; the harnesses
        # speak the same ABI the wrappers are compiled against rather than a
        # second copy of either SDK.
        add_executable(${_dusk_op_plugin}Vst3OutputParamTest
            "${DUSK_SHARED_DAF_DIR}/tests/DafVst3OutputParamTest.cpp")
        target_include_directories(${_dusk_op_plugin}Vst3OutputParamTest PRIVATE "${DAF_PATH}/daf/src")
        target_compile_features(${_dusk_op_plugin}Vst3OutputParamTest PRIVATE cxx_std_17)
        target_link_libraries(${_dusk_op_plugin}Vst3OutputParamTest PRIVATE ${CMAKE_DL_LIBS})
        add_dependencies(${_dusk_op_plugin}Vst3OutputParamTest ${_dusk_op_plugin}-vst3)

        add_executable(${_dusk_op_plugin}ClapOutputParamTest
            "${DUSK_SHARED_DAF_DIR}/tests/DafClapOutputParamTest.cpp")
        target_include_directories(${_dusk_op_plugin}ClapOutputParamTest PRIVATE "${DAF_PATH}/daf/src")
        target_compile_features(${_dusk_op_plugin}ClapOutputParamTest PRIVATE cxx_std_17)
        target_link_libraries(${_dusk_op_plugin}ClapOutputParamTest PRIVATE ${CMAKE_DL_LIBS})
        add_dependencies(${_dusk_op_plugin}ClapOutputParamTest ${_dusk_op_plugin}-clap)

        # $<TARGET_FILE:...> is the loadable binary itself, so the harnesses
        # never have to reconstruct Contents/<arch>-linux/ and keep working on
        # architectures no table here would list.
        # Any extra arguments are --set specifications, forwarded to both
        # harnesses. A dynamics plugin at its default settings does not process
        # anything, so its gain-reduction meters correctly report nothing, and a
        # run that only feeds noise cannot tell that apart from meters that do
        # not work. Naming a control to move first is what makes those meters
        # testable; the name is used rather than an index because the same
        # parameter has different ids in each format.
        set(_dusk_op_arm "")
        foreach(_dusk_op_spec ${ARGN})
            list(APPEND _dusk_op_arm "--set" "${_dusk_op_spec}")
        endforeach()

        add_test(NAME ${_dusk_op_plugin}Vst3OutputParams
                 COMMAND ${_dusk_op_plugin}Vst3OutputParamTest
                         "$<TARGET_FILE:${_dusk_op_plugin}-vst3>" 100 256 ${_dusk_op_arm})
        add_test(NAME ${_dusk_op_plugin}ClapOutputParams
                 COMMAND ${_dusk_op_plugin}ClapOutputParamTest
                         "$<TARGET_FILE:${_dusk_op_plugin}-clap>" 100 256 ${_dusk_op_arm})

        # If this plugin arms anything, guard the parsing that arming depends
        # on. A misread specification arms the wrong control or none at all, the
        # meters then correctly report nothing, and the failure blames them
        # rather than the typo. Uses the first armed parameter's name, split off
        # its value.
        if(_dusk_op_arm)
            # ARGN is substituted textually in a macro rather than being a
            # variable, so it has to be copied into a real list first.
            set(_dusk_op_specs ${ARGN})
            list(GET _dusk_op_specs 0 _dusk_op_first_spec)
            string(REGEX REPLACE "=[^=]*$" "" _dusk_op_first_name "${_dusk_op_first_spec}")
            add_test(NAME ${_dusk_op_plugin}Vst3ArmSpecs
                     COMMAND bash "${DUSK_SHARED_DAF_DIR}/tests/daf_arm_spec_cases.sh"
                             "$<TARGET_FILE:${_dusk_op_plugin}Vst3OutputParamTest>"
                             "$<TARGET_FILE:${_dusk_op_plugin}-vst3>" "${_dusk_op_first_name}")
            add_test(NAME ${_dusk_op_plugin}ClapArmSpecs
                     COMMAND bash "${DUSK_SHARED_DAF_DIR}/tests/daf_arm_spec_cases.sh"
                             "$<TARGET_FILE:${_dusk_op_plugin}ClapOutputParamTest>"
                             "$<TARGET_FILE:${_dusk_op_plugin}-clap>" "${_dusk_op_first_name}")
        endif()
    endif()
endmacro()

# ---------------------------------------------------------------------------------------------------------------------
# UI drag guard (dusk-audio/plugins#233 follow-up)
#
# Opens the plugin's real editor from the built .clap and drives it with
# synthetic X input, asserting that a drag moves a parameter and keeps moving it
# across a focus change. This is the gate that would have caught the DAF-Widgets
# focus regression, which shipped through four releases because every other gate
# we run is blind to the editor: pluginval runs --skip-gui-tests, clap-validator
# never touches the UI, and the output-parameter harnesses open no window.
#
# Linux only, and that is not a temporary limitation to fix later: the harness
# needs XTest to synthesise input the way real hardware does. macOS would need a
# different injection path (CGEvent) and Windows another (SendInput). One
# platform exercising the shared ImGui backend is enough to catch a regression in
# it, since the backend is the same code everywhere.
#
# Needs a running X server, so ctest must be invoked under xvfb-run in CI. The
# harness fails loudly with that instruction when DISPLAY is unset rather than
# skipping, because a silent skip is exactly how a gate rots.
#
# Same macro-not-function reasoning as dusk_daf_add_output_param_tests above.
macro(dusk_daf_add_ui_drag_test _dusk_ui_plugin _dusk_ui_knob_x _dusk_ui_knob_y)
    if(NOT CMAKE_CROSSCOMPILING AND NOT WIN32 AND NOT APPLE)
        if(NOT TARGET ${_dusk_ui_plugin}-clap)
            message(FATAL_ERROR
                "dusk_daf_add_ui_drag_test(${_dusk_ui_plugin}): no target ${_dusk_ui_plugin}-clap. "
                "Call this after daf_add_plugin, with the plugin base name, and with clap in TARGETS.")
        endif()

        find_package(X11 REQUIRED)
        if(NOT X11_XTest_LIB)
            message(FATAL_ERROR
                "dusk_daf_add_ui_drag_test(${_dusk_ui_plugin}): XTest not found. "
                "Install libxtst-dev; without it the editor cannot be driven and the guard would be dead.")
        endif()

        enable_testing()

        add_executable(${_dusk_ui_plugin}UiDragTest
            "${DUSK_SHARED_DAF_DIR}/tests/DafClapUiDragTest.cpp")
        target_include_directories(${_dusk_ui_plugin}UiDragTest PRIVATE "${DAF_PATH}/daf/src")
        target_compile_features(${_dusk_ui_plugin}UiDragTest PRIVATE cxx_std_17)
        target_link_libraries(${_dusk_ui_plugin}UiDragTest PRIVATE
            ${CMAKE_DL_LIBS} ${X11_X11_LIB} ${X11_XTest_LIB})
        add_dependencies(${_dusk_ui_plugin}UiDragTest ${_dusk_ui_plugin}-clap)

        # The knob coordinate is per plugin and deliberately explicit: see the
        # header comment in DafClapUiDragTest.cpp for why the harness is aimed
        # rather than left to hunt for something clickable.
        add_test(NAME ${_dusk_ui_plugin}UiDrag
                 COMMAND ${_dusk_ui_plugin}UiDragTest "$<TARGET_FILE:${_dusk_ui_plugin}-clap>"
                         ${_dusk_ui_knob_x} ${_dusk_ui_knob_y})
        # The editor is opened, swept over a grid and dragged twice; well under
        # this on a normal machine, but a loaded CI runner is slower and a hang
        # must fail rather than block the job forever.
        set_tests_properties(${_dusk_ui_plugin}UiDrag PROPERTIES TIMEOUT 300)
    endif()
endmacro()

# ---------------------------------------------------------------------------------------------------------------------
# Editor size-contract guard
#
# Asserts that the aspect ratio the editor advertises is the one it is actually
# drawn to, and (where a toggle coordinate is given) that changing the design size
# renotifies the host BEFORE asking it to resize, and that the size returns
# exactly across toggles.
#
# Both halves shipped broken and neither was catchable by any other gate: 4K EQ 2
# advertised 560x373 against a 960x640 design, and DAF only ever called
# clap_host_gui->resize_hints_changed() at UI creation, so a host kept enforcing
# a stale ratio. See the header comment in DafClapResizeTest.cpp.
#
# The aspect half needs no interaction, so call this for EVERY plugin. Pass the
# coordinates of a control that changes the design size only where one exists.
#
# Same platform limits and macro-not-function reasoning as the guards above.
macro(dusk_daf_add_resize_test _dusk_rs_plugin)
    if(NOT CMAKE_CROSSCOMPILING AND NOT WIN32 AND NOT APPLE)
        if(NOT TARGET ${_dusk_rs_plugin}-clap)
            message(FATAL_ERROR
                "dusk_daf_add_resize_test(${_dusk_rs_plugin}): no target ${_dusk_rs_plugin}-clap. "
                "Call this after daf_add_plugin, with the plugin base name, and with clap in TARGETS.")
        endif()

        find_package(X11 REQUIRED)
        if(NOT X11_XTest_LIB)
            message(FATAL_ERROR
                "dusk_daf_add_resize_test(${_dusk_rs_plugin}): XTest not found. Install libxtst-dev.")
        endif()

        enable_testing()

        add_executable(${_dusk_rs_plugin}ResizeTest
            "${DUSK_SHARED_DAF_DIR}/tests/DafClapResizeTest.cpp")
        target_include_directories(${_dusk_rs_plugin}ResizeTest PRIVATE "${DAF_PATH}/daf/src")
        target_compile_features(${_dusk_rs_plugin}ResizeTest PRIVATE cxx_std_17)
        target_link_libraries(${_dusk_rs_plugin}ResizeTest PRIVATE
            ${CMAKE_DL_LIBS} ${X11_X11_LIB} ${X11_XTest_LIB})
        add_dependencies(${_dusk_rs_plugin}ResizeTest ${_dusk_rs_plugin}-clap)

        add_test(NAME ${_dusk_rs_plugin}Resize
                 COMMAND ${_dusk_rs_plugin}ResizeTest "$<TARGET_FILE:${_dusk_rs_plugin}-clap>" ${ARGN})
        set_tests_properties(${_dusk_rs_plugin}Resize PROPERTIES TIMEOUT 300)
    endif()
endmacro()

# ---------------------------------------------------------------------------------------------------------------------
# CLAP factory-preset guard
#
# DAF publishes a plugin's programs to CLAP hosts through the preset-discovery
# factory and loads them through the preset-load extension. clap-validator's own
# preset-discovery tests deadlock on any plugin that does (a validator bug, see
# .github/scripts/daf_clap_validate.py, which skips them), so this harness is what
# covers that path: it crawls the factory, loads every preset through the plugin's
# own .clap, and processes audio after each load. See DafClapPresetsTest.cpp.
#
# Call this for EVERY plugin with DAF_PLUGIN_WANT_PROGRAMS. Inert against a DAF
# that predates CLAP factory presets (DUSK_DAF_HAS_CLAP_PRESETS below is false), so
# the guard can land before the DAF pin that turns the feature on. Same platform
# limits and macro-not-function reasoning as the guards above.
#
# DUSK_DAF_HAS_CLAP_PRESETS is the one check of it: DAF's own CLAP headers carry
# both preset-discovery and preset-load. Any plugin test that loads presets through
# CLAP takes it as a compile definition (DuskVerb's MIX LOCK contract does) rather
# than testing with __has_include, which would also find a CLAP SDK on a system
# include path while DAF has neither header, and that SDK's headers then collide
# with DAF's vendored copies.
if(EXISTS "${DAF_PATH}/daf/src/clap/factory/preset-discovery.h"
   AND EXISTS "${DAF_PATH}/daf/src/clap/ext/preset-load.h")
    set(DUSK_DAF_HAS_CLAP_PRESETS TRUE)
else()
    set(DUSK_DAF_HAS_CLAP_PRESETS FALSE)
endif()

macro(dusk_daf_add_clap_preset_test _dusk_cp_plugin)
    if(NOT CMAKE_CROSSCOMPILING AND NOT WIN32)
        if(NOT TARGET ${_dusk_cp_plugin}-clap)
            message(FATAL_ERROR
                "dusk_daf_add_clap_preset_test(${_dusk_cp_plugin}): no target ${_dusk_cp_plugin}-clap. "
                "Call this after daf_add_plugin, with the plugin base name, and with clap in TARGETS.")
        endif()
    endif()

    if(CMAKE_CROSSCOMPILING OR WIN32)
        message(STATUS "CLAP preset test skipped for ${_dusk_cp_plugin} (unsupported platform)")
    elseif(NOT DUSK_DAF_HAS_CLAP_PRESETS)
        message(STATUS "CLAP preset test skipped for ${_dusk_cp_plugin} (this DAF has no CLAP factory presets)")
    else()
        enable_testing()

        add_executable(${_dusk_cp_plugin}ClapPresetsTest
            "${DUSK_SHARED_DAF_DIR}/tests/DafClapPresetsTest.cpp")
        target_include_directories(${_dusk_cp_plugin}ClapPresetsTest PRIVATE "${DAF_PATH}/daf/src")
        target_compile_features(${_dusk_cp_plugin}ClapPresetsTest PRIVATE cxx_std_17)
        target_link_libraries(${_dusk_cp_plugin}ClapPresetsTest PRIVATE ${CMAKE_DL_LIBS})
        add_dependencies(${_dusk_cp_plugin}ClapPresetsTest ${_dusk_cp_plugin}-clap)

        add_test(NAME ${_dusk_cp_plugin}ClapPresets
                 COMMAND ${_dusk_cp_plugin}ClapPresetsTest "$<TARGET_FILE:${_dusk_cp_plugin}-clap>")
        # Runs in well under a second. The path it guards is the one the validator
        # deadlocks in, and CI's ctest sets no --timeout, so a hang must fail rather
        # than stall the job.
        set_tests_properties(${_dusk_cp_plugin}ClapPresets PROPERTIES TIMEOUT 120)
    endif()
endmacro()
