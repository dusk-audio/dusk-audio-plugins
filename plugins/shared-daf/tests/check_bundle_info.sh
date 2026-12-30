#!/usr/bin/env bash
# Copyright (C) 2026 Dusk Audio — GNU GPL v3.0 or later (see repository LICENSE).
# Which plugin and which release the macOS bundles say they are: what Finder and
# crash reports show (dusk_daf_bundle_info() for the VST3 and CLAP, DAF for the AU).
#
#   check_bundle_info.sh IDENTIFIER VERSION BUNDLE...
set -u

identifier=$1
version=$2
shift 2
failures=0

for bundle in "$@"; do
    case "$bundle" in
        *.component) expected=$identifier ;;
        *)           expected=$identifier.${bundle##*.} ;;
    esac
    for entry in "CFBundleIdentifier=$expected" "CFBundleShortVersionString=$version" "CFBundleVersion=$version"; do
        actual=$(/usr/libexec/PlistBuddy -c "Print :${entry%%=*}" "$bundle/Contents/Info.plist" 2>&1)
        if [ "$actual" != "${entry#*=}" ]; then
            echo "FAIL ${bundle##*/}: ${entry%%=*} is '$actual', expected '${entry#*=}'"
            failures=$((failures + 1))
        fi
    done
done

echo "bundle information: $# bundles, $failures failures"
[ $# -gt 0 ] && [ "$failures" -eq 0 ]
