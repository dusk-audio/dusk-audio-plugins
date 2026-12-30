#!/usr/bin/env bash
# Copyright (C) 2026 Dusk Audio — GNU GPL v3.0 or later (see repository LICENSE).
#
# The macOS check of a pull request, on the maintainer's Mac instead of GitHub's, which
# are often taken for so long that GitHub cancels the job.
#
#   scripts/mac-check.sh --report        after a push: check HEAD, tell GitHub
#   scripts/mac-check.sh                 the same check of HEAD, without telling GitHub
#   scripts/mac-check.sh ring-out        only these plugins (keys in .github/daf-plugins.json)
#   scripts/mac-check.sh all             every plugin
#   scripts/mac-check.sh --clean         remove what the checks keep on the Mac
#
#   --host USER@HOST   default marc@macbook-air.local, or $DUSK_MAC_HOST
#   --fresh            build from nothing instead of on top of the last run's trees
#
# Without a plugin it takes those that the commits since main changed, the way
# daf-build.yml does. Each gets what that workflow's macOS job does for a release
# (.github/scripts/daf_macos.sh, then auval). --report sends the result to the commit as
# the status in STATUS below, which a pull request shows with its checks.
#
# It runs the commit's code on the Mac: read a pull request from anybody else first. For
# the same reason the Mac is no self-hosted runner. The repository is public, and any
# pull request could then run code there.
set -euo pipefail

STATUS="macOS (build, tests, auval)"
REPO_SLUG="dusk-audio/dusk-audio-plugins"
HOST="${DUSK_MAC_HOST:-marc@macbook-air.local}"
NODE_ROOT=".cache/dusk-plugins-check"

die() { echo "error: $*" >&2; exit 1; }

REPORT=0 FRESH=0 CLEAN=0 PLUGINS=()
while (($#)); do
    case "$1" in
    --report) REPORT=1 ;;
    --fresh) FRESH=1 ;;
    --clean) CLEAN=1 ;;
    --host) HOST="${2:?--host needs user@host}"; shift ;;
    -h | --help) sed -n '3,/^set -/{/^set -/d;s/^# \{0,1\}//;p}' "$0"; exit ;;
    -*) die "unknown option $1" ;;
    *) PLUGINS+=("$1") ;;
    esac
    shift
done

# resolve_daf_ref.sh takes these over .github/daf-ref on a developer's machine. The status
# must speak for the DAF revision that a release builds with, as on GitHub.
if ((REPORT)) && [[ -n "${DAF_REF:-}${DAF_URL:-}" ]]; then
    die "--report checks the DAF revision in .github/daf-ref; unset DAF_REF and DAF_URL"
fi

cd "$(dirname "${BASH_SOURCE[0]}")/.."
for tool in git ssh jq python3 flock; do
    command -v "$tool" >/dev/null || die "$tool is not installed"
done

SSH=(ssh -o BatchMode=yes -o ConnectTimeout=15 -o ServerAliveInterval=15 -o ServerAliveCountMax=4
    -o ControlMaster=no -o ControlPath=none)
node() { "${SSH[@]}" "$HOST" "$@"; }

# Dusk Studio's scripts/regress.sh uses the same Mac and this lock file. Its tests are
# timed, so one run at a time, whichever repository it is for. ssh inherits the lock.
if [[ -n "${DUSK_REGRESS_LOCK_DIR:-}" ]]; then
    lock_dir="$DUSK_REGRESS_LOCK_DIR"
elif [[ -d "/run/user/$(id -u)" ]]; then
    lock_dir="/run/user/$(id -u)/dusk-regress"
else
    lock_dir="/tmp/dusk-regress-$(id -u)"
fi
[[ -d "$lock_dir" ]] || mkdir -m 700 "$lock_dir"
[[ -O "$lock_dir" && ! -L "$lock_dir" ]] || die "$lock_dir is not this user's own folder"
exec 9>>"$lock_dir/mac.lock"
if ! flock -x -n 9; then
    echo "Another run has the Mac. Waiting for it, up to two hours."
    flock -x -w 7200 9 || die "the Mac is still taken"
