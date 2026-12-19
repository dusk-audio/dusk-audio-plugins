#!/usr/bin/env bash
# Exercise both publication decisions offline, including the real archive verifier.
set -euo pipefail
root=$(cd "$(dirname "$0")/.." && pwd)
script=$root/.github/scripts/early_access.sh
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
export PATH="$work:$PATH" GITHUB_REPOSITORY=example/plugins WEBSITE_TOKEN=test GH_LOG="$work/log"
export FAKE_TAG=multi-comp-2-v1.0.0 FAKE_DAY=2000-01-01 FAKE_HEAD=aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa
export FAKE_REF=bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb
export FAKE_BRANCH="early-access/$FAKE_DAY" fixtures="$work/files"
mkdir "$fixtures"
PYTHONDONTWRITEBYTECODE=1 python3 - "$root" "$fixtures" <<'PY'
from pathlib import Path
import hashlib, sys, zipfile
sys.path.insert(0, sys.argv[1] + "/plugins/multi-comp/tests")
from check_release_archives import payloads
out = Path(sys.argv[2])
with (out / "SHA256SUMS").open("w") as sums:
    for platform in ("linux", "linux-arm64", "macos", "windows"):
        path = out / f"multi-comp-2-{platform}.zip"
        with zipfile.ZipFile(path, "w") as archive:
            for item in payloads(platform):
                archive.writestr(f"{path.stem}/{item}", b"content")
            archive.writestr(f"{path.stem}/multi-comp-2-manual.pdf", b"%PDF-approved")
        print(hashlib.sha256(path.read_bytes()).hexdigest(), path.name, file=sums)
PY
cat > "$work/gh" <<'EOF'
#!/usr/bin/env bash
set -eu
case "$1 $2" in
  "api repos/example/plugins/releases")
    printf '[%s]' "$listing" | jq -r "${!#}"
    exit "${list_result:-0}" ;;
  "api repos/example/plugins/git/ref/tags/$FAKE_TAG") echo "$FAKE_REF" ;;
  "release download")
    cp "$fixtures"/* "${!#}/"
    touch "$GH_LOG.downloaded"
    if [ "${corrupt:-}" = true ]; then echo bad >> "${!#}/multi-comp-2-linux.zip"; fi ;;
  "release edit") echo "publish $3" >> "$GH_LOG" ;;
  "api "*/branches) echo "$FAKE_BRANCH" ;;
  "api "*/git/ref/heads/*)
    if [ "${during:-}" = true ] && [ -e "$GH_LOG.downloaded" ]; then echo "$FAKE_REF"; exit 0; fi
    if [ "${moved:-}" = true ] && grep -q "^publish" "$GH_LOG"; then echo "$FAKE_REF"; else echo "$FAKE_HEAD"; fi ;;
  "api "*/contents/_data/plugins.yml*)
    if [[ "$2" == *ref=main && "${missing_main:-}" = true ]]; then exit 1; fi
    echo '- slug: multi-comp-2'
    if [[ "$2" == *ref=main || "${other:-}" = true ]]; then echo '  status: in-dev'
    else printf '  status: released\n  version: 1.0.0\n'; fi ;;
  "api "*/contents/assets/manuals/*) printf '%%PDF-%s' "${pdf:-approved}" ;;
  "api "*/merges) echo "merge $*" >> "$GH_LOG" ;;
  "api -X") echo delete >> "$GH_LOG" ;;
  *) echo "Unexpected call $*" >&2; exit 2 ;;
esac
EOF
chmod +x "$work/gh"
row() { printf '{"tag_name":"%s","body":"<!-- early-access public-on=%s -->","draft":%s}' "$1" "$FAKE_DAY" "$2"; }
export listing
listing=$(row "$FAKE_TAG" true)
sums=$(shasum -a 256 "$fixtures/SHA256SUMS")
export MC2_SIGNOFF="$FAKE_TAG:$FAKE_REF:$FAKE_DAY:$FAKE_HEAD:${sums%% *}"
fail=0
run() {
  local label=$1 expected=$2 rc=0 actual
  : > "$GH_LOG"
  rm -f "$GH_LOG.downloaded"
  bash "$script" publish-due "${3:-}" > "$work/out" 2>&1 || rc=$?
  actual=$(sed -e "s|.*head=$FAKE_HEAD .*|merge approved|" "$GH_LOG" | paste -sd, -)
  if [ "$rc:$actual" != "$expected" ]; then
    echo "FAIL $label expected $expected got $rc:$actual"
    cat "$work/out"
    fail=1
  else echo "PASS $label"; fi
}
MC2_SIGNOFF='' run 'unsigned' '1:'
MC2_SIGNOFF='' run 'manual unsigned' '1:' "$FAKE_TAG"
FAKE_REF=cccccccccccccccccccccccccccccccccccccccc run 'changed tag' '1:'
FAKE_HEAD=cccccccccccccccccccccccccccccccccccccccc run 'changed site' '1:'
MC2_SIGNOFF="$FAKE_TAG:$FAKE_REF:$FAKE_DAY:$FAKE_HEAD:stale" run 'changed manifest' '1:'
pdf=stale run 'wrong staged manual' '1:'
corrupt=true run 'damaged ZIP' '1:'
list_result=1 run 'partial listing' '1:'
during=true run 'site changed during validation' '1:'
listing='' missing_main=true run 'failed catalog lookup' '1:'
listing='' run 'orphan staging branch' '1:'
listing="$(row "$FAKE_TAG" false)" MC2_SIGNOFF='' run 'unsigned website retry' '1:'
listing="$(row "$FAKE_TAG" false)" run 'approved website retry' '0:merge approved,delete'
moved=true run 'site changed after publication' "1:publish $FAKE_TAG"
run 'approved publication' "0:publish $FAKE_TAG,merge approved,delete"
run 'manual approved' "0:publish $FAKE_TAG,merge approved,delete" "$FAKE_TAG"
listing="$(row other-v1.0.0 true)" other=true MC2_SIGNOFF='' run 'unrelated release' '0:publish other-v1.0.0,merge approved,delete'
listing="$listing,$(row other-v1.0.0 true)" MC2_SIGNOFF='' run 'shared date' '1:publish other-v1.0.0'
exit "$fail"
