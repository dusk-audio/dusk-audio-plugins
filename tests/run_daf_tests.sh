#!/usr/bin/env bash
# Build isolated Release trees and run every registered CTest, including reports.
set -euo pipefail
root=$(cd "$(dirname "$0")/.." && pwd)
cd "$root"
if [[ $# == 0 || $1 == --help ]]; then
    echo "Usage: $0 --all | PLUGIN_DIRECTORY [PLUGIN_DIRECTORY ...]"
    echo "Example: $0 multi-comp TapeMachine DuskVerb multi-q"
    exit 0
fi

if [[ $1 == --all && $# == 1 ]]; then
    set --
    for project in plugins/*/daf-plugin/CMakeLists.txt; do
        plugin=${project#plugins/}
        set -- "$@" "${plugin%%/*}"
    done
fi
for plugin in "$@"; do
    if [[ ! $plugin =~ ^[a-zA-Z0-9_-]+$ || ! -f plugins/$plugin/daf-plugin/CMakeLists.txt ]]; then
        echo "Unknown DAF plugin directory: $plugin" >&2
        exit 2
    fi
done

workers=${CTEST_PARALLEL_LEVEL:-4}
if [[ ! $workers =~ ^[1-9][0-9]*$ ]]; then
    echo "CTEST_PARALLEL_LEVEL must be a positive integer" >&2
    exit 2
fi
if command -v ccache >/dev/null; then
    export CMAKE_C_COMPILER_LAUNCHER=${CMAKE_C_COMPILER_LAUNCHER:-ccache}
    export CMAKE_CXX_COMPILER_LAUNCHER=${CMAKE_CXX_COMPILER_LAUNCHER:-ccache}
    export CCACHE_COMPILERCHECK=content CCACHE_NODIRECT=true
fi
if command -v ninja >/dev/null; then
    export CMAKE_GENERATOR=${CMAKE_GENERATOR:-Ninja}
fi

run_suite() {
    local src="plugins/$1/daf-plugin" build="${DUSK_TEST_BUILD_ROOT:-build-daf-tests}/$1"
    cmake -S "$src" -B "$build" -DCMAKE_BUILD_TYPE=Release -DDUSK_DAF_INSTALL_LOCAL=OFF \
        -DDUSK_DAF_PARALLEL_TESTS=ON ${DAF_PATH:+"-DDAF_PATH=$DAF_PATH"} || return 1
    cmake --build "$build" --config Release --parallel "${CMAKE_BUILD_PARALLEL_LEVEL:-8}" || return 1
    set -- ctest -C Release --parallel "$workers" --no-tests=error --output-on-failure
    if [[ $(uname -s) == Linux ]] && command -v xvfb-run >/dev/null; then
        set -- xvfb-run -a "$@"
    fi
    # Keep the caller in the repository root between suites.
    (cd "$build" && "$@")
}

# Never overlap host sessions across suites. Finish the remaining plugins even
# if an earlier suite failed (including a known report-only parity failure).
failures=()
for plugin in "$@"; do
    echo "=== $plugin ==="
    run_suite "$plugin" || failures+=("$plugin")
done
if (( ${#failures[@]} )); then
    echo "Unsuccessful suites: ${failures[*]}" >&2
    exit 1
fi
