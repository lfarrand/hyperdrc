#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 Lee Farrand
"""Tests for tools/kicad_version.py: runs without KiCad."""
import io
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
import unittest
from contextlib import redirect_stderr, redirect_stdout
from unittest import mock

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, os.path.join(ROOT, "tools"))
import kicad_version as kv  # noqa: E402


def fake_run(stdout="10.0.8\n", returncode=0, raises=None):
    calls = []

    def run(cmd, capture_output=True, text=True):
        calls.append(cmd)
        if raises:
            raise raises
        return subprocess.CompletedProcess(cmd, returncode, stdout, "")
    run.calls = calls
    return run


class ParseTests(unittest.TestCase):
    def test_parse(self):
        self.assertEqual(kv.parse("10.0.8\n"), "10.0.8")
        self.assertEqual(kv.parse("10.0.8~ubuntu24.04.1"), "10.0.8")
        self.assertEqual(kv.parse("KiCad 10.0.9-rc1 (build)"), "10.0.9")
        self.assertEqual(kv.parse("10.1"), "10.1")
        self.assertIsNone(kv.parse("no version here"))
        self.assertIsNone(kv.parse("10"))   # a bare number is no version
        self.assertIsNone(kv.parse(""))
        self.assertIsNone(kv.parse(None))


class CompareTests(unittest.TestCase):
    def test_match(self):
        self.assertEqual(kv.compare("10.0.8", "10.0.8\n"), (True, "KiCad 10.0.8, as expect.json"))

    def test_mismatch_names_both_versions(self):
        ok, msg = kv.compare("10.0.8", "10.0.9\n")
        self.assertFalse(ok)
        self.assertEqual(msg, "KiCad 10.0.9 is installed, but tests/kicad/expect.json holds KiCad 10.0.8's answers. "
                              "Rerun the boards in tests/kicad with KiCad 10.0.9 and update expect.json (and its "
                              "\"kicad_version\") in a pull request of its own, or install KiCad 10.0.8.")
        # exact, not a prefix: 10.0.80 is not 10.0.8, nor is 10.0
        self.assertFalse(kv.compare("10.0.8", "10.0.80")[0])
        self.assertFalse(kv.compare("10.0.8", "10.0")[0])

    def test_unreadable(self):
        self.assertEqual(kv.compare("10.0.8", "  garbage \n"), (False, "could not read KiCad's version from 'garbage'"))
        self.assertEqual(kv.compare("10.0.8", None), (False, "could not read KiCad's version from ''"))


class InstalledTests(unittest.TestCase):
    def test_installed_text(self):
        run = fake_run("10.0.8\n")
        self.assertEqual(kv.installed_text("kc", run), "10.0.8\n")
        self.assertEqual(run.calls, [["kc", "version"]])
        self.assertIsNone(kv.installed_text("kc", fake_run(returncode=1)))
        self.assertIsNone(kv.installed_text("kc", fake_run(raises=FileNotFoundError("kc"))))

    def test_recorded(self):
        tmp = tempfile.mkdtemp()
        try:
            path = os.path.join(tmp, "e.json")
            with open(path, "w") as f:
                json.dump({"kicad_version": "9.9.9", "boards": {}}, f)
            self.assertEqual(kv.recorded(path), "9.9.9")
        finally:
            shutil.rmtree(tmp)
        # the repository's own expect.json records one
        self.assertIsNotNone(kv.parse(kv.recorded()))


class MainTests(unittest.TestCase):
    def run_main(self, argv, run):
        out, err = io.StringIO(), io.StringIO()
        with redirect_stdout(out), redirect_stderr(err):
            rc = kv.main(argv, run=run)
        return rc, out.getvalue(), err.getvalue()

    def test_match(self):
        rc, out, err = self.run_main(["--expect", "10.0.8"], fake_run("10.0.8\n"))
        self.assertEqual((rc, out, err), (0, "KiCad 10.0.8, as expect.json\n", ""))

    def test_mismatch(self):
        rc, out, err = self.run_main(["--expect", "10.0.8"], fake_run("10.0.9\n"))
        self.assertEqual(rc, 1)
        self.assertEqual(out, "")
        self.assertIn("KiCad 10.0.9 is installed", err)

    def test_cannot_run(self):
        run = fake_run(raises=FileNotFoundError("x"))
        rc, out, err = self.run_main(["--expect", "10.0.8", "--kicad-cli", "/no/kicad-cli"], run)
        self.assertEqual(rc, 2)
        self.assertIn("could not run '/no/kicad-cli version'", err)

    def test_default_expectation_from_expect_json(self):
        want = kv.recorded()
        rc, out, _ = self.run_main([], fake_run(want + "\n"))
        self.assertEqual(rc, 0)
        self.assertIn(want, out)

    def test_reads_sys_argv(self):
        with mock.patch.object(sys, "argv", ["kicad_version.py", "--expect", "1.2.3"]):
            rc, _, _ = self.run_main(None, fake_run("1.2.3"))
        self.assertEqual(rc, 0)