fi

# shellcheck disable=SC2016  # expands on the Mac
node_idle='pid="$(cat pid 2>/dev/null)" && ps -o command= -p "$pid" | grep -q mac-check-node && { echo "error: a check is running on the Mac (pid $pid)" >&2; exit 1; }'

if ((CLEAN)); then
    ((REPORT == 0 && FRESH == 0 && ${#PLUGINS[@]} == 0)) || die "--clean goes alone"
    node "cd $NODE_ROOT 2>/dev/null || { echo 'nothing to remove'; exit 0; }
        $node_idle
        [ -z \"\$(ls -A au-backup 2>/dev/null)\" ] || { echo 'error: ~/$NODE_ROOT/au-backup holds AUs of yours that a run did not put back; the next check does that' >&2; exit 1; }
        du -sh . | cut -f1 && cd && rm -rf ~/$NODE_ROOT && echo 'removed ~/$NODE_ROOT'"
    exit
fi

SHA="$(git rev-parse HEAD)"
if ((REPORT)); then
    command -v gh >/dev/null || die "gh is not installed"
    # A status speaks for every plugin the change touches, so it may not cover fewer.
    ((${#PLUGINS[@]} == 0)) || [[ "${PLUGINS[*]}" == all ]] || die "--report takes no plugins, or all"
    [[ -z "$(git status --porcelain)" ]] || die "GitHub gets the result of the commit, and these changes are not in it"
    gh api --silent "repos/$REPO_SLUG/commits/$SHA" 2>/dev/null || die "GitHub does not have ${SHA:0:9}; push it first"
elif [[ -n "$(git status --porcelain)" ]]; then
    echo "note: this checks ${SHA:0:9}, without the changes that are not committed"
fi

case "${PLUGINS[*]:-}" in
"")
    git fetch -q origin main
    rows="$(python3 .github/scripts/select_daf_plugins.py --changed "$(git merge-base origin/main "$SHA")" "$SHA" 2>/dev/null)"
    ;;
all) rows="$(python3 .github/scripts/select_daf_plugins.py --all)" ;;
*) rows="$(python3 .github/scripts/select_daf_plugins.py --key "${PLUGINS[@]}")" ;;
esac
mapfile -t specs < <(jq -r '.[] | [.base, .dir, .au, .au_type // "aufx"] | join("|")' <<<"$rows")
DAF_SHA="$(.github/scripts/resolve_daf_ref.sh)"
[[ -z "${DAF_REF:-}${DAF_URL:-}" ]] ||
    echo "note: DAF_REF or DAF_URL is set, so this checks with DAF ${DAF_SHA:0:9}, not with the revision in .github/daf-ref"
# The registry and the DAF revision above came from the files here, not from the commit.
[[ "$(git rev-parse HEAD)" == "$SHA" ]] || die "this checkout moved away from ${SHA:0:9} meanwhile; start again"

REPORTED=1   # 0 while GitHub shows this check as going on
report() {
    ((REPORT)) || return 0
    gh api --silent -X POST "repos/$REPO_SLUG/statuses/$SHA" \
        -f state="$1" -f context="$STATUS" -f description="${2:0:140}" || return 1
    if [[ "$1" == pending ]]; then REPORTED=0; else REPORTED=1; fi
}

if ((${#specs[@]} == 0)); then
    echo "No plugin in .github/daf-plugins.json changed since main. Name some, or say all."
    report success "Nothing to check: no plugin in .github/daf-plugins.json changed"
    exit
fi

LOGS="build/mac-check/${SHA:0:12}"
WORK="$(mktemp -d)"
CONNECTION=""
# After a run that did not end by itself: its Mac side stops when it notices that the
# connection is gone and puts the installed AUs back. If it was killed outright, a run
# without plugins does that.
settle() {
    node "cd $NODE_ROOT || exit 1
        for _ in \$(seq 60); do
            pid=\"\$(cat pid 2>/dev/null)\" && ps -o command= -p \"\$pid\" | grep -q mac-check-node || break
            sleep 1
        done
        [ -z \"\$(ls -A au-backup 2>/dev/null)\" ] || bash repo/scripts/mac-check-node.sh" ||
        echo "warning: could not make sure that the run on the Mac stopped and put its installed AUs back; the next run does" >&2
}
finish() {
    local rc=$?
    trap '' HUP INT TERM
    trap - EXIT
    if [[ -n "$CONNECTION" ]]; then
        kill "$CONNECTION" 2>/dev/null || true
        wait "$CONNECTION" 2>/dev/null || true
        echo "Stopping the run on the Mac."
        settle
    fi
    rm -rf "$WORK"
    ((REPORTED)) || report error "The check stopped before its end" || true
    exit "$rc"
}
trap finish EXIT
trap 'exit 130' HUP INT TERM

echo "Checking ${SHA:0:9} on $HOST: $(jq -r 'map(.base) | join(", ")' <<<"$rows")"
node "mkdir -p $NODE_ROOT && cd $NODE_ROOT || exit 1
    $node_idle
    [ -d repo/.git ] || git init -q repo
    git -C repo config receive.shallowUpdate true   # this clone may be a shallow one
    [ -d DAF/.git ] || git clone -q https://github.com/dusk-audio/DAF.git DAF"
report pending "Running on the Mac"
GIT_SSH_COMMAND="${SSH[*]}" git push -q --force "$HOST:$NODE_ROOT/repo" "$SHA:refs/heads/mac-check"
node "cd $NODE_ROOT &&
    git -C repo -c advice.detachedHead=false checkout -q --force --detach $SHA && git -C repo clean -qffd $( ((FRESH)) && echo -x) &&
    { git -C DAF cat-file -e '$DAF_SHA^{commit}' 2>/dev/null || git -C DAF fetch -q origin $DAF_SHA; } &&
    git -C DAF checkout -q --force --detach $DAF_SHA &&
    repo/.github/scripts/verify_daf_checkout.sh DAF $DAF_SHA &&
    { [ -f repo/scripts/mac-check-node.sh ] || { echo 'error: this commit is older than the Mac check; merge main into it first' >&2; exit 1; }; }"

# The Mac's side reads this pipe to notice that the connection is gone. Nothing is written.
mkfifo "$WORK/leash"
exec 8<>"$WORK/leash"
started=$SECONDS
"${SSH[@]}" "$HOST" "cd $NODE_ROOT/repo && exec bash scripts/mac-check-node.sh $SHA $(printf "'%s' " "${specs[@]}")" <&8 &
CONNECTION=$!
rc=0
wait "$CONNECTION" || rc=$?
CONNECTION=""

rm -rf "$LOGS"
mkdir -p "$LOGS"
# 0 and 1 are the ends the Mac's side chooses: all passed, or some did not.
((rc <= 1)) || settle
node "tar -C $NODE_ROOT/run/logs -cf - ." | tar -C "$LOGS" -xf - || die "could not fetch the logs from the Mac"
echo "Logs: $LOGS. On the Mac: ~/$NODE_ROOT, $(node "du -sh $NODE_ROOT | cut -f1" | tr -d ' ') of build trees for the next run (--clean removes them)."

touch "$LOGS/results.tsv"
minutes=$(((SECONDS - started + 59) / 60))
finished="$(wc -l <"$LOGS/results.tsv")"
failed="$(awk -F'\t' '$2 != "ok" { printf "%s%s (%s)", sep, $1, $2; sep = ", " }' "$LOGS/results.tsv")"
not_run="$(awk -F'\t' '$4 != "" { printf "%s%s %s", sep, $1, $4; sep = ", " }' "$LOGS/results.tsv")"
if [[ -n "$failed" ]]; then
    report failure "Failed: $failed"
    die "failed: $failed"
elif ((rc != 0 || finished != ${#specs[@]})); then
    die "the run on the Mac ended early (exit $rc), after $finished of ${#specs[@]} plugins"
fi
summary="Passed: $finished of ${#specs[@]} plugins, $minutes min${not_run:+. Not run: $not_run}"
report success "$summary"
echo "$summary"
