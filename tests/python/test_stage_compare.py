#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 Lee Farrand
"""Tests for tools/stage_compare.py, with a fake hyperdrc; set HD_BIN to the real one to
include the end-to-end case."""
import io
import json
import os
import sys
import tempfile
import unittest
from contextlib import redirect_stderr, redirect_stdout
from unittest import mock

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, os.path.join(ROOT, "tools"))
import stage_compare as sc  # noqa: E402

BOARD = os.path.join(ROOT, "fuzz", "corpus", "small.kicad_pcb")


class Proc:
    def __init__(self, rc=2, out=b"", err=b""):
        self.returncode, self.stdout, self.stderr = rc, out, err


def report(total, findings="[]", threads=1):
    timing = dict({s: total / 10 for s in sc.READING}, total=total)
    return ("{\n  \"input\": \"b\",\n  \"seconds\": %s,\n  \"threads\": %d,\n  \"timing\": %s,\n  \"violations\": %s\n}\n" % (
        total / 2, threads, json.dumps(timing), findings)).encode()


class Fake:
    """Runs of `old` take 0.2 s or more and runs of `new` 0.1 s or more, the first the slowest."""

    def __init__(self, odd=None):
        self.calls, self.odd = [], odd

    def __call__(self, cmd, capture_output):
        self.calls.append(cmd)
        base = 0.2 if cmd[0] == "old" else 0.1
        threads = int(cmd[cmd.index("--threads") + 1]) if "--threads" in cmd else 8
        findings = "[1]" if self.odd and self.odd(cmd) else "[]"
        return Proc(out=report(base + 1.0 / len(self.calls), findings, threads))


def run(argv, runner):
    out, err = io.StringIO(), io.StringIO()
    with redirect_stdout(out), redirect_stderr(err):
        rc = sc.main(argv, runner)
    return rc, out.getvalue(), err.getvalue()


class StageCompareTests(unittest.TestCase):
    def test_builds_take_turns_and_the_best_run_counts(self):
        fake = Fake()
        with tempfile.TemporaryDirectory() as tmp:
            out = os.path.join(tmp, "s.json")
            rc, text, err = run(["--before", "old", "--after", "new", "--repeat", "3", "--threads", "2,0", "--json", out, BOARD], fake)
            self.assertEqual((rc, err), (0, ""))
            with open(out, encoding="utf-8") as f:
                data = json.load(f)
        self.assertEqual([c[0] for c in fake.calls], ["old", "new", "new", "old", "old", "new"] * 2)
        self.assertEqual(["--threads" in c for c in fake.calls], [True] * 6 + [False] * 6)
        first, second = data["rows"]
        self.assertEqual((first["board"], first["threads"], second["threads"]), ("small", 2, 0))
        self.assertTrue(first["same_report"] and second["same_report"])
        self.assertAlmostEqual(first["best"]["before"]["total"], 0.2 + 1 / 5)
        self.assertAlmostEqual(first["best"]["after"]["total"], 0.1 + 1 / 6)
        self.assertAlmostEqual(first["median_total"]["before"], 0.2 + 1 / 4)
        self.assertEqual(len(first["runs"]["after"]), 3)
        self.assertIn("load_before", data)
        self.assertIn("| small | 2 | 40.0 -> 26.7 |", text)
        self.assertIn("| 200.0 -> 133.3 | 400.0 -> 266.7 | yes |", text)
        self.assertIn("| small | default |", text)

    def test_a_report_that_differs_fails(self):
        rc, text, err = run(["--before", "old", "--after", "new", BOARD], Fake(lambda c: c[0] == "new"))
        self.assertEqual(rc, 1)
        self.assertIn("**no**", text)
        self.assertIn("the reports differ on small", err)
        # Also when only the number of threads makes it differ.
        rc, text, err = run(["--before", "old", "--after", "new", "--threads", "1,2", BOARD], Fake(lambda c: c[-1] == "2"))
        self.assertEqual(rc, 1)
        self.assertEqual(text.count("| yes |"), 1)
        self.assertEqual(text.count("**no**"), 1)

    def test_same_json_with_a_different_exit_code_fails(self):
        def changed(cmd, capture_output):
            return Proc(0 if cmd[0] == "old" else 3, report(1))
        rc, text, _ = run(["--before", "old", "--after", "new", BOARD], changed)
        self.assertEqual(rc, 1)
        self.assertIn("**no**", text)

    def test_failures_are_reported(self):
        rc, _, err = run(["--before", "old", "--after", "new", BOARD], lambda cmd, capture_output: Proc(1, b"", b"cannot open"))
        self.assertEqual(rc, 1)
        self.assertIn("exit 1): cannot open", err)
        rc, _, err = run(["--before", "old", "--after", "new", BOARD], lambda cmd, capture_output: Proc(0, b"not json"))
        self.assertEqual(rc, 1)
        self.assertEqual(run(["--before", "old", "--after", "new"], Fake())[0], 1)
        with self.assertRaises(SystemExit), redirect_stderr(io.StringIO()):
            sc.main(["--before", "old", "--after", "new", "--threads", "1,-2", BOARD], Fake())

    def test_demos_and_no_load_average(self):
        with mock.patch.object(sc.bench, "demo_boards", return_value=[BOARD]), \
                mock.patch.object(sc.os, "getloadavg", side_effect=OSError, create=True):
            rc, text, _ = run(["--before", "old", "--after", "new", "--demos", "--repeat", "1"], Fake())
        self.assertEqual(rc, 0)
        self.assertIn("load average None before", text)

    @unittest.skipUnless(os.environ.get("HD_BIN"), "HD_BIN not set")
    def test_end_to_end(self):
        binary = os.path.abspath(os.environ["HD_BIN"])
        rc, text, err = run(["--before", binary, "--after", binary, "--repeat", "1", "--threads", "1,2", BOARD], sc.subprocess.run)
        self.assertEqual((rc, err), (0, ""))
        self.assertEqual(text.count("| yes |"), 2)


if __name__ == "__main__":
    unittest.main()
