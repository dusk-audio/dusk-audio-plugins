#!/usr/bin/env bash
# Two-week (EARLY_ACCESS_DAYS) early access for plugin releases.
#
# Early access is only for a plugin that has never had a public release: its
# first stable release, and its prereleases until then. A release of a plugin
# that already has a published, non-prerelease release here goes public at once.
#
# A release that qualifies is published to this repo as a DRAFT (invisible to
# the public) and mirrored to the private EARLY_ACCESS_REPO, which the Patreon
# build gate (dusk-audio.github.io/builds-gate) serves to members. The daily
# early-access-publish workflow flips the draft public on its date and merges the
# website branch /release-plugin left for it. The first stable MC-2 draft
# requires owner publication. Automation only verifies it and updates the site.
#
# A prerelease tag (X.Y.Z-alpha1, -beta, -rc2, ...) is members-only instead: it
# gets no public release at all, only the mirror, and has no public date. The
# gate lists it while it is that plugin's newest mirrored release; the stable
# release that follows goes through the normal window above.
#
#   early_access.sh plan TAG               -> GITHUB_OUTPUT early=true|false, members_only=true|false,
#                                             public_on=YYYY-MM-DD (empty when members-only),
#                                             draft=true|false (whether the release must stay a draft)
#   early_access.sh notes BODY_FILE        -> append the Patreon section (+ public-on marker if early)
#   early_access.sh mirror TAG BODY FILES… -> create the release in EARLY_ACCESS_REPO
#   early_access.sh symbols TAG BUILD DIR  -> keep a release's Windows symbol files in EARLY_ACCESS_REPO
#   early_access.sh publish-due [TAG]      -> publish due drafts (or TAG now), merge website branches
#   early_access.sh website-ref [TAG]      -> GITHUB_OUTPUT ref=<website branch holding TAG's site change>
#
# Env: EARLY_ACCESS_DAYS (repo variable; unset/0 = feature off), EARLY_ACCESS_REPO,
#      HAS_EARLY_TOKEN, PUBLIC_ON, EARLY, MEMBERS_ONLY, GH_TOKEN, WEBSITE_TOKEN,
#      GITHUB_REPOSITORY.
set -euo pipefail

MARKER_RE='<!-- early-access public-on=([0-9]{4}-[0-9]{2}-[0-9]{2}) -->'
MEMBERS_ONLY_MARKER='<!-- early-access members-only -->'
MC2_TAG=multi-comp-2-v1.0.0
SYMBOLS_TAG=windows-symbols
STABLE_TAG_RE='^[a-z0-9-]+-v[0-9]+\.[0-9]+\.[0-9]+$'
PRERELEASE_TAG_RE='^[a-z0-9-]+-v[0-9]+\.[0-9]+\.[0-9]+-[A-Za-z0-9]+(\.[A-Za-z0-9]+)*$'
WEBSITE_REPO="dusk-audio/dusk-audio.github.io"

out() { if [ -n "${GITHUB_OUTPUT:-}" ]; then echo "$1" >> "$GITHUB_OUTPUT"; fi; echo "$1"; }

# Public date = the tag's creation day (UTC) + EARLY_ACCESS_DAYS, so CI and
# /release-plugin compute the same day whenever each of them runs.
public_on_for_tag() {
  local tag="$1" days="$2" ts
  ts=$(git for-each-ref "refs/tags/$tag" --format='%(taggerdate:unix)')
  [ -n "$ts" ] || ts=$(git log -1 --format=%ct "$tag")
  date -u -d "@$((ts + days * 86400))" +%F
}

# The plugin a release tag belongs to: multi-comp-v1.3.9 -> multi-comp,
# multi-comp-2-v1.0.0-alpha1 -> multi-comp-2.
plugin_of() { printf '%s\n' "${1%-v[0-9]*}"; }

# True when this repository already has a published release (not a draft, not a
# prerelease) of the tag's plugin. When GitHub cannot be asked, answer false and
# warn: an update held back for the window can be published by hand, while a new
# plugin published early cannot be taken back.
already_released() {
  local plugin count repo="${GITHUB_REPOSITORY:-}"
  plugin=$(plugin_of "$1")
  if [ -z "$repo" ] || ! count=$(gh api "repos/$repo/releases" --paginate \
      --jq "[.[] | select(.draft == false and .prerelease == false and (.tag_name | startswith(\"$plugin-v\")))] | length" 2>/dev/null); then
    echo "::warning::Could not list the releases of $plugin; planning $1 as its first release."
    return 1
  fi
  [ "$(printf '%s\n' "$count" | awk '{ s += $1 } END { print s + 0 }')" -gt 0 ]
}

