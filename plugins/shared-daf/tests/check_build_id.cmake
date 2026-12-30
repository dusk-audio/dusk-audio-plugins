# Copyright (C) 2026 Dusk Audio — GNU GPL v3.0 or later (see repository LICENSE).
# Fails unless every built plugin holds its version with the build behind it, as DuskBuildId.h has it:
#   cmake -DHEADER=.../DuskBuildId.h -DVERSION=1.0.0 "-DBINARIES=a;b" -P check_build_id.cmake

file(STRINGS "${HEADER}" suffix REGEX "^#define DUSK_BUILD_SUFFIX ")
string(REGEX REPLACE "^#define DUSK_BUILD_SUFFIX \"(.*)\"$" "\\1" suffix "${suffix}")
# The run may give the revisions in full: each has to begin with the one that is shown.
if(NOT "$ENV{DUSK_BUILD_ID}" STREQUAL "")
    string(REGEX REPLACE "^ \\((.*)\\)$" "\\1" shown "${suffix}")
    string(REPLACE "+" "[+]" shown "${shown}")
    string(REPLACE "." "[0-9a-f]*[.]" shown "${shown}")
    if(shown STREQUAL "" OR NOT "$ENV{DUSK_BUILD_ID}" MATCHES "^${shown}[0-9a-f]*$")
        message(FATAL_ERROR "built as \"${VERSION}${suffix}\", but this run is $ENV{DUSK_BUILD_ID}")
    endif()
endif()
if(suffix STREQUAL "")
    message(STATUS "NOT RUN: these sources have no revision to name")
    return()
endif()
string(REGEX REPLACE "([().+])" "[\\1]" pattern "${VERSION}${suffix}")
foreach(binary IN LISTS BINARIES)
    file(STRINGS "${binary}" found REGEX "${pattern}")
    if(NOT found)
        message(FATAL_ERROR "${binary} does not name itself ${VERSION}${suffix}")
    endif()
    message(STATUS "${binary}: ${VERSION}${suffix}")
endforeach()
