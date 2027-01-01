#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 Lee Farrand
"""Tests for tests/kicad/check_severity.py: runs without KiCad and without HyperDRC."""
import io
import json
import os
import runpy
import subprocess
import sys
import tempfile
import unittest
from contextlib import redirect_stderr, redirect_stdout
from unittest import mock

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
SCRIPT = os.path.join(ROOT, "tests", "kicad", "check_severity.py")
sys.path.insert(0, os.path.dirname(SCRIPT))
import check_severity as cs  # noqa: E402

KICAD, HYPERDRC = "/fake/kicad-cli", "/fake/hyperdrc"


def finding(kind, *uuids):
    return {"type": kind, "items": [{"uuid": u} for u in uuids]}


class FakeCheckers:
    """Replaces subprocess.run. Each checker writes a report and gives an exit code. `answers`
    gives (exit code, severities, findings) for a program; findings None writes no report."""

    def __init__(self, answers, stdout="", stderr=""):
        self.answers, self.stdout, self.stderr, self.calls = answers, stdout, stderr, []

    def __call__(self, cmd, capture_output, text):
        self.calls.append(cmd)
        rc, severities, found = self.answers[cmd[0]]
        if found is not None:
            data = {"violations": found}
            if severities is not None:
                data["included_severities"] = severities
            with open(cmd[cmd.index("--output" if cmd[0] == KICAD else "--report") + 1], "w", encoding="utf-8") as f:
                json.dump(data, f)
        return subprocess.CompletedProcess(cmd, rc, self.stdout, self.stderr)


class RunTests(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.report = os.path.join(folder.name, "hyperdrc.json")
        self.cmd = [HYPERDRC, "--report", self.report]

    def test_result(self):
        fake = FakeCheckers({HYPERDRC: (5, ["error"], [finding("track_width", "c"), finding("clearance", "b", "a")])})
        # The order of the findings and of their items does not matter.
        self.assertEqual(cs.run(self.cmd, self.report, fake), (5, ["error"], [("clearance", ["a", "b"]), ("track_width", ["c"])]))

    def test_types_that_hyperdrc_does_not_check_are_left_out(self):
        fake = FakeCheckers({HYPERDRC: (0, None, [finding("lib_footprint_issues", "a"), finding("clearance", "a", "b")])})
        self.assertEqual(cs.run(self.cmd, self.report, fake), (0, None, [("clearance", ["a", "b"])]))

    def test_an_old_report_is_not_read(self):
        with open(self.report, "w", encoding="utf-8") as f:
            json.dump({"violations": []}, f)
        with self.assertRaisesRegex(RuntimeError, "^/fake/hyperdrc failed: "):
            cs.run(self.cmd, self.report, FakeCheckers({HYPERDRC: (1, None, None)}))
        self.assertFalse(os.path.exists(self.report))

    def test_the_error_gives_the_reason(self):
        for stdout, stderr, reason in (("out\n", "err\n", "err"), ("out\n", "", "out"), ("", "", "no report")):
            with self.subTest(reason=reason), self.assertRaises(RuntimeError) as caught:
                cs.run(self.cmd, self.report, FakeCheckers({HYPERDRC: (1, None, None)}, stdout, stderr))
            self.assertEqual(str(caught.exception), "/fake/hyperdrc failed: " + reason)


class CheckTests(unittest.TestCase):
    def check(self, options, kicad, ours):
        self.fake = FakeCheckers({KICAD: kicad, HYPERDRC: ours})
        with tempfile.TemporaryDirectory() as tmp:
            return cs.check("severities", options, HYPERDRC, KICAD, tmp, self.fake)

    def test_both_checkers_get_the_same_board_and_options(self):
        same = (5, ["error", "warning"], [finding("clearance", "a", "b")])
        self.assertEqual(self.check(["--severity-error", "--severity-warning"], same, same), [])
        kicad, ours = self.fake.calls
        self.assertEqual(kicad[:3], [KICAD, "pcb", "drc"])
        self.assertEqual(ours[0], HYPERDRC)
        board = os.path.join(ROOT, "tests", "kicad", "severities.kicad_pcb")
        for cmd in (kicad, ours):
            self.assertEqual([a for a in cmd if a.startswith("--severity") or a.startswith("--exit")],
                             ["--severity-error", "--severity-warning", "--exit-code-violations"])
            self.assertEqual([os.path.realpath(a) for a in cmd if a.endswith(".kicad_pcb")], [os.path.realpath(board)])

    def test_each_difference_is_reported(self):
        kicad = (5, ["error"], [finding("clearance", "a", "b")])
        start = "severities --severity-error --exit-code-violations: "
        for ours, problem in (((0, ["error"], kicad[2]), "exit code 0, KiCad 5"),
                              ((5, ["warning"], kicad[2]), "severities ['warning'], KiCad ['error']"),
                              ((5, ["error"], []), "findings [], KiCad [('clearance', ['a', 'b'])]")):
            with self.subTest(problem=problem):
                self.assertEqual(self.check(["--severity-error"], kicad, ours), [start + problem])
        self.assertEqual(len(self.check(["--severity-error"], kicad, (0, ["warning"], []))), 3)

    def test_without_a_severity_option_only_the_exit_code_counts(self):
        kicad = (5, ["error", "warning"], [finding("clearance", "a", "b")])
        self.assertEqual(self.check([], kicad, (5, None, [])), [])
        self.assertEqual(self.check([], kicad, (0, None, [])), ["severities --exit-code-violations: exit code 0, KiCad 5"])


class MainTests(unittest.TestCase):
    def main(self, check):
        out = io.StringIO()
        with mock.patch.dict(os.environ, {"KICAD_CLI": KICAD}), mock.patch.object(cs, "check", check), redirect_stdout(out):
            return cs.main(["--hyperdrc", HYPERDRC]), out.getvalue().splitlines()

    def test_every_board_is_checked_with_every_option(self):
        check = mock.Mock(return_value=[])
        self.assertEqual(self.main(check), (0, ["14 runs compared, 0 differences"]))
        calls = [c.args for c in check.call_args_list]
        self.assertEqual([c[:4] for c in calls], [(b, o, HYPERDRC, KICAD) for b in cs.BOARDS for o in cs.OPTIONS])
        for board in cs.BOARDS:
            self.assertTrue(os.path.exists(os.path.join(ROOT, "tests", "kicad", board + ".kicad_pcb")), board)

    def test_a_difference_gives_exit_code_1(self):
        check = mock.Mock(side_effect=[["one", "two"]] + [[]] * 13)
        self.assertEqual(self.main(check), (1, ["one", "two", "14 runs compared, 2 differences"]))

    def test_the_script_needs_kicad(self):
        with tempfile.TemporaryDirectory() as empty:
            env = {k: v for k, v in os.environ.items() if k != "KICAD_CLI"}
            env["PATH"] = empty
            err = io.StringIO()
            with mock.patch.dict(os.environ, env, clear=True), mock.patch.object(sys, "argv", [SCRIPT, "--hyperdrc", HYPERDRC]), \
                    redirect_stderr(err), self.assertRaises(SystemExit) as stop:
                runpy.run_path(SCRIPT, run_name="__main__")
        self.assertEqual(stop.exception.code, 1)
        self.assertEqual(err.getvalue(), "kicad-cli not found (set KICAD_CLI)\n")

    def test_the_path_to_hyperdrc_is_necessary(self):
        with redirect_stderr(io.StringIO()), self.assertRaises(SystemExit) as stop:
            cs.main([])
        self.assertEqual(stop.exception.code, 2)


if __name__ == "__main__":
    unittest.main()
