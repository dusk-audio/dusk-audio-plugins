# Copyright (C) 2026 Dusk Audio — GNU GPL v3.0 or later (see repository LICENSE).
#
# Writes the header a plugin names its exact build by, "1.0.0 (7525a45b.ed518bbd)": eight
# digits each of this repository's revision and of the framework's. The version alone does
# not say which build a report is about (#551). dusk_daf_add_build_id() runs this at build
# time, so that a commit made after configuring counts.
#
#   cmake -DOUTPUT=HEADER -DSOURCE_DIR=DIR -DDAF_DIR=DIR -P DuskBuildId.cmake
#
# "+" after a revision marks files under that folder that differ from it. CI gives both
# revisions in the environment variable DUSK_BUILD_ID instead (daf-build.yml): its
# containers get no repository to ask, and it patches the framework for Windows. With
# neither, as in a source archive, the header is empty and the plugin shows its version alone.

function(revision_of dir result)
    set(${result} "" PARENT_SCOPE)
    if(NOT GIT_EXECUTABLE)
        return()
    endif()
    execute_process(COMMAND "${GIT_EXECUTABLE}" -C "${dir}" rev-parse HEAD
        OUTPUT_VARIABLE revision ERROR_QUIET RESULT_VARIABLE failed OUTPUT_STRIP_TRAILING_WHITESPACE)
    if(failed)
        return()
    endif()
    string(SUBSTRING "${revision}" 0 8 revision)
    # Without the index lock, which another git command may be waiting for.
    execute_process(COMMAND "${GIT_EXECUTABLE}" --no-optional-locks -C "${dir}"
            status --porcelain --untracked-files=no -- .
        OUTPUT_VARIABLE changes ERROR_QUIET)
    if(changes)
        string(APPEND revision "+")
    endif()
    set(${result} "${revision}" PARENT_SCOPE)
endfunction()

set(id "$ENV{DUSK_BUILD_ID}")
if(id STREQUAL "")
    find_program(GIT_EXECUTABLE git)
    revision_of("${SOURCE_DIR}" id)
    revision_of("${DAF_DIR}" framework)
    if(NOT id STREQUAL "" AND NOT framework STREQUAL "")
        string(APPEND id ".${framework}")
    endif()
elseif(NOT id MATCHES "^[0-9A-Za-z.+-]+$")
    message(FATAL_ERROR "DUSK_BUILD_ID is \"${id}\": only letters, digits and . + - fit into it")
else()
    set(digit "[0-9a-f]")
    string(REGEX REPLACE "(${digit}${digit}${digit}${digit}${digit}${digit}${digit}${digit})${digit}+" "\\1" id "${id}")
endif()
if(NOT id STREQUAL "")
    set(id " (${id})")
endif()

set(header "// Written by DuskBuildId.cmake at build time. Lives in the build tree: do not edit, do not commit.
#pragma once
#define DUSK_BUILD_SUFFIX \"${id}\"
")
# Only when it changed: what includes it is compiled again whenever this is written.
set(present "")
if(EXISTS "${OUTPUT}")
    file(READ "${OUTPUT}" present)
endif()
if(NOT present STREQUAL header)
    file(WRITE "${OUTPUT}" "${header}")
endif()
