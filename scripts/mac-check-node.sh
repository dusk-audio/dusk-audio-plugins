#!/usr/bin/env bash
# Copyright (C) 2026 Dusk Audio — GNU GPL v3.0 or later (see repository LICENSE).
#
# The part of scripts/mac-check.sh that runs on the Mac, from the checkout that script
# made there. Do not start it by hand.
#
#   mac-check-node.sh COMMIT 'KEY|PLUGIN_DIR|AU_SUBTYPE|AU_TYPE'...
#
# Without arguments it only puts back the AUs that a killed run left out of their place.
#
# Runs every step of each plugin and goes on after a failure. Writes logs/<key>.log and
# logs/results.tsv (key, "ok" or the step that failed, seconds, what was not run).
# Exits 0 when every plugin passed and 1 when one did not.
#
# Its stdin is the ssh connection and carries nothing: when that ends, so does the run.
# macOS ships bash 3.2: nothing newer may be used here.
set -uo pipefail

ROOT="$HOME/.cache/dusk-plugins-check"
RUN="$ROOT/run"
BACKUP="$ROOT/au-backup"
COMPONENTS="$HOME/Library/Audio/Plug-Ins/Components"
AUVAL_DEADLINE=600
export PATH="$HOME/bin:$PATH" DAF_PATH="$ROOT/DAF"
cd "$(dirname "${BASH_SOURCE[0]}")/.." || exit 1

# auval finds an AU by its code in the Components folder, where this Mac has the released
# plugins installed under the same codes. Each one makes room for the build under test and
# is put back afterwards. A backup is the installed bundle itself; "<bundle>.none" says
# that there was none. What a killed run left here, the next run puts back first.
swap_au_in() {
    local bundle="$1" name
    name="$(basename "$bundle")"
    mkdir -p "$COMPONENTS" "$BACKUP"
    if [ -d "/Library/Audio/Plug-Ins/Components/$name" ]; then
        echo "error: /Library/Audio/Plug-Ins/Components/$name would be tested instead of the build"
        return 1
    fi
    if [ -e "$COMPONENTS/$name" ] || [ -L "$COMPONENTS/$name" ]; then
        mv "$COMPONENTS/$name" "$BACKUP/$name" || return 1
    else
        touch "$BACKUP/$name.none" || return 1
    fi
    cp -R "$bundle" "$COMPONENTS/" || return 1
    # The registrar caches what it found.
    killall -9 AudioComponentRegistrar 2>/dev/null || true
}

restore_aus() {
    local kept name restored=0
    for kept in "$BACKUP"/*; do
        [ -e "$kept" ] || [ -L "$kept" ] || continue   # a relative link leads nowhere from here
        name="$(basename "$kept")"
        name="${name%.none}"
        rm -rf "${COMPONENTS:?}/$name"
        case "$kept" in
        *.none) rm -f "$kept" ;;
        *) mv "$kept" "$COMPONENTS/$name" ;;
        esac || { echo "error: could not put $COMPONENTS/$name back; it is in $BACKUP" >&2; return 1; }
        restored=1
    done
    if [ "$restored" = 1 ]; then killall -9 AudioComponentRegistrar 2>/dev/null || true; fi
}

# A process started over ssh sees no AU of the user's, so auval runs in the desktop
# session, inside a small app.
make_auval_app() {
    local contents="$RUN/auval.app/Contents"
    mkdir -p "$contents/MacOS"
    cat >"$contents/Info.plist" <<'PLIST'
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0"><dict>
<key>CFBundleIdentifier</key><string>com.duskaudio.mac-check.auval</string>
<key>CFBundleExecutable</key><string>auval-run</string>
<key>CFBundlePackageType</key><string>APPL</string>
<key>LSUIElement</key><true/>
</dict></plist>
PLIST
    cat >"$contents/MacOS/auval-run" <<'RUNNER'
#!/bin/bash
out="$1" type="$2" subtype="$3"
echo $$ >"$out/pid"
# The registrar needs a moment to notice a new component.
for _ in $(seq 30); do
    auval -a 2>/dev/null | grep -q "^$type $subtype Dusk" && break
    sleep 2
done
auval -v "$type" "$subtype" Dusk >"$out/auval.log" 2>&1
echo $? >"$out/rc.part" && mv "$out/rc.part" "$out/rc"
RUNNER
    chmod +x "$contents/MacOS/auval-run"
    codesign --force --sign - "$RUN/auval.app"
}

stop_auval() {
    local record pid
    for record in "$RUN"/auval/*/pid; do
        [ -f "$record" ] && [ ! -f "$(dirname "$record")/rc" ] || continue
        pid="$(cat "$record")"
        # The record can outlive its process, and the number then goes to another one.
        case "$(ps -o command= -p "$pid" 2>/dev/null)" in *auval-run*) ;; *) continue ;; esac
        pkill -P "$pid" 2>/dev/null
        kill "$pid" 2>/dev/null
    done
}