# Whether publishing must leave a draft. An early release is one. The first MC-2 release waits for its owner, so it is
# one whatever the early-access settings say, until it is public: a re-run of its tag then updates the public release
# and must not take it back. When GitHub cannot be asked, it stays a draft.
draft_for() {
  local tag="$1" early="$2" is_draft=""
  if [ "$early" = true ]; then echo true; return; fi
  if [ "$tag" = "$MC2_TAG" ]; then
    is_draft=$(gh release view "$tag" -R "${GITHUB_REPOSITORY:-}" --json isDraft --jq .isDraft 2>/dev/null) || is_draft=""
    if [ "$is_draft" != false ]; then echo true; return; fi
  fi
  echo false
}

cmd_plan() {
  local tag="$1" days="${EARLY_ACCESS_DAYS:-0}" reason="" members_only=false
  [[ "$days" =~ ^[0-9]+$ ]] || days=0
  if [[ "$tag" =~ $PRERELEASE_TAG_RE ]]; then members_only=true; fi
  if [ "$days" -eq 0 ]; then
    reason="EARLY_ACCESS_DAYS is not set"
  elif [[ ! "$tag" =~ $STABLE_TAG_RE ]] && [ "$members_only" != true ]; then
    reason="$tag is not a single-plugin release tag"
  elif git tag -l --format='%(contents)' "$tag" | grep -qiE '^Early-Access:[[:space:]]*no[[:space:]]*$'; then
    reason="tag message opts out (Early-Access: no)"
  elif [ "${HAS_EARLY_TOKEN:-false}" != "true" ]; then
    echo "::warning::EARLY_ACCESS_DAYS=$days but the EARLY_ACCESS_TOKEN secret is missing; releasing publicly."
    reason="EARLY_ACCESS_TOKEN secret is missing"
  elif already_released "$tag"; then
    reason="$(plugin_of "$tag") already has a public release; early access is only for a plugin's first release"
  fi
  if [ -n "$reason" ]; then
    echo "Public release now: $reason."
    out "early=false"
    out "members_only=false"
    out "public_on="
    out "draft=$(draft_for "$tag" false)"
    return
  fi
  if [ "$members_only" = true ]; then
    echo "Members-only prerelease: no public release until a stable tag."
    out "early=true"
    out "members_only=true"
    out "public_on="
    out "draft=true"
    return
  fi
  local when
  when=$(public_on_for_tag "$tag" "$days")
  echo "Early access: members now, public on $when."
  out "early=true"
  out "members_only=false"
  out "public_on=$when"
  out "draft=true"
}

