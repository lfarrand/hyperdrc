#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 Lee Farrand
"""Tests for tests/kicad/check_kicad.py. They do not run KiCad, also when it is installed.
test_tools.py has one more test, with a report for each committed board."""
import io
import json
import os
import shutil
import subprocess
import sys
import tempfile
import unittest
from contextlib import redirect_stderr
from unittest import mock

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
SCRIPT = os.path.join(ROOT, "tests", "kicad", "check_kicad.py")
sys.path.insert(0, os.path.dirname(SCRIPT))
import check_kicad as ck  # noqa: E402


def finding(kind, severity="error"):
    return {"type": kind, "severity": severity}


class CountTests(unittest.TestCase):
    def test_type_and_severity(self):
        report = {"violations": [finding("clearance"), finding("clearance", "warning"), finding("clearance"),
                                 finding("track_width")]}
        self.assertEqual(ck.counts(report), {"clearance/error": 2, "clearance/warning": 1, "track_width/error": 1})

    def test_other_types_do_not_count(self):
        self.assertNotIn("lib_footprint_issues", ck.bench.TYPES)
        self.assertEqual(ck.counts({"violations": [finding("lib_footprint_issues"), {}]}), {})

    def test_no_findings(self):
        self.assertEqual(ck.counts({"violations": []}), {})
        self.assertEqual(ck.counts({}), {})

    def test_a_finding_without_severity(self):
        # It is not equal to any expectation, so the check fails.
        self.assertEqual(ck.counts({"violations": [{"type": "clearance"}]}), {"clearance/None": 1})


class Folder(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, self.tmp)

    def report(self, board, *findings):
        with open(os.path.join(self.tmp, board + ".kicad.json"), "w", encoding="utf-8") as f:
            json.dump({"violations": list(findings)}, f)

    @staticmethod
    def want(why="the reason", **counts):
        return {"why": why, "kicad": {k.replace("__", "/"): n for k, n in counts.items()}}


class CheckTests(Folder):
    def test_equal(self):
        self.report("a", finding("clearance"), finding("lib_footprint_issues"))
        self.report("b")
        self.assertEqual(ck.check(self.tmp, {"a": self.want(clearance__error=1), "b": self.want()}), [])
        self.assertEqual(ck.check(self.tmp, {}), [])

    def test_each_difference(self):
        self.report("a", finding("clearance"))
        for name, want in (("another count", self.want(clearance__error=2)),
                           ("another severity", self.want(clearance__warning=1)),
                           ("one type too few", self.want()),
                           ("one type too many", self.want(clearance__error=1, track_width__error=1))):
            with self.subTest(name):
                self.assertEqual(ck.check(self.tmp, {"a": want}),
                                 ["a: KiCad reported {'clearance/error': 1}, expected %s (the reason)" % want["kicad"]])

    def test_a_missing_report_is_a_problem_and_the_others_are_checked(self):
        self.report("c", finding("clearance"))
        problems = ck.check(self.tmp, {"c": self.want(), "b": self.want(), "a": self.want()})
        self.assertEqual(problems[:2], ["a: no KiCad report", "b: no KiCad report"])  # by name
        self.assertEqual(len(problems), 3)
        self.assertTrue(problems[2].startswith("c: KiCad reported"))

    def test_a_report_that_is_not_json_stops_the_check(self):
        with open(os.path.join(self.tmp, "a.kicad.json"), "w", encoding="utf-8") as f:
            f.write('{"violations": [')
        with self.assertRaises(ValueError):
            ck.check(self.tmp, {"a": self.want()})


class MainTests(Folder):
    """main() with an expect.json of its own."""

    def setUp(self):
        super().setUp()
        self.expect = {"kicad_version": "10.0.9", "boards": {"a": self.want(clearance__error=1)}}
        self.here = os.path.join(self.tmp, "here")
        os.mkdir(self.here)
        with open(os.path.join(self.here, "expect.json"), "w", encoding="utf-8") as f:
            json.dump(self.expect, f)

    def main(self, *argv, installed="10.0.9\n"):
        """(exit code, stderr, number of times that the version was read)"""
        err = io.StringIO()
        with mock.patch.object(ck, "HERE", self.here), redirect_stderr(err), \
                mock.patch.object(ck.kicad_version, "installed_text", return_value=installed) as read:
            rc = ck.main(list(argv))
        return rc, err.getvalue(), read.call_count

    def test_pass(self):
        self.report("a", finding("clearance"))
        self.assertEqual(self.main(self.tmp), (0, "", 1))

    def test_another_kicad(self):
        self.report("a", finding("clearance"))
        rc, err, _ = self.main(self.tmp, installed="10.0.10\n")
        self.assertEqual(rc, 1)
        self.assertIn("KiCad 10.0.10 is installed", err)
        self.assertIn("10.0.9's answers", err)

    def test_kicad_does_not_run(self):
        self.report("a", finding("clearance"))
        self.assertEqual(self.main(self.tmp, installed=None), (1, "could not run 'kicad-cli version'\n", 1))

    def test_the_version_comes_before_the_boards(self):
        rc, err, _ = self.main(self.tmp, installed=None)
        self.assertEqual((rc, err.splitlines()), (1, ["could not run 'kicad-cli version'", "a: no KiCad report"]))

    def test_no_version_check(self):
        self.report("a", finding("clearance"))
        for argv in (("--no-version-check", self.tmp), (self.tmp, "--no-version-check")):
            self.assertEqual(self.main(*argv, installed=None), (0, "", 0))
        self.report("a")  # the boards are checked without it too
        rc, err, _ = self.main("--no-version-check", self.tmp)
        self.assertEqual(rc, 1)
        self.assertIn("a: KiCad reported {}, expected {'clearance/error': 1}", err)

    def test_usage(self):
        for argv in ((), ("--no-version-check",), (self.tmp, self.tmp)):
            with self.subTest(argv=argv):
                rc, err, reads = self.main(*argv)
                self.assertEqual((rc, reads), (2, 0))
                self.assertIn("check_kicad.py REPORT_DIR", err)

    def test_arguments_of_the_command_line(self):
        with mock.patch.object(sys, "argv", ["check_kicad.py"]), redirect_stderr(io.StringIO()):
            self.assertEqual(ck.main(), 2)


class ScriptTests(Folder):
    def run_script(self, *argv):
        return subprocess.run([sys.executable, SCRIPT] + list(argv), capture_output=True, text=True, cwd=self.tmp)

    def test_exit_codes(self):
        self.assertEqual(self.run_script().returncode, 2)
        p = self.run_script("--no-version-check", self.tmp)  # no reports here
        self.assertEqual(p.returncode, 1)
        with open(os.path.join(ROOT, "tests", "kicad", "expect.json"), encoding="utf-8") as f:
            boards = json.load(f)["boards"]
        self.assertEqual(p.stderr.splitlines(), ["%s: no KiCad report" % b for b in sorted(boards)])

    def test_reports_that_agree(self):
        with open(os.path.join(ROOT, "tests", "kicad", "expect.json"), encoding="utf-8") as f:
            boards = json.load(f)["boards"]
        for board, want in boards.items():
            self.report(board, *[finding(*key.split("/")) for key, n in want["kicad"].items() for _ in range(n)])
        p = self.run_script("--no-version-check", self.tmp)
        self.assertEqual((p.returncode, p.stdout, p.stderr), (0, "", ""))


if __name__ == "__main__":
    unittest.main()
