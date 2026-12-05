# Spectrum Analyzer framework-free core and its gates (GH #184, migration plan
# steps 1 and 2). Needs only a C++17 toolchain: no JUCE, no DAF. Standalone:
#   cmake -S plugins/spectrum-analyzer/core -B build-core
#   cmake --build build-core && ctest --test-dir build-core --output-on-failure
# A shell build may add_subdirectory() it instead. The JUCE plugin build keeps
# its own copies of the golden and ring executables and does not include this.
cmake_minimum_required(VERSION 3.15)
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    project(SpectrumAnalyzerCore LANGUAGES CXX)
    if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
        set(CMAKE_BUILD_TYPE Release)
    endif()
endif()

set(SPECTRUM_SHARED_DSP "${CMAKE_CURRENT_SOURCE_DIR}/../../shared-daf/dsp")
find_package(Threads REQUIRED)

# FFTProcessor reaches shared-daf/dsp/DuskFft.hpp by relative include.
add_library(SpectrumAnalyzerCore STATIC FFTProcessor.cpp LUFSMeter.cpp)
target_compile_features(SpectrumAnalyzerCore PUBLIC cxx_std_17)
target_include_directories(SpectrumAnalyzerCore PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
set_target_properties(SpectrumAnalyzerCore PROPERTIES POSITION_INDEPENDENT_CODE ON)

# Capture -> worker -> snapshot (step 2): the audio-side capture, the worker
# that owns the analysis, and the snapshot a UI reads. Reaches
# shared-daf/dsp/DuskSeqLock.hpp and DuskDenormals.hpp by relative include.
add_library(SpectrumAnalyzerRuntime STATIC SpectrumAnalysis.cpp SpectrumAnalyzerRuntime.cpp)
target_link_libraries(SpectrumAnalyzerRuntime PUBLIC SpectrumAnalyzerCore Threads::Threads)
set_target_properties(SpectrumAnalyzerRuntime PROPERTIES POSITION_INDEPENDENT_CODE ON)

if(NOT CMAKE_CROSSCOMPILING)
    enable_testing()

    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
        set(SPECTRUM_TEST_WARNINGS -Wall -Wextra)
    elseif(MSVC)
        set(SPECTRUM_TEST_WARNINGS /W4)
    endif()

    # Existing golden calibration suite (meters and FFT at 44.1/48/96 kHz).
    add_executable(SpectrumCoreGoldenTest tests/test_meters_golden.cpp)
    target_link_libraries(SpectrumCoreGoldenTest PRIVATE SpectrumAnalyzerCore)
    add_test(NAME SpectrumCoreGolden COMMAND SpectrumCoreGoldenTest)

    # Existing SpectrumRing writer/reader stress: 10 s, fails on a torn read.
    add_executable(SpectrumCoreRingStressTest tests/ring_tsan.cpp)
    target_link_libraries(SpectrumCoreRingStressTest PRIVATE Threads::Threads)
    add_test(NAME SpectrumCoreRingStress COMMAND SpectrumCoreRingStressTest)
    set_tests_properties(SpectrumCoreRingStress PROPERTIES TIMEOUT 60)

    # Descriptor table against the plan's frozen table and the JUCE adapter's
    # declarations, both parsed from source.
    add_executable(SpectrumCoreParamsTest tests/test_params_contract.cpp)
    target_link_libraries(SpectrumCoreParamsTest PRIVATE SpectrumAnalyzerCore)
    target_compile_options(SpectrumCoreParamsTest PRIVATE ${SPECTRUM_TEST_WARNINGS})
    add_test(NAME SpectrumCoreParams COMMAND SpectrumCoreParamsTest
        "${CMAKE_CURRENT_SOURCE_DIR}/../docs/DAF_MIGRATION.md"
        "${CMAKE_CURRENT_SOURCE_DIR}/../Source/PluginProcessor.h"
        "${CMAKE_CURRENT_SOURCE_DIR}/../Source/PluginProcessor.cpp")

    # Prepare/reset/re-prepare behaviour, frozen meter readings and spectrum
    # digest, display laws, loudness gates, the gated-history cap, and the
    # tripwire on the adapter bodies the test transcribes.
    add_executable(SpectrumCoreCaptureTest tests/test_core_capture.cpp tests/CaptureStimulus.cpp)
    target_include_directories(SpectrumCoreCaptureTest PRIVATE "${SPECTRUM_SHARED_DSP}")
    target_link_libraries(SpectrumCoreCaptureTest PRIVATE SpectrumAnalyzerCore)
    target_compile_options(SpectrumCoreCaptureTest PRIVATE ${SPECTRUM_TEST_WARNINGS})
    # The stimulus must be bit-identical in every build, including one that
    # contracts the analyzer under test, so its translation unit never fuses
    # multiply-add (MSVC's default /fp:precise does not contract).
    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
        set_source_files_properties(tests/CaptureStimulus.cpp PROPERTIES COMPILE_OPTIONS "-ffp-contract=off")
    endif()
    add_test(NAME SpectrumCoreCapture COMMAND SpectrumCoreCaptureTest
        "${CMAKE_CURRENT_SOURCE_DIR}/../Source/PluginProcessor.cpp")
    set_tests_properties(SpectrumCoreCapture PROPERTIES TIMEOUT 300)

    # The runtime (step 2). Unit: passthrough, audio side free of allocation,
    # locks and analysis, lifecycle generations, bounded capture, explicit gaps,
    # controls, resets, snapshot coherence. Equivalence: bit-identical to the
    # core as the JUCE adapter drives it, every block of the step-1 programme.
    # Stress: every thread at once, with exact per-session accounting.
    set(SPECTRUM_ADAPTER_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/../Source/PluginProcessor.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/../Source/PluginProcessor.h")

    add_executable(SpectrumCoreRuntimeTest tests/test_runtime.cpp tests/CaptureStimulus.cpp)
    target_link_libraries(SpectrumCoreRuntimeTest PRIVATE SpectrumAnalyzerRuntime)
    target_compile_options(SpectrumCoreRuntimeTest PRIVATE ${SPECTRUM_TEST_WARNINGS})
    add_test(NAME SpectrumCoreRuntime COMMAND SpectrumCoreRuntimeTest)
    set_tests_properties(SpectrumCoreRuntime PROPERTIES TIMEOUT 120)

    add_executable(SpectrumCoreRuntimeEquivalenceTest tests/test_runtime_equivalence.cpp tests/CaptureStimulus.cpp)
    target_link_libraries(SpectrumCoreRuntimeEquivalenceTest PRIVATE SpectrumAnalyzerRuntime)
    target_compile_options(SpectrumCoreRuntimeEquivalenceTest PRIVATE ${SPECTRUM_TEST_WARNINGS})
    add_test(NAME SpectrumCoreRuntimeEquivalence COMMAND SpectrumCoreRuntimeEquivalenceTest ${SPECTRUM_ADAPTER_SOURCES})
    set_tests_properties(SpectrumCoreRuntimeEquivalence PROPERTIES TIMEOUT 300)

    add_executable(SpectrumCoreRuntimeStressTest tests/test_runtime_stress.cpp)
    target_link_libraries(SpectrumCoreRuntimeStressTest PRIVATE SpectrumAnalyzerRuntime)
    target_compile_options(SpectrumCoreRuntimeStressTest PRIVATE ${SPECTRUM_TEST_WARNINGS})
    add_test(NAME SpectrumCoreRuntimeStress COMMAND SpectrumCoreRuntimeStressTest 4)
    set_tests_properties(SpectrumCoreRuntimeStress PROPERTIES TIMEOUT 120)

    #==========================================================================
    # Sanitizer runs (opt-in). Every translation unit of a sanitized test is
    # built from source with the sanitizer, the analysers included.
    set(SPECTRUM_RUNTIME_TEST_SOURCES FFTProcessor.cpp LUFSMeter.cpp SpectrumAnalysis.cpp
        SpectrumAnalyzerRuntime.cpp tests/CaptureStimulus.cpp)

    # spectrum_sanitized_test(<ctest name> <flags> <environment> <test source> [args...])
    function(spectrum_sanitized_test name flags environment source)
        add_executable(${name}Test ${source} ${SPECTRUM_RUNTIME_TEST_SOURCES})
        target_include_directories(${name}Test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
        target_compile_features(${name}Test PRIVATE cxx_std_17)
        target_compile_options(${name}Test PRIVATE ${flags} -O1 -g -fno-omit-frame-pointer)
        target_link_options(${name}Test PRIVATE ${flags})
        target_link_libraries(${name}Test PRIVATE Threads::Threads)
        add_test(NAME ${name} COMMAND ${name}Test ${ARGN})
        set_tests_properties(${name} PROPERTIES TIMEOUT 600 ENVIRONMENT "${environment}")
    endfunction()

    # ThreadSanitizer: the ring harness (step 1) and the runtime tests. The ring
    # run checks the ring's index atomicity, not the ordering of its sample
    # copies: on Apple clang 21 TSan does not see the ring's memcpy (a ring with
    # relaxed publishes passes; element-wise copies and non-atomic indices are
    # reported), and on GCC 11.4 aarch64 a relaxed ring also passes, cause not
    # established. The runtime's own synchronization (record queue, lifecycle,
    # controls, requests, worker lock, snapshot SeqLock) is atomics and a mutex,
    # which TSan does see; its sample copies go through the same ring, so the
    # stress test checks their content separately. TSan exits non-zero on any
    # report, independently of a test's own verdict. On aarch64 Linux, GCC 11's
    # libtsan re-executes itself with ASLR off through personality(), which the
    # default container seccomp profile refuses.
    option(SPECTRUM_CORE_TSAN "Also build and register ThreadSanitizer runs of the ring and runtime tests" OFF)
    if(SPECTRUM_CORE_TSAN)
        if(NOT CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
            message(FATAL_ERROR "SPECTRUM_CORE_TSAN needs Clang or GCC (-fsanitize=thread)")
        endif()
        add_executable(SpectrumCoreRingTsanTest tests/ring_tsan.cpp)
        target_compile_options(SpectrumCoreRingTsanTest PRIVATE -fsanitize=thread -O1 -g)
        target_link_options(SpectrumCoreRingTsanTest PRIVATE -fsanitize=thread)
        target_link_libraries(SpectrumCoreRingTsanTest PRIVATE Threads::Threads)
        add_test(NAME SpectrumCoreRingTsan COMMAND SpectrumCoreRingTsanTest)
        set_tests_properties(SpectrumCoreRingTsan PROPERTIES TIMEOUT 120
            ENVIRONMENT "TSAN_OPTIONS=halt_on_error=1")

        set(SPECTRUM_TSAN_ENV "TSAN_OPTIONS=halt_on_error=1:second_deadlock_stack=1")
        spectrum_sanitized_test(SpectrumCoreRuntimeTsan -fsanitize=thread "${SPECTRUM_TSAN_ENV}" tests/test_runtime.cpp)
        spectrum_sanitized_test(SpectrumCoreRuntimeEquivalenceTsan -fsanitize=thread "${SPECTRUM_TSAN_ENV}"
            tests/test_runtime_equivalence.cpp ${SPECTRUM_ADAPTER_SOURCES} --only 48000)
        spectrum_sanitized_test(SpectrumCoreRuntimeStressTsan -fsanitize=thread "${SPECTRUM_TSAN_ENV}"
            tests/test_runtime_stress.cpp 4)
    endif()

    # AddressSanitizer with UndefinedBehaviorSanitizer (any finding aborts).
    option(SPECTRUM_CORE_ASAN "Also build and register AddressSanitizer/UBSan runs of the runtime tests" OFF)
    if(SPECTRUM_CORE_ASAN)
        if(NOT CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
            message(FATAL_ERROR "SPECTRUM_CORE_ASAN needs Clang or GCC (-fsanitize=address,undefined)")
        endif()
        set(SPECTRUM_ASAN_FLAGS "-fsanitize=address,undefined;-fno-sanitize-recover=undefined")
        # GCC 11 cannot evaluate SpectrumAnalyzerParams.hpp's constexpr
        # pointer-against-null comparisons under UBSan's three null checks, so
        # its builds leave those out; a null dereference still faults, and ASan
        # reports it.
        if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
            list(APPEND SPECTRUM_ASAN_FLAGS "-fno-sanitize=null,nonnull-attribute,returns-nonnull-attribute")
        endif()
        set(SPECTRUM_ASAN_ENV "UBSAN_OPTIONS=print_stacktrace=1")
        spectrum_sanitized_test(SpectrumCoreRuntimeAsan "${SPECTRUM_ASAN_FLAGS}" "${SPECTRUM_ASAN_ENV}" tests/test_runtime.cpp)
        spectrum_sanitized_test(SpectrumCoreRuntimeEquivalenceAsan "${SPECTRUM_ASAN_FLAGS}" "${SPECTRUM_ASAN_ENV}"
            tests/test_runtime_equivalence.cpp ${SPECTRUM_ADAPTER_SOURCES} --only 48000)
        spectrum_sanitized_test(SpectrumCoreRuntimeStressAsan "${SPECTRUM_ASAN_FLAGS}" "${SPECTRUM_ASAN_ENV}"
            tests/test_runtime_stress.cpp 4)
    endif()

    #==========================================================================
    # Failure controls: each guarded behaviour of the runtime, broken on
    # purpose. A control copies the runtime sources, plants one defect by exact
    # text replacement (configuration fails unless the text occurs exactly once,
    # so a refactor cannot quietly retire a control), builds the test that guards
    # the behaviour against the copy, and passes only when that test prints the
    # [FAIL] line (or sanitizer report) it is meant to.
    option(SPECTRUM_CORE_FAILURE_CONTROLS "Build and run the runtime's failure controls" ON)
    if(SPECTRUM_CORE_FAILURE_CONTROLS)
        set(SPECTRUM_RUNTIME_FILES SpectrumAnalysis.hpp SpectrumAnalysis.cpp SpectrumAnalyzerRuntime.hpp
            SpectrumAnalyzerRuntime.cpp SpectrumCapture.hpp SpectrumSnapshot.hpp)
        # Re-plant every defect whenever a runtime source changes.
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${SPECTRUM_RUNTIME_FILES})

        # spectrum_failure_control(<name> FILE <runtime file> EDITS <find var> <replace var> [...]
        #     TEST <test source> EXPECT <regex var> [ARGS <args...>] [FLAGS <sanitizer flags...>]
        #     [ENVIRONMENT <var=value...>])
        # Variables, not values, carry the source text and the regex, so that
        # bracket arguments keep their semicolons and backslashes intact.
        function(spectrum_failure_control name)
            cmake_parse_arguments(FC "" "FILE;TEST;EXPECT" "EDITS;ARGS;FLAGS;ENVIRONMENT" ${ARGN})
            set(dir "${CMAKE_CURRENT_BINARY_DIR}/failure-controls/${name}")
            foreach(source IN LISTS SPECTRUM_RUNTIME_FILES)
                file(READ "${CMAKE_CURRENT_SOURCE_DIR}/${source}" text)
                if(source STREQUAL FC_FILE)
                    set(edits ${FC_EDITS})
                    while(edits)
                        list(POP_FRONT edits find_var replace_var)
                        string(FIND "${text}" "${${find_var}}" first)
                        string(FIND "${text}" "${${find_var}}" last REVERSE)
                        if(first EQUAL -1 OR NOT first EQUAL last)
                            message(FATAL_ERROR "failure control ${name}: ${find_var} must occur exactly once in ${source}")
                        endif()
                        string(REPLACE "${${find_var}}" "${${replace_var}}" text "${text}")
                    endwhile()
                endif()
                file(WRITE "${dir}/staging/${source}" "${text}")
                configure_file("${dir}/staging/${source}" "${dir}/${source}" COPYONLY)
            endforeach()

            set(target SpectrumFailureControl_${name})
            add_executable(${target} "${dir}/SpectrumAnalysis.cpp" "${dir}/SpectrumAnalyzerRuntime.cpp"
                ${FC_TEST} tests/CaptureStimulus.cpp)
            # The planted copies shadow the real runtime headers.
            target_include_directories(${target} BEFORE PRIVATE "${dir}")
            if(FC_FLAGS)
                target_sources(${target} PRIVATE FFTProcessor.cpp LUFSMeter.cpp)
                target_include_directories(${target} PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
                target_compile_features(${target} PRIVATE cxx_std_17)
                target_compile_options(${target} PRIVATE ${FC_FLAGS} -O1 -g -fno-omit-frame-pointer)
                target_link_options(${target} PRIVATE ${FC_FLAGS})
                target_link_libraries(${target} PRIVATE Threads::Threads)
            else()
                target_link_libraries(${target} PRIVATE SpectrumAnalyzerCore Threads::Threads)
            endif()
            add_test(NAME SpectrumCoreFailureControl.${name} COMMAND ${target} ${FC_ARGS})
            set_tests_properties(SpectrumCoreFailureControl.${name} PROPERTIES
                PASS_REGULAR_EXPRESSION "${${FC_EXPECT}}" TIMEOUT 300 ENVIRONMENT "${FC_ENVIRONMENT}")
        endfunction()

        #----------------------------------------------------------------------
        # capture() writes into the caller's audio.
        set(fc_write_find [==[
                left_.write(left + offset, count);
]==])
        set(fc_write_replace [==[
                left_.write(left + offset, count);
                const_cast<float*>(left)[offset] *= 0.5f;
]==])
        set(fc_write_expect [=[\[FAIL\] \[passthrough\] stored blocks]=])
        spectrum_failure_control(audio-writes FILE SpectrumCapture.hpp EDITS fc_write_find fc_write_replace
            TEST tests/test_runtime.cpp ARGS --only passthrough EXPECT fc_write_expect)

        # capture() allocates (a temporary copy of the block).
        set(fc_alloc_find [==[
                right_.write(right + offset, count);
]==])
        set(fc_alloc_replace [==[
                right_.write(std::vector<float>(right + offset, right + offset + count).data(), count);
]==])
        set(fc_alloc_expect [=[\[FAIL\] \[allocation\] capture\(\)]=])
        spectrum_failure_control(audio-allocates FILE SpectrumCapture.hpp EDITS fc_alloc_find fc_alloc_replace
            TEST tests/test_runtime.cpp ARGS --only allocation EXPECT fc_alloc_expect)

        # capture() takes the worker's lock.
        set(fc_capture_find [==[
        return capture_.capture(left, right, numFrames);
]==])
        set(fc_lock_replace [==[
        const std::lock_guard<std::mutex> lock(workerMutex_);
        return capture_.capture(left, right, numFrames);
]==])
        set(fc_lock_expect [=[\[FAIL\] \[no-lock\] audio thread]=])
        spectrum_failure_control(audio-locks FILE SpectrumAnalyzerRuntime.hpp EDITS fc_capture_find fc_lock_replace
            TEST tests/test_runtime.cpp ARGS --only no-lock EXPECT fc_lock_expect)

        # capture() analyses on the audio thread (the legacy shape).
        set(fc_analyse_replace [==[
        analysis_.processBlock(left, right, numFrames);
        return capture_.capture(left, right, numFrames);
]==])
        set(fc_analyse_expect [=[\[FAIL\] \[no-analysis\] 250 captured blocks]=])
        spectrum_failure_control(audio-analyses FILE SpectrumAnalyzerRuntime.hpp EDITS fc_capture_find fc_analyse_replace
            TEST tests/test_runtime.cpp ARGS --only no-analysis EXPECT fc_analyse_expect)

        # The capture stores blocks without checking for room.
        set(fc_bound_find [==[
            if (fits)
]==])
        set(fc_bound_replace [==[
            if (fits || numFrames > 0)
]==])
        set(fc_bound_expect [=[\[FAIL\] \[overflow\]]=])
        spectrum_failure_control(capture-unbounded FILE SpectrumCapture.hpp EDITS fc_bound_find fc_bound_replace
            TEST tests/test_runtime.cpp ARGS --only overflow EXPECT fc_bound_expect)

        # The audio thread keeps its clock across a new generation.
        set(fc_clock_find [==[
            audioWord_ = word;
            clock_ = 0;
]==])
        set(fc_clock_replace [==[
            audioWord_ = word;
]==])
        set(fc_clock_expect [=[\[FAIL\] \[lifecycle\] prepared again after 10 blocks]=])
        spectrum_failure_control(clock-kept FILE SpectrumCapture.hpp EDITS fc_clock_find fc_clock_replace
            TEST tests/test_runtime.cpp ARGS --only lifecycle EXPECT fc_clock_expect)

        # The worker analyses audio of a generation it has left.
        set(fc_stale_find [==[
        if (record.generation != adopted_.generation)
]==])
        set(fc_stale_replace [==[
        if (record.generation != adopted_.generation && false)
]==])
        set(fc_stale_expect [=[\[FAIL\] \[lifecycle\] 100 blocks of a replaced]=])
        spectrum_failure_control(stale-generation FILE SpectrumAnalyzerRuntime.cpp EDITS fc_stale_find fc_stale_replace
            TEST tests/test_runtime.cpp ARGS --only lifecycle EXPECT fc_stale_expect)

        # The worker passes over a gap silently.
        set(fc_gap_find [==[
    if (gap > 0)
]==])
        set(fc_gap_replace [==[
    if (gap > 0 && false)
]==])
        set(fc_gap_expect [=[\[FAIL\] \[gaps\] the next stored block reveals the gap]=])
        spectrum_failure_control(gap-hidden FILE SpectrumAnalyzerRuntime.cpp EDITS fc_gap_find fc_gap_replace
            TEST tests/test_runtime.cpp ARGS --only gaps EXPECT fc_gap_expect)
        set(fc_gap_stress_expect [=[\[FAIL\] \[stress 8192-frame queue, audio flat out\] [0-9]+ sessions accounted]=])
        spectrum_failure_control(gap-hidden-stress FILE SpectrumAnalyzerRuntime.cpp EDITS fc_gap_find fc_gap_replace
            TEST tests/test_runtime_stress.cpp ARGS 2 EXPECT fc_gap_stress_expect)

        # Discrete controls are not snapped at entry.
        set(fc_snap_find [==[
        v = std::round(v);   // snap discrete values at entry
]==])
        set(fc_snap_replace [==[
        static_cast<void>(v);   // snap discrete values at entry
]==])
        set(fc_snap_expect [=[\[FAIL\] \[controls\] channel mode 1.6]=])
        spectrum_failure_control(controls-unsnapped FILE SpectrumAnalyzerRuntime.cpp EDITS fc_snap_find fc_snap_replace
            TEST tests/test_runtime.cpp ARGS --only controls EXPECT fc_snap_expect)

        # Reset requests are never carried out.
        set(fc_reset_find [==[
    if (integrated != integratedResetsApplied_)
]==])
        set(fc_reset_replace [==[
    if (integrated != integratedResetsApplied_ && false)
]==])
        set(fc_reset_expect [=[\[FAIL\] \[resets\] after the pass]=])
        spectrum_failure_control(reset-ignored FILE SpectrumAnalyzerRuntime.cpp EDITS fc_reset_find fc_reset_replace
            TEST tests/test_runtime.cpp ARGS --only resets EXPECT fc_reset_expect)

        # snapshot() reads the live analysers instead of the publication.
        set(fc_live_find [==[
    bool snapshot(AnalyzerSnapshot& out) const noexcept { return published_.load(out); }
]==])
        set(fc_live_replace [==[
    bool snapshot(AnalyzerSnapshot& out) const noexcept
    {
        published_.load(out);
        analysis_.read(out);
        out.digest = snapshotDigest(out);
        return true;
    }
]==])
        set(fc_live_expect [=[\[FAIL\] \[snapshot\] snapshot\(\) still returns the last publication]=])
        spectrum_failure_control(ui-reads-live FILE SpectrumAnalyzerRuntime.hpp EDITS fc_live_find fc_live_replace
            TEST tests/test_runtime.cpp ARGS --only snapshot EXPECT fc_live_expect)

        # snapshot() copies the worker's staging object without the SeqLock.
        set(fc_torn_replace [==[
    bool snapshot(AnalyzerSnapshot& out) const noexcept
    {
        std::memcpy(static_cast<void*>(&out), &staging_, sizeof out);
        return true;
    }
]==])
        set(fc_torn_expect [=[\[FAIL\] \[stress default queue, paced audio\] .*torn or corrupt \(digest\)]=])
        spectrum_failure_control(ui-reads-torn FILE SpectrumAnalyzerRuntime.hpp EDITS fc_live_find fc_torn_replace
            TEST tests/test_runtime_stress.cpp ARGS 2 EXPECT fc_torn_expect)

        # Equivalence: the worker splits each host block in two (the per-call
        # readings: correlation smoothing, K-System peak hold, output peak).
        set(fc_split_find [==[
    analysis_.processBlock(scratchL_.data(), scratchR_.data(), record.frames);
]==])
        set(fc_split_replace [==[
    const int half = record.frames / 2;
    if (half > 0)
        analysis_.processBlock(scratchL_.data(), scratchR_.data(), half);
    analysis_.processBlock(scratchL_.data() + half, scratchR_.data() + half, record.frames - half);
]==])
        set(fc_split_expect [=[\[FAIL\] \[equivalence sr=48000 A\]]=])
        spectrum_failure_control(block-split FILE SpectrumAnalyzerRuntime.cpp EDITS fc_split_find fc_split_replace
            TEST tests/test_runtime_equivalence.cpp ARGS ${SPECTRUM_ADAPTER_SOURCES} --only 48000 EXPECT fc_split_expect)

        # Equivalence: display ticks at 60 Hz of stream time instead of 30.
        set(fc_tick_find [==[
        return static_cast<double>(tick) * sampleRate_ <= static_cast<double>(clock_) * 30.0;
]==])
        set(fc_tick_replace [==[
        return static_cast<double>(tick) * sampleRate_ <= static_cast<double>(clock_) * 60.0;
]==])
        set(fc_tick_expect [=[\[FAIL\] \[equivalence sr=48000 A\]]=])
        spectrum_failure_control(tick-rate FILE SpectrumAnalysis.cpp EDITS fc_tick_find fc_tick_replace
            TEST tests/test_runtime_equivalence.cpp ARGS ${SPECTRUM_ADAPTER_SOURCES} --only 48000 EXPECT fc_tick_expect)

        # A pass carries out control changes, or reset requests, only after
        # the audio it drains: blocks captured after a change miss it.
        set(fc_requests_find [==[
    changed = applyControlsLocked() || changed;
    changed = applyResetsLocked() || changed;
]==])
        set(fc_controls_late_replace [==[
    changed = applyResetsLocked() || changed;
]==])
        set(fc_resets_late_replace [==[
    changed = applyControlsLocked() || changed;
]==])
        set(fc_publish_find [==[
    if (changed)
        publishLocked();
    return more;
]==])
        set(fc_controls_late_replace2 [==[
    changed = applyControlsLocked() || changed;
    if (changed)
        publishLocked();
    return more;
]==])
        set(fc_resets_late_replace2 [==[
    changed = applyResetsLocked() || changed;
    if (changed)
        publishLocked();
    return more;
]==])
        set(fc_controls_late_expect [=[\[FAIL\] \[controls\] the 100 blocks captured after the change]=])
        spectrum_failure_control(controls-late FILE SpectrumAnalyzerRuntime.cpp
            EDITS fc_requests_find fc_controls_late_replace fc_publish_find fc_controls_late_replace2
            TEST tests/test_runtime.cpp ARGS --only controls EXPECT fc_controls_late_expect)
        set(fc_resets_late_expect [=[\[FAIL\] \[resets\] the 100 blocks captured after a request]=])
        spectrum_failure_control(resets-late FILE SpectrumAnalyzerRuntime.cpp
            EDITS fc_requests_find fc_resets_late_replace fc_publish_find fc_resets_late_replace2
            TEST tests/test_runtime.cpp ARGS --only resets EXPECT fc_resets_late_expect)

        # The sanitizers see a defect of the kind they exist for. The TSan
        # control reads the live analysers' fields (plain loads TSan
        # instruments), not a memcpy, which Apple clang's TSan does not see.
        # abort_on_error=0: a report ends the process with an exit code, not
        # SIGABRT, which CTest counts as a failure whatever the output says.
        if(SPECTRUM_CORE_TSAN)
            set(fc_tsan_expect [=[WARNING: ThreadSanitizer: data race]=])
            spectrum_failure_control(tsan-ui-reads-live FILE SpectrumAnalyzerRuntime.hpp EDITS fc_live_find fc_live_replace
                TEST tests/test_runtime_stress.cpp ARGS 2 EXPECT fc_tsan_expect FLAGS -fsanitize=thread
                ENVIRONMENT "TSAN_OPTIONS=halt_on_error=1:abort_on_error=0")
        endif()
        if(SPECTRUM_CORE_ASAN)
            set(fc_scratch_find [==[
      scratchL_(static_cast<std::size_t>(capture_.maxRecordFrames())),
]==])
            set(fc_scratch_replace [==[
      scratchL_(static_cast<std::size_t>(capture_.maxRecordFrames() - 1)),
]==])
            set(fc_asan_expect [=[AddressSanitizer: heap-buffer-overflow]=])
            spectrum_failure_control(asan-scratch-short FILE SpectrumAnalyzerRuntime.cpp EDITS fc_scratch_find fc_scratch_replace
                TEST tests/test_runtime.cpp ARGS --only overflow EXPECT fc_asan_expect FLAGS ${SPECTRUM_ASAN_FLAGS}
                ENVIRONMENT "ASAN_OPTIONS=abort_on_error=0")
        endif()
    endif()
endif()
