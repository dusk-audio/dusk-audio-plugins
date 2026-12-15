# Copyright (C) 2026 Dusk Audio — GNU GPL v3.0 or later (see repository LICENSE).
# The default preserves existing CTest names and direct executable invocations.
option(DUSK_DAF_PARALLEL_TESTS "Split slow DSP tests and isolate all other CTests" OFF)

function(dusk_daf_parallel_tests)
    set_property(DIRECTORY APPEND PROPERTY DUSK_INDEPENDENT_TESTS ${ARGN})
endfunction()

# Count is checked by DuskTestGroups.hpp in every process. All groups inherit
# the original command-line mode and labels, including report-only.
function(dusk_daf_test_groups name target count)
    cmake_parse_arguments(GROUP "" "LABEL" "ARGS" ${ARGN})
    if(DUSK_DAF_PARALLEL_TESTS)
        set(tests "")
        foreach(i RANGE 1 ${count})
            add_test(NAME ${name}.${i} COMMAND ${target} ${GROUP_ARGS} --group=${i}/${count})
            list(APPEND tests ${name}.${i})
        endforeach()
        dusk_daf_parallel_tests(${tests})
    else()
        add_test(NAME ${name} COMMAND ${target} ${GROUP_ARGS})
        set(tests ${name})
    endif()
    if(GROUP_LABEL)
        set_tests_properties(${tests} PROPERTIES LABELS "${GROUP_LABEL}")
    endif()
endfunction()

# Called after the plugin registers its last test. Host sessions, X11 input,
# presets, timing probes and future tests get exclusive use by default.
function(_dusk_isolate_tests)
    get_property(independent DIRECTORY PROPERTY DUSK_INDEPENDENT_TESTS)
    get_property(registered DIRECTORY PROPERTY TESTS)
    foreach(name IN LISTS registered)
        if(NOT name IN_LIST independent)
            set_tests_properties("${name}" PROPERTIES RUN_SERIAL TRUE)
        endif()
    endforeach()
endfunction()

if(DUSK_DAF_PARALLEL_TESTS)
    if(CMAKE_VERSION VERSION_LESS 3.19)
        message(FATAL_ERROR "Parallel DAF tests require CMake 3.19 or later")
    endif()
    cmake_language(DEFER CALL _dusk_isolate_tests)
endif()
