#!/usr/bin/env bash
# Copyright (C) 2026 Dusk Audio — GNU GPL v3.0 or later (see repository LICENSE).
# Runs cmake/DuskBuildId.cmake on repositories made here: check_build_id.sh [CMAKE]
set -euo pipefail

cmake=${1:-cmake}
script=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)/cmake/DuskBuildId.cmake
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
# A repository above this one, or the run's own ID, would answer for the ones below.
export GIT_CEILING_DIRECTORIES="$work"
unset DUSK_BUILD_ID GIT_DIR GIT_WORK_TREE GIT_INDEX_FILE

fail=0
expect() { # expect NAME SUFFIX SOURCE_DIR DAF_DIR
    "$cmake" "-DOUTPUT=$work/out/Id.h" "-DSOURCE_DIR=$3" "-DDAF_DIR=$4" -P "$script"
    local line
    line=$(grep '^#define' "$work/out/Id.h")
    if [ "$line" = "#define DUSK_BUILD_SUFFIX \"$2\"" ]; then echo "PASS $1: $line"; else
        echo "FAIL $1: expected \"$2\", got: $line"; fail=1
    fi
}
commit() { git -C "$1" -c user.name=t -c user.email=t@t -c commit.gpgsign=false commit -qam "$2"; }
short() { git -C "$1" rev-parse HEAD | cut -c1-8; }

mkdir -p "$work/plain/plugins"
for repository in "$work/our tree" "$work/framework"; do
    git init -q "$repository"
    mkdir "$repository/plugins"
    echo one > "$repository/plugins/file"
    echo one > "$repository/notes"
    git -C "$repository" add .
    commit "$repository" "${repository##*/}"
done
ours="$work/our tree/plugins" framework="$work/framework"
a=$(short "$ours") b=$(short "$framework")

expect "both revisions" " ($a.$b)" "$ours" "$framework"
touch -t 200001010000 "$work/out/Id.h"
expect "the same build again" " ($a.$b)" "$ours" "$framework"
if [ "$work/out/Id.h" -nt "$work/plain" ]; then
    echo "FAIL the header was written again, so everything that includes it compiles again"; fail=1
fi
echo two > "$work/our tree/notes"
echo new > "$ours/untracked"
expect "a change outside the plugins, and a file git does not know" " ($a.$b)" "$ours" "$framework"
echo two > "$ours/file"
expect "a changed source" " ($a+.$b)" "$ours" "$framework"
echo two > "$framework/plugins/file"
expect "a changed framework too" " ($a+.$b+)" "$ours" "$framework"
commit "$work/our tree" second
a=$(short "$ours")
expect "a commit after the first build" " ($a.$b+)" "$ours" "$framework"
expect "a framework without a repository" " ($a)" "$ours" "$work/plain"
expect "sources without a repository" "" "$work/plain/plugins" "$framework"
DUSK_BUILD_ID=0123abcd.4567cdef expect "the ID the build was given" " (0123abcd.4567cdef)" "$ours" "$framework"
DUSK_BUILD_ID=0123abcdef0123456789abcdef0123456789abcd.4567cdef0123456789abcdef0123456789abcdef \
    expect "an ID of two full revisions" " (0123abcd.4567cdef)" "$ours" "$framework"
if DUSK_BUILD_ID='x"y' "$cmake" "-DOUTPUT=$work/out/Id.h" "-DSOURCE_DIR=$ours" "-DDAF_DIR=$framework" -P "$script" 2>/dev/null; then
    echo "FAIL an ID that breaks the header was taken"; fail=1
else
    echo "PASS an ID that would break the header is refused"
fi
exit "$fail"
