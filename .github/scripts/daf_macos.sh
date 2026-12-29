#!/usr/bin/env bash
# Copyright (C) 2026 Dusk Audio — GNU GPL v3.0 or later (see repository LICENSE).
#
# The macOS steps of one DAF plugin: a universal build, its tests, the checks of the
# binaries and an ad-hoc signature.
#
#   daf_macos.sh configure|build|test|verify|sign PLUGIN_DIR PLUGIN_KEY
#
# daf-build.yml runs the steps for a release, scripts/mac-check-node.sh for a pull
# request, so a pull request is tested the way the release is built. `configure` needs
# DAF_PATH, the DAF checkout. macOS ships bash 3.2: nothing newer may be used here.
set -euo pipefail

step="${1:?usage: daf_macos.sh STEP PLUGIN_DIR PLUGIN_KEY}"
dir="${2:?daf_macos.sh: no plugin directory}"
key="${3:?daf_macos.sh: no plugin key}"
cd "$(dirname "${BASH_SOURCE[0]}")/../../$dir"

jobs="$(sysctl -n hw.ncpu)"
bin="build/bin/$key"

case "$step" in
configure)
    cmake -B build -G Ninja \
        -DCMAKE_BUILD_TYPE=Release \
        -DDUSK_DAF_INSTALL_LOCAL=OFF \
        -DDUSK_DAF_PARALLEL_TESTS=ON \
        -DCMAKE_OSX_ARCHITECTURES="arm64;x86_64" \
        -DCMAKE_OSX_DEPLOYMENT_TARGET="10.15" \
        -DDAF_PATH="${DAF_PATH:?daf_macos.sh: set DAF_PATH to the DAF checkout}"
    ;;

build)
    cmake --build build --config Release -j"$jobs" --target "$key-au" "$key-vst3" "$key-clap" "$key-lv2"
    if [ ! -d "$bin.component" ]; then
        echo "::error::No .component was built"
        find build -maxdepth 3 -type d
        exit 1
    fi
    plutil -p "$bin.component/Contents/Info.plist"
    ;;

test)
    case "$key" in
    chord-analyzer-* | duskverb-2)
        cmake --build build --config Release -j"$jobs"
        ctest --test-dir build -C Release --parallel 4 --no-tests=error --output-on-failure
        ;;
    multi-comp-2)
        cmake --build build --config Release -j"$jobs"
        ctest --test-dir build -C Release --parallel 4 -LE report-only --no-tests=error --output-on-failure
        # The Intel half of the universal binaries has to restore a session too. GitHub's
        # Macs have Rosetta; on another Mac without it the check says what it left out.
        if [ "${GITHUB_ACTIONS:-}" != true ] && ! arch -x86_64 /usr/bin/true 2>/dev/null; then
            echo "NOT RUN: x86_64 session restore (this Mac has no Rosetta)"
            exit 0
        fi
        for format in au clap vst3; do
            extension="$format"
            if [ "$format" = au ]; then extension=component; fi
            arch -x86_64 build/MultiCompSessionRestoreTest "--$format" "$PWD/$bin.$extension/Contents/MacOS/$key"
        done
        ;;
    tapemachine-2)
        # The AU half of the session recall test (tests/TapeMachineSessionRecallTest.cpp).
        # The Linux jobs' ctest gate runs its CLAP and VST3 halves, and only macOS
        # builds the AU, so nothing else would run this one.
        cmake --build build --config Release -j"$jobs" --target TapeMachine2SessionRecallTest
        ctest --test-dir build -C Release -R '^TapeMachine2SessionRecallAu$' --no-tests=error --output-on-failure
        ;;
    *)
        echo "$key: its tests run in the Linux and Windows jobs"
        ;;
    esac
    ;;

verify)
    for binary in \
        "$bin.component/Contents/MacOS/$key" \
        "$bin.vst3/Contents/MacOS/$key" \
        "$bin.clap/Contents/MacOS/$key" \
        "$bin.lv2/$key.dylib"
    do
        archs="$(lipo -archs "$binary")"
        targets="$(vtool -show-build "$binary")"
        echo "$binary: $archs"
        for arch in arm64 x86_64; do
            grep -qw "$arch" <<<"$archs" || { echo "::error::$binary has no $arch code"; exit 1; }
        done
        grep -q "minos 10.15" <<<"$targets" || { echo "::error::$binary does not target macOS 10.15"; exit 1; }
    done
    ;;

sign)
    # Without an Apple identity, bundles carry only the linker's ad-hoc Mach-O signature
    # (no resource seal) and `codesign --verify` fails. A full ad-hoc bundle signature
    # (identity "-") is free, needs no Apple account, satisfies Apple Silicon's signature
    # requirement, and lets auval and hosts load the bundles on end-user machines.
    # Gatekeeper's download-quarantine prompt still applies; only notarization removes it.
    # The packaged bundles are described as ad-hoc signed, so both signing and
    # verification gate artifact publication.
    for bundle in "$bin.component" "$bin.vst3" "$bin.clap"; do
        codesign --force --deep --sign - "$bundle"
        codesign --verify --deep --strict --verbose=2 "$bundle"
    done
    for dylib in "$bin.lv2"/*.dylib; do
        codesign --force --sign - "$dylib"
        codesign --verify --strict --verbose=2 "$dylib"
    done
    ;;

*)
    echo "daf_macos.sh: unknown step '$step'" >&2
    exit 2
    ;;
esac