validate_au() {
    local key="$1" dir="$2" subtype="$3" type="$4" out="$RUN/auval/$1" waited=0 rc=1
    mkdir -p "$out"
    swap_au_in "$dir/build/bin/$key.component" || return 1
    open -n -a "$RUN/auval.app" --args "$out" "$type" "$subtype" || return 1
    while [ ! -f "$out/rc" ] && [ "$waited" -lt "$AUVAL_DEADLINE" ]; do
        sleep 1
        waited=$((waited + 1))
    done
    cat "$out/auval.log" 2>/dev/null
    if [ -f "$out/rc" ]; then
        rc="$(cat "$out/rc")"
    else
        echo "error: auval gave no result within $AUVAL_DEADLINE s"
        stop_auval
    fi
    restore_aus || return 1
    return "$rc"
}

CHILD=""
LEASH=""
cleanup() {
    local rc=$?
    trap '' HUP INT TERM
    trap - EXIT
    [ -z "$LEASH" ] || kill "$LEASH" 2>/dev/null
    # What is still running is in this process group: a cancelled build, caffeinate.
    if [ -n "$CHILD" ]; then
        kill -TERM 0
        wait "$CHILD" 2>/dev/null
    fi
    stop_auval
    restore_aus || rc=1
    rm -f "$ROOT/pid"
    exit "$rc"
}

# A killed run can leave its helper behind, which would later swap the AUs back under this
# run. scripts/mac-check.sh has made sure that the run itself, the group's leader, is gone.
stop_leftovers() {
    local group
    group="$(cat "$ROOT/pid" 2>/dev/null)" || return 0
    if ps -axo pgid=,command= | awk -v group="$group" '$1 == group && /mac-check-node/ { found = 1 } END { exit !found }'; then
        kill -KILL -- "-$group" 2>/dev/null
    fi
    stop_auval
}

stop_leftovers
echo $$ >"$ROOT/pid"
trap cleanup EXIT
trap 'exit 143' HUP INT TERM
restore_aus || exit 1
[ $# -gt 0 ] || exit 0

# scripts/mac-check.sh locks out other runs from its own machine only. One from another
# machine could change this checkout, and the result would be that of another commit.
COMMIT="$1"
shift
right_commit() {
    [ "$(git rev-parse HEAD)" = "$COMMIT" ] && return
    echo "error: another run changed the checkout on the Mac; this result does not count" >&2
    return 1
}
right_commit || exit 1

rm -rf "$RUN"
mkdir -p "$RUN/logs"
launchctl print "gui/$(id -u)" >/dev/null 2>&1 || {
    echo "error: nobody is logged in at this Mac's desktop, and auval needs that" >&2
    exit 1
}
make_auval_app >/dev/null 2>&1 || { echo "error: could not make the auval app" >&2; exit 1; }
exec 3<&0
{ read -r _ <&3; kill -TERM $$; } >/dev/null 2>&1 &
LEASH=$!
caffeinate -is -w $$ </dev/null >/dev/null 2>&1 &

failures=0
for plugin in "$@"; do
    IFS='|' read -r key dir subtype type <<<"$plugin"
    log="$RUN/logs/$key.log"
    started=$SECONDS
    result=ok
    for step in configure build test verify sign auval; do
        echo "=== $step" >>"$log"
        if [ "$step" = auval ]; then
            validate_au "$key" "$dir" "$subtype" "$type" >>"$log" 2>&1 </dev/null 3<&- &
        else
            .github/scripts/daf_macos.sh "$step" "$dir" "$key" >>"$log" 2>&1 </dev/null 3<&- &
        fi
        # wait, unlike a foreground command, lets a signal through at once.
        CHILD=$!
        wait "$CHILD" || result="$step"
        CHILD=""
        [ "$result" = ok ] || break
    done
    seconds=$((SECONDS - started))
    not_run="$(sed -n 's/^NOT RUN: //p' "$log" | paste -s -d ';' -)"
    printf '%s\t%s\t%s\t%s\n' "$key" "$result" "$seconds" "$not_run" >>"$RUN/logs/results.tsv"
    if [ "$result" = ok ]; then
        printf 'ok    %-24s %4d s\n' "$key" "$seconds"
    else
        failures=$((failures + 1))
        printf 'FAIL  %-24s %4d s   in: %s\n' "$key" "$seconds" "$result"
        # Compiler warnings can push the error itself far up.
        grep -nE '(^|[^[:alnum:]_-])(fatal )?error: |::error::|^FAILED: |\*\*\*(Failed|Timeout|Exception)|VALIDATION FAILED' "$log" |
            head -n 15 | cut -c1-300 | sed 's/^/      > /'
        tail -n 20 "$log" | cut -c1-300 | sed 's/^/      | /'
    fi
    [ -z "$not_run" ] || printf '      not run: %s\n' "$not_run"
done
right_commit && [ "$failures" = 0 ]
