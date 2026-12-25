#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 Lee Farrand
"""Tests for tools/ipc_board_timing.py with fake kipy objects and real hyperdrc runs."""
import contextlib
import io
import json
import os
from pathlib import Path
import shutil
import sys
import tempfile
import types
import unittest
from unittest import mock

ROOT = Path(__file__).resolve().parent.parent.parent
sys.path.insert(0, str(ROOT / "tools"))
sys.path.insert(0, str(ROOT / "tests" / "python"))

import ipc_board_timing  # noqa: E402
from test_plugin import BOARD  # noqa: E402

BIN = os.environ.get("HD_BIN")


class FakeClock:
    def __init__(self, steps):
        self._steps = list(steps)
        self._now = 0.0

    def __call__(self):
        if self._steps:
            self._now += self._steps.pop(0)
        return self._now


class FakeBoard:
    def __init__(self, ipc_text=BOARD, saved_text=None, filename="jetson.kicad_pcb",
                 project_path="", has_get=True, has_save=True, save_accepts_overwrite=True,
                 save_writes=True):
        self.document = types.SimpleNamespace(
            board_filename=filename,
            project=types.SimpleNamespace(path=project_path) if project_path else None,
        )
        self._ipc_text = ipc_text
        self._saved_text = ipc_text if saved_text is None else saved_text
        self._save_writes = save_writes
        if has_get:
            self.get_as_string = lambda: self._ipc_text
        if has_save:
            if save_accepts_overwrite:
                self.save_copy = self._save_copy_kw
            else:
                self.save_copy = self._save_copy_pos

    def _save_copy_kw(self, path, overwrite=True):
        assert overwrite
        if self._save_writes:
            Path(path).write_text(self._saved_text, encoding="utf-8")

    def _save_copy_pos(self, path):
        if self._save_writes:
            Path(path).write_text(self._saved_text, encoding="utf-8")


class FakeKipy:
    def __init__(self, board=None):
        self._board = board
        self.calls = []
        self.pinged = 0

    def KiCad(self, **kwargs):
        self.calls.append(kwargs)
        parent = self

        class Client:
            def ping(self):
                parent.pinged += 1

            def get_board(self):
                return parent._board

        return Client()


class IpcBoardTimingTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.mkdtemp()

    def tearDown(self):
        shutil.rmtree(self.tmp)

    def test_connect_and_error_paths(self):
        with mock.patch.dict(sys.modules, {"kipy": None}):
            with self.assertRaises(RuntimeError) as cm:
                ipc_board_timing.connect_board(kipy_mod=None, env={})
            self.assertIn("kicad-python", str(cm.exception))

        k_none = FakeKipy(board=None)
        with self.assertRaises(RuntimeError) as cm:
            ipc_board_timing.connect_board(kipy_mod=k_none, socket_path="ipc:///tmp/a", token="t")
        self.assertIn("no board is open", str(cm.exception))
        self.assertEqual(k_none.calls, [{"socket_path": "ipc:///tmp/a", "kicad_token": "t"}])
        self.assertEqual(k_none.pinged, 1)

        # Invalid repeat, missing methods, empty text, and non-writing save_copy.
        b = FakeBoard()
        with self.assertRaises(ValueError):
            ipc_board_timing.time_get_as_string(b, repeat=0)
        with self.assertRaises(ValueError):
            ipc_board_timing.time_save_copy(b, repeat=0)
        with self.assertRaises(RuntimeError):
            ipc_board_timing.time_get_as_string(FakeBoard(has_get=False))
        with self.assertRaises(RuntimeError):
            ipc_board_timing.time_get_as_string(FakeBoard(ipc_text=""))
        with self.assertRaises(RuntimeError):
            ipc_board_timing.time_save_copy(FakeBoard(has_save=False))
        with self.assertRaises(RuntimeError):
            ipc_board_timing.time_save_copy(FakeBoard(save_writes=False))

    def test_timing_text_comparison_and_markdown(self):
        # 2 runs for get_as_string (0.2s, 0.1s) and 2 runs for save_copy (0.4s, 0.3s), positional save_copy fallback.
        clock = FakeClock([0.0, 0.2, 0.0, 0.1, 0.0, 0.4, 0.0, 0.3])
        b = FakeBoard(ipc_text=BOARD, saved_text=BOARD, save_accepts_overwrite=False)
        res = ipc_board_timing.run_benchmark(repeat=2, kipy_mod=FakeKipy(b), clock=clock, env={})
        self.assertEqual(res["get_as_string"]["best"], 0.1)
        self.assertEqual(res["get_as_string"]["median"], 0.15)
        self.assertEqual(res["save_copy"]["best"], 0.3)
        self.assertEqual(res["save_copy"]["median"], 0.35)
        self.assertTrue(res["text_compare"]["exact_match"])
        self.assertEqual(res["text_compare"]["diff_lines"], 0)
        md = ipc_board_timing.format_markdown(res)
        self.assertIn("jetson.kicad_pcb", md)
        self.assertIn("3.00x", md)
        self.assertIn("exact match", md)
        self.assertIn("not run", md)

        # Text differences count changed lines, and --no-save-copy without --saved leaves text_compare None.
        cmp_diff = ipc_board_timing.compare_texts(BOARD + "\n; extra\n", BOARD)
        self.assertFalse(cmp_diff["exact_match"])
        self.assertGreaterEqual(cmp_diff["diff_lines"], 1)

        res_only = ipc_board_timing.run_benchmark(
            repeat=1, include_save_copy=False, kipy_mod=FakeKipy(b), clock=FakeClock([0.0, 0.5]), env={},
        )
        self.assertIsNone(res_only["save_copy"])
        self.assertIsNone(res_only["text_compare"])
        md_only = ipc_board_timing.format_markdown(res_only)
        self.assertIn("n/a", md_only)
        self.assertIn("not compared", md_only)

        # Format markdown with differing text and differing reports.
        res_diff = dict(res)
        res_diff["text_compare"] = cmp_diff
        res_diff["hyperdrc_compare"] = {"exit_ipc": 2, "exit_saved": 0, "reports_equal": False, "error": "diff"}
        md_diff = ipc_board_timing.format_markdown(res_diff)
        self.assertIn("diff lines", md_diff)
        self.assertIn("DIFFER", md_diff)

    def test_compare_hyperdrc_reports_error_and_mismatch(self):
        fake_ok = mock.Mock(returncode=0, stdout='{"source":"a","seconds":0.1,"threads":1,"counts":{}}', stderr="")
        fake_diff = mock.Mock(returncode=2, stdout='{"source":"b","seconds":0.2,"threads":1,"counts":{"clearance":1}}', stderr="")
        fake_fail = mock.Mock(returncode=1, stdout="", stderr="parse boom")

        res_mismatch = ipc_board_timing.compare_hyperdrc_reports(
            "hd", BOARD, BOARD, run=mock.Mock(side_effect=[fake_ok, fake_diff]),
        )
        self.assertFalse(res_mismatch["reports_equal"])
        self.assertIn("differ", res_mismatch["error"])

        res_fail = ipc_board_timing.compare_hyperdrc_reports(
            "hd", BOARD, BOARD, run=mock.Mock(return_value=fake_fail),
        )
        self.assertFalse(res_fail["reports_equal"])
        self.assertIn("parse boom", res_fail["error"])

    def test_main_cli_options(self):
        with self.assertRaises(SystemExit) as cm:
            with contextlib.redirect_stderr(io.StringIO()):
                ipc_board_timing.main(["--repeat", "0"])
        self.assertEqual(cm.exception.code, 2)

        # Runtime error -> exit 1.
        err = io.StringIO()
        with mock.patch.object(ipc_board_timing, "run_benchmark", side_effect=RuntimeError("no kicad")), \
                contextlib.redirect_stderr(err):
            self.assertEqual(ipc_board_timing.main([]), 1)
        self.assertIn("no kicad", err.getvalue())

        sample = {
            "board": "b.kicad_pcb",
            "source": "b.kicad_pcb",
            "repeat": 1,
            "get_as_string": {"runs": [0.1], "best": 0.1, "median": 0.1, "bytes": 1000},
            "save_copy": {"runs": [0.2], "best": 0.2, "median": 0.2, "bytes": 1000},
            "text_compare": {"ipc_bytes": 1000, "saved_bytes": 1000, "exact_match": True, "diff_lines": 0},
            "hyperdrc_compare": {"exit_ipc": 0, "exit_saved": 0, "reports_equal": True, "error": ""},
        }
        # --json - prints JSON only.
        out = io.StringIO()
        with mock.patch.object(ipc_board_timing, "run_benchmark", return_value=sample), \
                contextlib.redirect_stdout(out):
            self.assertEqual(ipc_board_timing.main(["--json", "-"]), 0)
        self.assertEqual(json.loads(out.getvalue())["board"], "b.kicad_pcb")

        # --json FILE --markdown writes file AND prints table.
        json_file = os.path.join(self.tmp, "out.json")
        out2 = io.StringIO()
        with mock.patch.object(ipc_board_timing, "run_benchmark", return_value=sample), \
                contextlib.redirect_stdout(out2):
            self.assertEqual(ipc_board_timing.main(["--json", json_file, "--markdown"]), 0)
        self.assertTrue(os.path.isfile(json_file))
        self.assertIn("identical (exit 0)", out2.getvalue())

        # Differing hyperdrc_compare returns exit 1.
        bad_sample = dict(sample, hyperdrc_compare={"exit_ipc": 2, "exit_saved": 0, "reports_equal": False, "error": "mismatch"})
        err2 = io.StringIO()
        with mock.patch.object(ipc_board_timing, "run_benchmark", return_value=bad_sample), \
                contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(err2):
            self.assertEqual(ipc_board_timing.main([]), 1)
        self.assertIn("mismatch", err2.getvalue())

    @unittest.skipUnless(BIN, "HD_BIN is not set")
    def test_real_hyperdrc_report_parity(self):
        saved_pcb = os.path.join(self.tmp, "demo.kicad_pcb")
        saved_pro = os.path.join(self.tmp, "demo.kicad_pro")
        saved_dru = os.path.join(self.tmp, "demo.kicad_dru")
        Path(saved_pcb).write_text(BOARD, encoding="utf-8")
        Path(saved_pro).write_text('{"board":{"design_settings":{"rules":{"min_track_width":0.2}}}}', encoding="utf-8")
        Path(saved_dru).write_text('(version 1)\n(rule "w" (constraint track_width (min 0.2mm)))\n', encoding="utf-8")
        # Even if formatting differs by whitespace on the same line, HyperDRC reports must be identical.
        reformatted = BOARD.replace(" (net 2", "  (net 2")
        b = FakeBoard(ipc_text=reformatted, saved_text=BOARD, filename="demo.kicad_pcb", project_path=self.tmp)
        res = ipc_board_timing.run_benchmark(
            repeat=2,
            saved_path=saved_pcb,
            hyperdrc=BIN,
            kipy_mod=FakeKipy(b),
            env={},
        )
        self.assertFalse(res["text_compare"]["exact_match"])
        self.assertTrue(res["hyperdrc_compare"]["reports_equal"])
        self.assertEqual(res["hyperdrc_compare"]["exit_ipc"], 2)
        self.assertIn("identical (exit 2)", ipc_board_timing.format_markdown(res))


if __name__ == "__main__":
    unittest.main()
