#!/bin/bash
# macOS registers Objective-C classes process-wide. Check definitions only,
# including local symbols, so imports shared by all four formats are harmless.
set -euo pipefail

for binary in "$@"; do
    archs=$(lipo -archs "$binary")
    for arch in $archs; do
        nm -arch "$arch" -Uj "$binary" |
            awk -v arch="$arch" -v binary="$binary" '
                /^_OBJC_CLASS_\$_/ {
                    if (/^_OBJC_CLASS_\$_DGL_/) dgl++
                    print arch, $0, binary
                }
                END {
                    if (!dgl) {
                        print "No DGL classes in", binary, arch > "/dev/stderr"
                        exit 1
                    }
                }'
    done
done | awk '
    {
        key = $1 SUBSEP $2
        if (key in seen) {
            print "Duplicate class:", seen[key], "and", $0 > "/dev/stderr"
            failed = 1
        }
        seen[key] = $0
    }
    END { exit failed || !NR }'
