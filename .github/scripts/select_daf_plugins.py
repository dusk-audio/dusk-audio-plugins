#!/usr/bin/env python3
# Copyright (C) 2026 Dusk Audio — GNU GPL v3.0 or later (see repository LICENSE).
"""Pick the DAF plugins a build covers, from the registry in .github/daf-plugins.json.

  select_daf_plugins.py --all                every registered plugin
  select_daf_plugins.py --key KEY [KEY ...]  these plugins
  select_daf_plugins.py --changed BASE HEAD  the plugins that the changes between two
                                             commits touch, or every plugin when they
                                             touch code that all of them build

Prints the registry rows as one line of JSON, [] when a change touches none.
daf-build.yml's plan step and scripts/mac-check.sh both use it, so a pull request's
macOS check covers every plugin its Linux and Windows jobs build.

Registry fields:
  key      workflow_dispatch value and artifact base
  dir      standalone CMake directory
  base     daf_add_plugin() name -> build/bin/<base>.{vst3,clap,lv2,component}. Always
           equal to key: the artefact name is the release slug
           (tests/check_daf_plugin_names.sh)
  project  project(<name> ...) token, for the guard that compares tag and CMake version
  au       DISTRHO_PLUGIN_UNIQUE_ID (AU subtype code)
  au_type  AU component type; left out for the default, aufx
  name     display name
  tag      release tag prefix; the version is the suffix
  asset    release and website asset base (<asset>-<os>.zip)
  manual   website slug of the manual, when it is another product's; left out when it
           equals asset
"""
import argparse
import json
from pathlib import Path
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[2]
REGISTRY = ROOT / ".github/daf-plugins.json"

# Changes here build every plugin. shared-daf and DAF itself are compiled into all of
# them; .github/daf-ref and the scripts that resolve and verify it decide which DAF that
# is (daf-provenance.yml tests those guards themselves). plugins/shared/AnalogEmulation
# and CrashLog.h are under no plugin's folder, so ownership cannot place them.
SHARED = (
    "plugins/shared-daf/",
    "plugins/shared/AnalogEmulation/",
    "plugins/shared/CrashLog.h",
    ".github/workflows/daf-build.yml",
    ".github/scripts/",
    "tests/check_daf_parallel.py",
    "tests/run_daf_tests.sh",
    ".github/daf-ref",
    ".github/daf-plugins.json",
)


def load():
    return json.loads(REGISTRY.read_text(encoding="utf-8"))


def select(registry, paths):
    """The rows of the plugins that own one of the changed paths."""
    if any(path.startswith(SHARED) for path in paths):
        return registry
    # Each dir ends in /daf-plugin. Its parent is the plugin's folder, which also holds core/.
    return [plugin for plugin in registry
            if any(path.startswith(plugin["dir"].removesuffix("daf-plugin")) for path in paths)]


def changed_paths(base, head):
    # --no-renames: a moved file is its old path and its new one, so moving a shared
    # header away still names the shared path it left.
    result = subprocess.run(
        ["git", "-C", str(ROOT), "diff", "--name-only", "--no-renames", "--diff-filter=ACDMRT", "-z", base, head],
        check=True, stdout=subprocess.PIPE, text=True)
    return [path for path in result.stdout.split("\0") if path]


def main():
    parser = argparse.ArgumentParser(description="Pick the DAF plugins a build covers.")
    choice = parser.add_mutually_exclusive_group(required=True)
    choice.add_argument("--all", action="store_true")
    choice.add_argument("--key", nargs="+", metavar="KEY")
    choice.add_argument("--changed", nargs=2, metavar=("BASE", "HEAD"))
    args = parser.parse_args()

    registry = load()
    if args.all:
        rows = registry
    elif args.key:
        unknown = set(args.key) - {plugin["key"] for plugin in registry}
        if unknown:
            sys.exit(f"error: not in {REGISTRY.name}: {', '.join(sorted(unknown))}")
        rows = [plugin for plugin in registry if plugin["key"] in args.key]
    else:
        paths = changed_paths(*args.changed)
        print("=== changed paths ===", *paths, sep="\n", file=sys.stderr)
        rows = select(registry, paths)
    print(json.dumps(rows, separators=(",", ":"), ensure_ascii=False))


if __name__ == "__main__":
    main()
