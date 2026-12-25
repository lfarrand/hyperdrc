#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 Lee Farrand
"""Tests for tools/compare_builds.py, with a fake hyperdrc. Set HD_BIN to the hyperdrc binary to
include the end-to-end case."""
import io
import json
import os
import sys
import tempfile
import unittest
from contextlib import redirect_stderr, redirect_stdout

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, os.path.join(ROOT, "tools"))
import bench  # noqa: E402
import compare_builds  # noqa: E402


class Proc:
    def __init__(self, rc=0, err=""):
        self.returncode, self.stdout, self.stderr = rc, "", err


class FakeDrc:
    """Stands in for subprocess.run: `new` tests fewer pairs; `differs` makes its nth run find more."""

    def __init__(self, rc=2, differs=None):
        self.rc, self.differs, self.calls, self.new_runs = rc, differs, [], 0

    def __call__(self, cmd, **_):
        timed = cmd[0] == "/usr/bin/time"
        cmd = cmd[2:] if timed else cmd
        self.calls.append(cmd)
        new = cmd[0] == "new"
        self.new_runs += new
        violations = [{"type": "clearance"}] * (2 if new and self.new_runs == self.differs else 1)
        if self.rc in (0, 2, 3):
            with open(cmd[cmd.index("--report") + 1], "w", encoding="utf-8") as f:
                json.dump({"seconds": (0.001 if new else 0.004) * len(self.calls), "threads": 1, "timing": {"sort": 0.001},
                           "stats": {"pairs_tested": 10 if new else 100, "vias": 3}, "violations": violations}, f)
        return Proc(self.rc, "   %d  instructions retired\n" % (500 if new else 1000) if timed else "")


class CompareBuildsTests(unittest.TestCase):
    def main(self, argv, runner):
        out, err = io.StringIO(), io.StringIO()
        with redirect_stdout(out), redirect_stderr(err):
            code = compare_builds.main(argv, runner)
        return code, out.getvalue(), err.getvalue()

    def test_findings_leave_out_only_the_run(self):
        report = {"seconds": 1, "threads": 2, "timing": {}, "stats": {"pairs_tested": 5, "vias": 1}, "violations": []}
        self.assertEqual(json.loads(compare_builds.findings_of(report)), {"stats": {"vias": 1}, "violations": []})

    def test_the_binaries_take_turns(self):
        drc = FakeDrc()
        row = compare_builds.compare("base", "new", "x/b.kicad_pcb", ["--threads", "1"], 3, drc, "Darwin")
        self.assertEqual([c[0] for c in drc.calls], ["base", "new", "new", "base", "base", "new"])
        self.assertTrue(row["same"])
        self.assertEqual((row["base"]["pairs"], row["new"]["pairs"]), (100, 10))
        self.assertEqual((row["base"]["instructions"], row["new"]["instructions"]), (1000, 500))
        self.assertAlmostEqual(row["base"]["min_ms"], 4)
        self.assertAlmostEqual(row["base"]["median_ms"], 16)
        self.assertEqual(row["new"]["stages_ms"], {"sort": 1.0})
        self.assertIn("| b.kicad_pcb | --threads 1 | 1 | yes | 100 | 10 |", compare_builds.table([row]))
        self.assertIn("| 0.50 |", compare_builds.table([row]))

    def test_no_instruction_count_elsewhere(self):
        row = compare_builds.compare("base", "new", "b", [], 1, FakeDrc(), "Linux")
        self.assertIsNone(row["new"]["instructions"])
        self.assertTrue(compare_builds.table([row]).endswith("|  |"))

    def test_any_different_run_fails(self):
        with tempfile.TemporaryDirectory() as tmp:
            out = os.path.join(tmp, "r.json")
            argv = ["--base", "base", "--new", "new", "--runs", "3", "--threads", "1", "--threads", "4", "--json", out,
                    "--options=--keep-nets --no-creepage", "--options=", "b.kicad_pcb"]
            drc = FakeDrc(differs=2)
            code, text, err = self.main(argv, drc)
            self.assertEqual(code, 1)
            self.assertEqual(text.count("**NO**"), 1)
            self.assertIn("DIFFERENT REPORTS: b.kicad_pcb --threads 1 --keep-nets --no-creepage", err)
            with open(out, encoding="utf-8") as f:
                self.assertEqual([r["same"] for r in json.load(f)["rows"]], [False, True, True, True])
            self.assertEqual(self.main(argv, FakeDrc())[0], 0)

    def test_a_failed_run_is_an_error(self):
        with self.assertRaises(RuntimeError):
            compare_builds.main(["--base", "base", "--new", "new", "b"], FakeDrc(rc=1))

    def test_arguments(self):
        for argv in ([], ["--base", "x", "--new", "y"], ["--base", "x", "--new", "y", "--runs", "0", "b"]):
            with self.assertRaises(SystemExit):
                self.main(argv, FakeDrc())

    def test_the_high_voltage_board(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = os.path.join(tmp, "hv.kicad_pcb")
            self.assertEqual(self.main(["--write-high-voltage", path], None)[0], 0)
            with open(path, encoding="utf-8") as f:
                text = f.read()
            board = bench.parse_sexpr(text)
            kinds = [n[0] for n in board[1:] if isinstance(n, list)]
            self.assertEqual(kinds.count("segment"), 7000)
            self.assertEqual(kinds.count("via"), 840)
            self.assertEqual(text, compare_builds.high_voltage_board())  # the same each time
            self.assertNotEqual(text, compare_builds.high_voltage_board(seed=2))
            drc = FakeDrc()
            self.assertEqual(self.main(["--base", "base", "--new", "new", "--runs", "1", "--high-voltage"], drc)[0], 0)
            self.assertTrue(drc.calls[0][2].endswith("high_voltage.kicad_pcb"))

    @unittest.skipUnless(os.environ.get("HD_BIN"), "HD_BIN not set")
    def test_a_real_binary_is_the_same_as_itself(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = os.path.join(tmp, "hv.kicad_pcb")
            compare_builds.write_high_voltage(path, tracks=400)
            hd = os.path.abspath(os.environ["HD_BIN"])
            row = compare_builds.compare(hd, hd, path, ["--threads", "2"], 1)
            self.assertTrue(row["same"])
            self.assertGreater(row["findings"], 0)


if __name__ == "__main__":
    unittest.main()