# The website branch that holds a release's site change, which is where its archives must take the
# regenerated manual PDF from: early-access/<public date> for a dated early-access release (/release-plugin
# pushes the site commit there, and website main keeps the previous version's PDF until that date), main for
# everything else. Members-only prereleases change nothing on the site. TAG defaults to the tag being built.
# Without a recorded date or an early-access plan, use main.
#
# Existing releases retain the date recorded in their notes, even after publication makes the plugin
# ineligible for early access or the configured window changes. For a new release the public date comes
# from the annotated tag's date, but actions/checkout replaces a tag it checks out
# with a lightweight one (see release_changelog.sh), whose date is its commit's: a day early whenever the
# commit and the tag fall on different UTC days. So the tag is fetched again first. Publication happens
# before the website merge, which can fail independently. A public release reads main only after the
# dated website branch is gone; while that branch exists it still holds the regenerated manual.
cmd_website_ref() {
  local tag="${1:-}" plan_out early public_on body draft website_branches ref=main
  if [ -z "$tag" ] && [[ "${GITHUB_REF:-}" == refs/tags/* ]]; then tag="${GITHUB_REF#refs/tags/}"; fi
  if [ -n "$tag" ]; then
    git fetch --quiet --force --no-tags origin "refs/tags/$tag:refs/tags/$tag" 2>/dev/null || true
  fi
  if [ -n "$tag" ] && git rev-parse -q --verify "refs/tags/$tag" >/dev/null; then
    if [ "$(git cat-file -t "refs/tags/$tag")" != tag ]; then
      echo "::warning::$tag is a lightweight tag here; its early-access date is taken from its commit." >&2
    fi
    plan_out=$(GITHUB_OUTPUT="" cmd_plan "$tag" 2>/dev/null) || plan_out=""
    early=$(sed -n 's/^early=//p' <<< "$plan_out")
    public_on=$(sed -n 's/^public_on=//p' <<< "$plan_out")
    if [ "$early" = true ] && [[ "$public_on" =~ ^[0-9]{4}-[0-9]{2}-[0-9]{2}$ ]]; then ref="early-access/$public_on"; fi
  fi
  if [ -n "$tag" ] && [ -n "${GITHUB_REPOSITORY:-}" ]; then
    body=$(gh release view "$tag" -R "$GITHUB_REPOSITORY" --json body --jq .body 2>/dev/null) || body=""
    if [[ "$body" =~ $MARKER_RE ]]; then ref="early-access/${BASH_REMATCH[1]}"; fi
  fi
  if [ "$ref" != main ] && [ -n "${GITHUB_REPOSITORY:-}" ]; then
    draft=$(gh release view "$tag" -R "$GITHUB_REPOSITORY" --json isDraft --jq .isDraft 2>/dev/null) || draft=""
    if [ "$draft" = false ]; then
      if website_branches=$(gh api "repos/$WEBSITE_REPO/branches" --paginate --jq '.[].name' 2>/dev/null); then
        if ! grep -Fxq "$ref" <<< "$website_branches"; then
          echo "$tag is public and its dated website branch was removed: using website main." >&2
          ref=main
        fi
      else
        echo "::warning::Could not check website branches; keeping $ref for the manual download." >&2
      fi
    fi
  fi
  out "ref=$ref"
}

cmd_notes() {
  local body="$1"
  {
    echo ""
    echo "### Stay in the loop"
    echo ""
    local perks="official Dusk Studio builds"
    if [ "${EARLY:-false}" = "true" ] && [[ "${EARLY_ACCESS_DAYS:-0}" =~ ^[1-9][0-9]*$ ]]; then
      perks="new releases ${EARLY_ACCESS_DAYS} days early and official Dusk Studio builds"
    fi
    echo "Dusk Audio plugins are free and open source. [Follow Dusk Audio free on Patreon](https://www.patreon.com/cw/DuskAudio) to hear about new releases, or [become a member](https://www.patreon.com/cw/DuskAudio/membership) to get ${perks}."
    if [ "${MEMBERS_ONLY:-false}" = "true" ]; then
      echo ""
      echo "$MEMBERS_ONLY_MARKER"
    elif [ "${EARLY:-false}" = "true" ]; then
      echo ""
      echo "<!-- early-access public-on=${PUBLIC_ON:?PUBLIC_ON is not set} -->"
    fi
  } >> "$body"
}

cmd_mirror() {
  local tag="$1" body="$2"; shift 2
  : "${EARLY_ACCESS_REPO:?EARLY_ACCESS_REPO is not set}"
  local notes pre=()
  notes=$(mktemp)
  {
    # builds-gate keys on these first lines: "Free for everyone on <date>" lists a
    # release until that date, "Members-only prerelease" lists it while it is the
    # plugin's newest.
    if [ "${MEMBERS_ONLY:-false}" = "true" ]; then
      echo "**Members-only prerelease for Dusk Audio Patreon members.** Not public until the stable release."
      pre=(--prerelease)
    else
      echo "**Early access for Dusk Audio Patreon members.** Free for everyone on ${PUBLIC_ON:?PUBLIC_ON is not set}."
    fi
    echo ""
    grep -vE "$MARKER_RE|$MEMBERS_ONLY_MARKER" "$body"
  } > "$notes"
  # A re-run updates the existing mirror in place, so a failed upload never
  # leaves members without the build they already had.
  if gh release view "$tag" -R "$EARLY_ACCESS_REPO" >/dev/null 2>&1; then
    gh release upload "$tag" "$@" -R "$EARLY_ACCESS_REPO" --clobber
    gh release edit "$tag" -R "$EARLY_ACCESS_REPO" --notes-file "$notes"
  else
    gh release create "$tag" "$@" -R "$EARLY_ACCESS_REPO" --title "$tag" --notes-file "$notes" "${pre[@]}"
  fi
}

# A Windows crash log gives offsets into the plugin, which only the symbol file of the same link turns
# into functions. Every release's go to one standing release of the private repository, named after tag,
# build and contents: a tag that is released again, or a run that links the same build again, adds its
# own and the earlier download stays readable. The release job alone run again finds its name in place.
# Members do not see it: builds-gate lists a release by the first lines cmd_mirror writes, which this
# one lacks. It is one release for all because the gate reads a limited number of them.
cmd_symbols() {
  local tag="$1" build="$2" dir="$3" work contents archive
  if [ -z "${GH_TOKEN:-}" ]; then
    echo "::warning::EARLY_ACCESS_TOKEN is not set: the Windows symbol files of $tag stay in this run's artifacts, which expire."
    return
  fi
  : "${EARLY_ACCESS_REPO:?EARLY_ACCESS_REPO is not set}"
  work=$(mktemp -d)
  contents=$(cd "$dir" && find . -type f -print0 | LC_ALL=C sort -z | xargs -0 shasum -a 256 | shasum -a 256)
  archive="$work/$tag-$build-${contents:0:8}.zip"
  (cd "$dir" && zip -qr "$archive" .)
  if ! gh release view "$SYMBOLS_TAG" -R "$EARLY_ACCESS_REPO" >/dev/null 2>&1; then
    cat > "$work/notes.md" <<'NOTES'
For maintainers: what a crash log from Windows is read with. Not a download for members.

The log names the plug-in, its version and its build, `1.0.0 (7525a45b.ed518bbd)`, and gives the frames of the plug-in as offsets, `multi-comp-2.vst3+0x1abcd`. Unpack the archive of that version and build (of several, the one whose plug-in file is the member's, byte for byte), then:

```
llvm-symbolizer --obj=VST3/multi-comp-2.vst3/Contents/x86_64-win/multi-comp-2.vst3 --relative-address 0x1abcd
```
NOTES
    gh release create "$SYMBOLS_TAG" -R "$EARLY_ACCESS_REPO" --latest=false \
      --title "Windows symbol files" --notes-file "$work/notes.md"
  fi
  gh release upload "$SYMBOLS_TAG" "$archive" -R "$EARLY_ACCESS_REPO" --clobber
  rm -rf "$work"
}

site_head() {
  GH_TOKEN="$WEBSITE_TOKEN" gh api "repos/$WEBSITE_REPO/git/ref/heads/$1" --jq .object.sha
}

# A dated branch can outlive its draft, or be shared by multiple releases.
# Check the catalog at the exact commit that would be merged.
mc2_catalog() {
  GH_TOKEN="$WEBSITE_TOKEN" gh api "repos/$WEBSITE_REPO/contents/_data/plugins.yml?ref=$1" \
    -H 'Accept: application/vnd.github.raw+json' | ruby -ryaml -rdate -e '
      rows = YAML.safe_load(STDIN.read, permitted_classes: [Date])
      item = rows.find { |row| row["slug"] == "multi-comp-2" }
      puts item && item["status"] == "released" ? item.fetch("version") : "hidden"'
}

site_excludes_mc2_launch() {
  local version current unchanged
  if version=$(mc2_catalog "$1"); then
    [ "$version" = 1.0.0 ] || return 0
    current=$(mc2_catalog main) || return 1
    [ "$current" != hidden ]
    return
  fi
  # A complete comparison can still prove that the catalog is untouched.
  # The comparison API caps the file list at 300.
  unchanged=$(GH_TOKEN="$WEBSITE_TOKEN" gh api "repos/$WEBSITE_REPO/compare/main...$1" \
    --jq '.files | type == "array" and length < 300 and
          all(.[]; .filename != "_data/plugins.yml" and .previous_filename != "_data/plugins.yml")') || return 1
  [ "$unchanged" = true ]
}

# The owner attests to the host checks for this exact tag, site and asset set.
# Recheck the public archives against the pinned site manual before deployment.
mc2_verified_head() (
  local when="$1" head tag_sha dir sums manual_sha
  [ -n "${MC2_SIGNOFF:-}" ] && [ -n "${WEBSITE_TOKEN:-}" ] || return 1
  head=$(site_head "early-access/$when") || return 1
  tag_sha=$(gh api "repos/$GITHUB_REPOSITORY/git/ref/tags/$MC2_TAG" --jq .object.sha) || return 1
  [[ "$head" =~ ^[0-9a-f]{40}$ && "$tag_sha" =~ ^[0-9a-f]{40}$ ]] || return 1
  [[ "$MC2_SIGNOFF" == "$MC2_TAG:$tag_sha:$when:$head:"* ]] || return 1
  [ "$(mc2_catalog "$head")" = 1.0.0 ] || return 1
  dir=$(mktemp -d) || return 1
  trap 'rm -rf "$dir"' EXIT
  gh release download "$MC2_TAG" -R "$GITHUB_REPOSITORY" --dir "$dir" >&2 || return 1
  sums=$(shasum -a 256 "$dir/SHA256SUMS") || return 1
  [ "$MC2_SIGNOFF" = "$MC2_TAG:$tag_sha:$when:$head:${sums%% *}" ] || return 1
  # Keep binary PDF bytes out of the CLI's text output path.
  manual_sha=$(GH_TOKEN="$WEBSITE_TOKEN" gh api \
    "repos/$WEBSITE_REPO/contents/assets/manuals/multi-comp-2-manual.pdf?ref=$head" --jq .sha) || return 1
  [[ "$manual_sha" =~ ^[0-9a-f]{40}$ ]] || return 1
  GH_TOKEN="$WEBSITE_TOKEN" gh api "repos/$WEBSITE_REPO/git/blobs/$manual_sha" --jq .content \
    | base64 -d > "$dir/manual.pdf" || return 1
  python3 "$(dirname "$0")/../../plugins/multi-comp/tests/check_release_archives.py" \
    "$dir" "$dir/manual.pdf" >&2 || return 1
  # Downloads can take minutes. A moved ref invalidates the check.
  [ "$tag_sha" = "$(gh api "repos/$GITHUB_REPOSITORY/git/ref/tags/$MC2_TAG" --jq .object.sha)" ] || return 1
  [ "$head" = "$(site_head "early-access/$when")" ] || return 1
  echo "$head"
)

cmd_publish_due() {
  local only="${1:-}" today repo="${GITHUB_REPOSITORY:?}"
  today=$(date -u +%F)
  local published=0 early_dates="" skipped_dates="" releases draft mc2_date="" mc2_public=false held=0
  # A failed or partial listing must never fall through to a website merge.
  releases=$(gh api "repos/$repo/releases" --paginate \
    --jq ".[] | select(.draft or .tag_name == \"$MC2_TAG\") | select(.body != null and .body != \"\")
          | [.tag_name, (.body | @base64), .draft] | @tsv")
  while IFS=$'\t' read -r tag body_b64 draft; do
    [ -n "$tag" ] || continue
    local body when
    body=$(printf '%s' "$body_b64" | base64 -d)
    [[ "$body" =~ $MARKER_RE ]] || continue
    when="${BASH_REMATCH[1]}"
    if [ "$tag" = "$MC2_TAG" ]; then
      mc2_date="$when"
      if [ "$draft" = false ]; then
        mc2_public=true
        if [ "$only" = "$MC2_TAG" ]; then early_dates="$when"; fi
        continue
      fi
    fi
    if [ -n "$only" ] && [ "$tag" != "$only" ]; then
      # A manual run leaves this draft private, even if its date is due.
      skipped_dates="$skipped_dates $when"
      continue
    elif [ -z "$only" ] && [[ "$when" > "$today" ]]; then
      echo "Not yet: $tag (public on $when)"
      continue
    fi
    # The draft edit cannot be conditioned on the verified asset set.
    # Even a signed draft can change between verification and publication.
    if [ "$tag" = "$MC2_TAG" ]; then
      echo "::error::Holding $tag for owner publication under exclusive write access."
      held=1
      continue
    fi
    echo "Publishing $tag (public on $when)"
    gh release edit "$tag" -R "$repo" --draft=false >/dev/null
    published=$((published + 1))
    early_dates="$early_dates $when"
  done <<< "$releases"
  echo "Published $published draft release(s)."
  if [ -n "$only" ] && [ -z "$early_dates" ]; then
    if [ "$held" -ne 0 ]; then return 1; fi
    echo "::error::$only is not an early-access draft release; nothing was published."
    exit 1
  fi
  merge_website_branches "$today" "$early_dates" "$only"
  return "$held"
}

# /release-plugin pushes its website commit to early-access/<public date> instead
# of main. A scheduled run merges every branch whose date has arrived. A manual
# run for one tag merges only that release's branch: other due branches wait for
# the scheduled run that publishes their drafts, so the site never links to a
# release that is still a draft.
merge_website_branches() {
  local today="$1" published_dates="$2" only="${3:-}" branch when head current branches mc2_head launch
  if [ -z "${WEBSITE_TOKEN:-}" ]; then
    if [ "$only" = "$MC2_TAG" ]; then
      echo "::error::WEBSITE_TOKEN is required to deploy the approved site."
      return 1
    fi
    echo "::warning::WEBSITE_TOKEN is not set; website branches were not merged."
    return
  fi
  branches=$(GH_TOKEN="$WEBSITE_TOKEN" gh api "repos/$WEBSITE_REPO/branches" --paginate \
               --jq '.[].name | select(startswith("early-access/"))')
  if [ "$only" = "$MC2_TAG" ] && ! grep -Fxq "early-access/$mc2_date" <<< "$branches"; then
    echo "::error::No staging branch for $MC2_TAG on $mc2_date. Check whether the site is already live."
    return 1
  fi
  while IFS= read -r branch; do
    [[ "$branch" =~ ^early-access/[0-9]{4}-[0-9]{2}-[0-9]{2}$ ]] || continue
    when="${branch#early-access/}"
    if [ -n "$only" ]; then
      [[ " $published_dates " == *" $when "* ]] || continue
      if [[ " $skipped_dates " == *" $when "* ]]; then
        echo "::error::Holding $branch because another release on this date is still a draft."
        held=1
        continue
      fi
    elif [[ "$when" > "$today" ]]; then
      continue
    fi
    head=$(site_head "$branch")
    [[ "$head" =~ ^[0-9a-f]{40}$ ]] || return 1
    launch=false
    if [ "$when" = "$mc2_date" ]; then
      # The date can be reused after the approved page reaches main.
      if [ "$mc2_public" != true ] || ! current=$(mc2_catalog main); then
        echo "::error::Holding $branch until the release and live catalog can be verified."
        held=1
        continue
      fi
      if [ "$current" = hidden ]; then launch=true; fi
    elif ! site_excludes_mc2_launch "$head"; then
      echo "::error::Holding $branch because a launch of $MC2_TAG cannot be ruled out."
      held=1
      continue
    fi
    if [ "$launch" = true ]; then
      if ! mc2_head=$(mc2_verified_head "$when") || [ "$head" != "$mc2_head" ]; then
        echo "::error::Holding $branch for $MC2_TAG verification."
        held=1
        continue
      fi
      # Deploy the exact preview. A concurrent, diverging change on main
      # must fail at the ref update instead of entering an unreviewed merge.
      if ! GH_TOKEN="$WEBSITE_TOKEN" gh api "repos/$WEBSITE_REPO/git/refs/heads/main" \
          -X PATCH -f sha="$head" -F force=false >/dev/null; then
        echo "::error::Could not fast-forward to $branch. Check website main and renew approval if the preview changes."
        held=1
        continue
      fi
    else
      echo "Merging website branch $branch"
      GH_TOKEN="$WEBSITE_TOKEN" gh api "repos/$WEBSITE_REPO/merges" \
        -f base=main -f head="$head" -f commit_message="Publish early-access release ($branch)" >/dev/null \
        || { echo "::error::Could not merge $branch into the website; merge it by hand."; exit 1; }
    fi
    current=$(site_head "$branch")
    if [ "$current" = "$head" ]; then
      GH_TOKEN="$WEBSITE_TOKEN" gh api -X DELETE "repos/$WEBSITE_REPO/git/refs/heads/$branch" >/dev/null
    fi
  done <<< "$branches"
}

case "${1:-}" in
  plan) shift; cmd_plan "$@" ;;
  notes) shift; cmd_notes "$@" ;;
  mirror) shift; cmd_mirror "$@" ;;
  symbols) shift; cmd_symbols "$@" ;;
  publish-due) shift; cmd_publish_due "$@" ;;
  website-ref) shift; cmd_website_ref "$@" ;;
  *) echo "usage: $0 plan|notes|mirror|symbols|publish-due|website-ref ..." >&2; exit 2 ;;
esac
