#!/usr/bin/env python3
"""Exercise the DAF scheduler with temporary tests, including an injected failure."""
import json
import os
from pathlib import Path
import subprocess
import tempfile

SHARED = Path(__file__).resolve().parents[1] / "plugins/shared-daf"


def check(directory):
    (directory / "CMakeLists.txt").write_text("""
cmake_minimum_required(VERSION 3.19)
project(Schedule CXX)
include("${SHARED}/cmake/DuskDafTests.cmake")
enable_testing()
add_executable(probe probe.cpp)
target_include_directories(probe PRIVATE "${SHARED}/tests")
target_compile_features(probe PRIVATE cxx_std_17)
dusk_daf_test_groups(Core probe 2)
dusk_daf_test_groups(Parity probe 2 ARGS --report LABEL report-only)
add_test(NAME FutureHost COMMAND probe)
""")
    (directory / "probe.cpp").write_text("""
#include "DuskTestGroups.hpp"
#include <cstdlib>
#include <cstring>
int main(int argc, char** argv) {
    if (argc > 1 && std::strcmp(argv[1], "--report") == 0) {
        std::puts("report");
        --argc;
        ++argv;
    }
    return DuskTests::runGroups(argc, argv, {
        [] { std::puts("first"); },
        [] { std::puts("second"); if (std::getenv("PROBE_FAIL")) std::exit(1); }
    }) ? 0 : 2;
}
""")

    def run(*args):
        return subprocess.check_output(args, cwd=directory, text=True)

    run("cmake", "-S", ".", "-B", ".", f"-DSHARED={SHARED}", "-DDUSK_DAF_PARALLEL_TESTS=ON")
    run("cmake", "--build", ".", "--config", "Release")
    ctest = ["ctest", "-C", "Release"]
    observed = []
    for test in json.loads(run(*ctest, "--show-only=json-v1"))["tests"]:
        properties = {p["name"]: p["value"] for p in test["properties"]}
        observed.append((test["name"], properties.get("RUN_SERIAL", False),
                         properties.get("LABELS", []), run(*test["command"]).splitlines()))
    expected = [
        ("Core.1", False, [], ["first"]),
        ("Core.2", False, [], ["second"]),
        ("Parity.1", False, ["report-only"], ["report", "first"]),
        ("Parity.2", False, ["report-only"], ["report", "second"]),
        ("FutureHost", True, [], ["first", "second"]),
    ]
    if sorted(observed) != sorted(expected):
        raise SystemExit(f"Wrong schedule or coverage: {observed}")

    gate = ctest + ["--parallel", "2", "--no-tests=error", "-R", "^Core"]
    broken = subprocess.run(gate, cwd=directory, env=dict(os.environ, PROBE_FAIL="1"),
                            text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    if not broken.returncode or "Core.2 (Failed)" not in broken.stdout:
        raise SystemExit(f"Second group failure was lost: {broken.stdout}")
    print("Caught injected Core.2 failure. Restored run follows.")
    print(run(*gate))


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as scratch:
        check(Path(scratch))
