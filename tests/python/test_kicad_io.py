#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 Lee Farrand
"""Tests for tools/kicad_io_timing.py with a fake pcbnew module: runs without KiCad."""
import io
import json
import os
import shutil
import sys
import tempfile
import unittest
from contextlib import redirect_stderr, redirect_stdout
from unittest import mock

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, os.path.join(ROOT, "tools"))
import kicad_io_timing as kio  # noqa: E402


class FakeBoard:
    def __init__(self, path):
        self.path = path


class FakePcbnew:
    """LoadBoard and SaveBoard as KiCad's module has them; can be told to fail."""

    def __init__(self, load_none=(), save_false=(), save_nothing=(), raise_on=()):
        self.load_none, self.save_false, self.save_nothing, self.raise_on = load_none, save_false, save_nothing, raise_on
        self.loaded, self.saved = [], []

    def LoadBoard(self, path):  # noqa: N802  (KiCad's name)
        self.loaded.append(path)
        if os.path.basename(path) in self.raise_on:
            raise IOError("Failed to load board")
        if os.path.basename(path) in self.load_none:
            return None
        return FakeBoard(path)

    def SaveBoard(self, path, board):  # noqa: N802
        self.saved.append(path)
        name = os.path.basename(board.path)
        if name in self.save_false:
            return False
        if name not in self.save_nothing:
            with open(path, "w") as f:
                f.write("(kicad_pcb)")
        return True


def ticking(step=0.5):
    """A clock that advances by `step` on every call."""
    t = [0.0]

    def clock():
        t[0] += step
        return t[0]
    return clock


class TimingTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.mkdtemp()
        self.board = os.path.join(self.tmp, "b.kicad_pcb")
        with open(self.board, "w") as f:
            f.write("(kicad_pcb (version 20241229))" + " " * 1000)

    def tearDown(self):
        shutil.rmtree(self.tmp)

    def test_time_board_best_of_runs_and_input_untouched(self):
        pc = FakePcbnew()
        before = open(self.board).read()
        row = kio.time_board(pc, self.board, repeat=3, clock=ticking())
        self.assertEqual(row["board"], "b")
        self.assertEqual(row["path"], self.board)
        self.assertEqual(len(row["load_runs"]), 3)
        self.assertEqual(len(row["save_runs"]), 3)
        self.assertEqual(row["load_s"], 0.5)   # each timed span is one tick
        self.assertEqual(row["save_s"], 0.5)
        self.assertAlmostEqual(row["mb"], len(before) / 1e6)
        self.assertEqual(pc.loaded, [self.board] * 3)
        self.assertTrue(all(os.path.dirname(p) != self.tmp for p in pc.saved))  # never next to the input
        self.assertTrue(all(not os.path.exists(os.path.dirname(p)) for p in pc.saved))  # cleaned up
        self.assertEqual(open(self.board).read(), before)
        # repeat below 1 still runs once
        self.assertEqual(len(kio.time_board(pc, self.board, repeat=0, clock=ticking())["load_runs"]), 1)

    def test_time_board_uses_the_real_clock_by_default(self):
        row = kio.time_board(FakePcbnew(), self.board)
        self.assertGreaterEqual(row["load_s"], 0)
        self.assertEqual(len(row["save_runs"]), 1)

    def test_failures(self):
        with self.assertRaisesRegex(RuntimeError, "could not load"):
            kio.time_board(FakePcbnew(load_none={"b.kicad_pcb"}), self.board)
        with self.assertRaisesRegex(RuntimeError, "could not save"):
            kio.time_board(FakePcbnew(save_false={"b.kicad_pcb"}), self.board)
        with self.assertRaisesRegex(RuntimeError, "could not save"):
            kio.time_board(FakePcbnew(save_nothing={"b.kicad_pcb"}), self.board)

    def test_table(self):
        t = kio.table([{"board": "b", "mb": 84.8, "load_s": 12.345, "save_s": 6.0},
                       {"board": "x", "error": "KiCad could not load x"}]).splitlines()
        self.assertEqual(t[0], "| Board | File (MB) | KiCad load (s) | KiCad save (s) |")
        self.assertEqual(t[2], "| b | 84.8 | 12.35 | 6.00 |")
        self.assertEqual(t[3], "| x | | error: KiCad could not load x | |")

    def test_main(self):
        js = os.path.join(self.tmp, "io.json")
        out = io.StringIO()
        with redirect_stdout(out):
            rc = kio.main([self.board, "--repeat", "2", "--json", js], pcbnew=FakePcbnew(), clock=ticking(0.25))
        self.assertEqual(rc, 0)
        self.assertIn("| b | 0.0 | 0.25 | 0.25 |", out.getvalue())
        with open(js) as f:
            rows = json.load(f)["rows"]
        self.assertEqual(len(rows[0]["load_runs"]), 2)

        # one board fails (KiCad raises): the others are still timed, and the exit code is 1
        other = os.path.join(self.tmp, "bad.kicad_pcb")
        with open(other, "w") as f:
            f.write("x")
        out = io.StringIO()
        with redirect_stdout(out):
            rc = kio.main([other, self.board], pcbnew=FakePcbnew(raise_on={"bad.kicad_pcb"}))
        self.assertEqual(rc, 1)
        self.assertIn("| bad | | error: Failed to load board | |", out.getvalue())
        self.assertIn("| b | ", out.getvalue())

    def test_main_usage_and_demos(self):
        with redirect_stderr(io.StringIO()), self.assertRaises(SystemExit):
            kio.main([], pcbnew=FakePcbnew())
        with redirect_stderr(io.StringIO()), self.assertRaises(SystemExit):
            kio.main([self.board, "--repeat", "0"], pcbnew=FakePcbnew())
        with mock.patch.object(kio.bench, "demo_boards", return_value=[self.board]), redirect_stdout(io.StringIO()):
            self.assertEqual(kio.main(["--demos"], pcbnew=FakePcbnew()), 0)
        with mock.patch.object(kio.bench, "demo_boards", return_value=[]), \
                redirect_stderr(io.StringIO()), self.assertRaises(SystemExit):
            kio.main(["--demos"], pcbnew=FakePcbnew())

    def test_main_without_kicad(self):
        err = io.StringIO()
        with mock.patch.object(kio, "import_pcbnew", side_effect=ImportError("No module named 'pcbnew'")), \
                redirect_stderr(err):
            self.assertEqual(kio.main([self.board]), 1)
        self.assertIn("KiCad's Python module is not available", err.getvalue())
        # with the module importable (a fake one installed as pcbnew), main finds it itself
        fake = FakePcbnew()
        with mock.patch.dict(sys.modules, {"pcbnew": fake}), redirect_stdout(io.StringIO()):
            self.assertEqual(kio.main([self.board, "--repeat", "1"]), 0)
        self.assertEqual(fake.loaded, [self.board])

    def test_main_reads_sys_argv(self):
        with mock.patch.object(sys, "argv", ["kicad_io_timing.py", self.board]), redirect_stdout(io.StringIO()):
            self.assertEqual(kio.main(pcbnew=FakePcbnew()), 0)


if __name__ == "__main__":
    unittest.main()