class WorkflowTests(unittest.TestCase):
    """ci.yml installs KiCad from the package store, at the version expect.json records."""

    USES = re.compile(r"^\s*uses:\s*lfarrand/kicad-packages@(\S+)\s*\n\s*with:\s*\n\s*version:\s*(\S+)\s*\n"
                      r"\s*packages:\s*(.+?)\s*$", re.M)

    def setUp(self):
        with open(os.path.join(ROOT, ".github", "workflows", "ci.yml"), encoding="utf-8") as f:
            self.ci = f.read()
        self.code = "\n".join(line for line in self.ci.splitlines() if not line.lstrip().startswith("#"))

    def test_each_job_installs_the_recorded_version(self):
        found = self.USES.findall(self.ci)
        # coverage (including netlist export), kicad-compare, mps-board
        self.assertEqual([packages for _, _, packages in found], ["kicad kicad-demos", "kicad kicad-demos", "kicad"])
        for ref, version, _ in found:
            self.assertEqual(version, '"%s"' % kv.recorded())       # quoted: YAML would read 10.0 as a number
            self.assertRegex(ref, r"^[0-9a-f]{40}$")                # pinned by commit, not by a branch or tag
        self.assertEqual(len({ref for ref, _, _ in found}), 1)

    def test_board_comparison_rejects_severity_differences(self):
        self.assertIn("--max-missed 0 --max-extra 0 --max-severity-diff 0", self.code)

    def test_every_install_of_kicad_goes_through_the_store(self):
        self.assertEqual(self.code.count("name: Install KiCad"), len(self.USES.findall(self.ci)))
        self.assertEqual(self.code.count("lfarrand/kicad-packages@"), 3)

    def test_the_ppa_is_not_used(self):
        self.assertNotIn("add-apt-repository", self.code)
        self.assertNotIn("ppa:", self.code)
        self.assertIsNone(re.search(r"apt-get[^\n]*install[^\n]*\bkicad", self.code))

    def test_the_nightly_parity_run_installs_the_same_kicad(self):
        with open(os.path.join(ROOT, ".github", "workflows", "parity-nightly.yml"), encoding="utf-8") as f:
            nightly = f.read()
        found = self.USES.findall(nightly)
        self.assertEqual(len(found), 1)
        ref, version, packages = found[0]
        self.assertEqual(version, '"%s"' % kv.recorded())
        self.assertEqual(ref, self.USES.findall(self.ci)[0][0])     # the same pin as ci.yml
        self.assertEqual(packages, "kicad")
        self.assertIn("python3 tools/kicad_version.py", nightly)
        code = "\n".join(line for line in nightly.splitlines() if not line.lstrip().startswith("#"))
        self.assertNotIn("add-apt-repository", code)
        # One group per pull request cancels superseded PR pushes; main/scheduled runs never cancel.
        self.assertIn("\nconcurrency:\n  group: parity-nightly-${{ github.event_name == 'pull_request' && "
                      "github.event.pull_request.number || 'main' }}\n"
                      "  cancel-in-progress: ${{ github.event_name == 'pull_request' }}\n", code)

    def test_the_weekly_corpus_run_installs_the_same_kicad(self):
        with open(os.path.join(ROOT, ".github", "workflows", "corpus-weekly.yml"), encoding="utf-8") as f:
            weekly = f.read()
        found = self.USES.findall(weekly)
        self.assertEqual(len(found), 1)
        ref, version, packages = found[0]
        self.assertEqual(version, '"%s"' % kv.recorded())
        self.assertEqual(ref, self.USES.findall(self.ci)[0][0])
        self.assertEqual(packages, "kicad")
        self.assertIn("python3 tools/kicad_version.py", weekly)
        code = "\n".join(line for line in weekly.splitlines() if not line.lstrip().startswith("#"))
        self.assertNotIn("add-apt-repository", code)
        # One group per pull request cancels superseded PR pushes; main/scheduled runs never cancel.
        self.assertIn("\nconcurrency:\n  group: corpus-weekly-${{ github.event_name == 'pull_request' && "
                      "github.event.pull_request.number || 'main' }}\n"
                      "  cancel-in-progress: ${{ github.event_name == 'pull_request' }}\n", code)

    def test_ci_triggers_and_concurrency(self):
        self.assertNotIn("on: [push, pull_request]", self.code)
        self.assertIn(
            "\non:\n  push:\n    branches: [main]\n    tags: [\"v*\"]\n  pull_request:\n",
            self.code,
        )
        self.assertIn(
            "\nconcurrency:\n  group: ci-${{ github.event_name == 'pull_request' && "
            "github.event.pull_request.number || github.ref }}\n"
            "  cancel-in-progress: ${{ github.event_name == 'pull_request' }}\n",
            self.code,
        )

    def test_every_pull_request_workflow_cancels_superseded_runs(self):
        wf_dir = os.path.join(ROOT, ".github", "workflows")
        checked = 0
        for name in sorted(os.listdir(wf_dir)):
            if not name.endswith((".yml", ".yaml")):
                continue
            with open(os.path.join(wf_dir, name), encoding="utf-8") as f:
                code = "\n".join(line for line in f.read().splitlines() if not line.lstrip().startswith("#"))
            if re.search(r"(^|\s)pull_request\b", code):
                checked += 1
                self.assertIn("\nconcurrency:\n  group: ", code, name)
                self.assertTrue(
                    "\n  cancel-in-progress: ${{ github.event_name == 'pull_request' }}\n" in code
                    or "\n  cancel-in-progress: true\n" in code,
                    name,
                )
        self.assertEqual(checked, 3)


if __name__ == "__main__":
    unittest.main()
