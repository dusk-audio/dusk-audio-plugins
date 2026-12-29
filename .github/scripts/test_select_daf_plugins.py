#!/usr/bin/env python3
# Copyright (C) 2026 Dusk Audio — GNU GPL v3.0 or later (see repository LICENSE).
"""A change must select the plugins it can break, and no pull request may wait for a GitHub Mac."""
from pathlib import Path
import re
import unittest

from select_daf_plugins import ROOT, load, select

REGISTRY = load()
ALL = [plugin["key"] for plugin in REGISTRY]


def keys(*paths):
    return [plugin["key"] for plugin in select(REGISTRY, paths)]


class Selection(unittest.TestCase):
    def test_a_plugins_core_and_shell_select_that_plugin(self):
        self.assertEqual(keys("plugins/ring-out/core/RingOut.cpp"), ["ring-out"])
        self.assertEqual(keys("plugins/ring-out/daf-plugin/RingOutUI.cpp"), ["ring-out"])

    def test_one_folder_can_hold_two_products(self):
        self.assertEqual(keys("plugins/chord-analyzer/lv2/README.md"), ["chord-analyzer-2", "chord-analyzer-midi-2"])

    def test_two_plugins_keep_the_registrys_order(self):
        self.assertEqual(keys("plugins/ring-out/core/a.hpp", "plugins/multi-q/tests/b.cpp"), ["multi-q-2", "ring-out"])

    def test_shared_code_selects_every_plugin(self):
        for path in ("plugins/shared-daf/dsp/DuskFft.hpp", "plugins/shared/AnalogEmulation/x.h", "plugins/shared/CrashLog.h",
                     ".github/workflows/daf-build.yml", ".github/scripts/daf_macos.sh", ".github/daf-ref",
                     ".github/daf-plugins.json", "tests/check_daf_parallel.py", "tests/run_daf_tests.sh"):
            with self.subTest(path):
                self.assertEqual(keys("plugins/ring-out/core/a.hpp", path), ALL)

    def test_other_paths_select_nothing(self):
        self.assertEqual(keys("README.md", "plugins/shared/LEDMeter.h", "plugins/sunset-circuits/core/a.hpp"), [])


class Registry(unittest.TestCase):
    def test_every_plugin_can_be_built_by_hand(self):
        for plugin in REGISTRY:
            with self.subTest(plugin["key"]):
                self.assertEqual(plugin["key"], plugin["base"])
                self.assertTrue((ROOT / plugin["dir"] / "CMakeLists.txt").is_file())
                self.assertIn(f"          - '{plugin['key']}'\n", WORKFLOW)
                self.assertIn(f"      - '{plugin['tag']}*'\n", WORKFLOW)


class Macs(unittest.TestCase):
    def test_no_pull_request_waits_for_a_github_mac(self):
        # A job no Mac picks up is cancelled after some 20 minutes and turns the pull
        # request red. scripts/mac-check.sh does that part on the maintainer's Mac.
        for path in sorted((ROOT / ".github/workflows").glob("*.yml")):
            text = path.read_text(encoding="utf-8")
            if not re.search(r"^  pull_request(_target)?:", text, re.M):
                continue
            for job in re.split(r"\n(?=  [\w-]+:\n)", text[text.index("\njobs:"):]):
                if re.search(r"^    runs-on: .*macos", job, re.M):
                    with self.subTest(path.name):
                        self.assertIn("\n    if: startsWith(github.ref, 'refs/tags/')"
                                      " || github.event_name == 'workflow_dispatch'\n", job)


WORKFLOW = Path(ROOT / ".github/workflows/daf-build.yml").read_text(encoding="utf-8")

if __name__ == "__main__":
    unittest.main()
