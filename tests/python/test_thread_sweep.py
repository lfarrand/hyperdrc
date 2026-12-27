#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 Lee Farrand
"""Unit and end-to-end tests for tools/thread_sweep.py."""
import io
import json
import os
import platform
import subprocess
import sys
import tempfile
import unittest
from unittest import mock

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, os.path.join(ROOT, "tools"))
import thread_sweep  # noqa: E402

BIN = os.environ.get("HD_BIN")

FIXTURE_BOARD = """(kicad_pcb (version 20241229)
  (layers (0 "F.Cu" signal) (2 "B.Cu" signal) (25 "Edge.Cuts" user))
  (net 0 "")
  (net 1 "A")
  (net 2 "B")
  (gr_rect (start 0 0) (end 20 20) (stroke (width 0.1) (type solid)) (fill no) (layer "Edge.Cuts") (uuid "00000000-0000-4000-8000-000000000001"))
  (segment (start 2 2) (end 6 2) (width 0.2) (layer "F.Cu") (net 1) (uuid "00000000-0000-4000-8000-000000000002"))
  (segment (start 2 2.3) (end 6 2.3) (width 0.2) (layer "F.Cu") (net 2) (uuid "00000000-0000-4000-8000-000000000003"))
)
"""


def fake_report(threads, *, parse_s=0.100, build_s=0.050, narrow_s=0.080, extra_stage=None, violations=None):
    timing = {
        "total": parse_s + build_s + narrow_s + 0.005,
        "map_file": 0.005,
        "scan": 0.0 if threads == 1 else 0.004,
        "parse": parse_s,
        "build_board": build_s,
        "narrow_phase": narrow_s,
        "sort": 0.00001,
    }
    if extra_stage is not None:
        timing["custom_stage"] = extra_stage
    return {
        "seconds": narrow_s,
        "threads": threads,
        "timing": timing,
        "violations": violations if violations is not None else [{"type": "clearance"}],
    }


class HelperTests(unittest.TestCase):
    def test_parse_and_resolve_threads(self):
        self.assertEqual(thread_sweep.parse_threads("1,2,4,2,8"), [1, 2, 4, 8])
        self.assertEqual(thread_sweep.resolve_threads("1,4", None), [1, 4])
        self.assertEqual(thread_sweep.resolve_threads(None, 4), [1, 2, 3, 4])
        with mock.patch.object(os, "cpu_count", return_value=6):
            self.assertEqual(thread_sweep.resolve_threads(None, None), [1, 2, 4, 6])
        with mock.patch.object(os, "cpu_count", return_value=8):
            self.assertEqual(thread_sweep.resolve_threads(None, None), [1, 2, 4, 8])
        for bad in ("", "1,,2", "0", "-3", "abc"):
            with self.subTest(bad=bad):
                with self.assertRaises(ValueError):
                    thread_sweep.parse_threads(bad)
        with self.assertRaises(ValueError):
            thread_sweep.resolve_threads(None, 0)

    def test_order_stages_and_focus_thread(self):
        ordered = thread_sweep.order_stages({"zeta", "parse", "map_file", "alpha"})
        self.assertEqual(ordered, ["map_file", "parse", "alpha", "zeta"])
        self.assertEqual(thread_sweep.pick_focus_thread([1, 2, 4, 8, 16], 8), 8)
        self.assertEqual(thread_sweep.pick_focus_thread([1, 2, 4], 8), 4)
        self.assertEqual(thread_sweep.pick_focus_thread([12, 16], 8), 16)


class FakeBinaryTests(unittest.TestCase):
    def test_run_once_validation_and_errors(self):
        # Success with --all-track-errors
        seen = []
        def ok_runner(cmd, **kwargs):
            seen.append(cmd)
            return subprocess.CompletedProcess(cmd, 2, stdout=json.dumps(fake_report(2, extra_stage=0.002)), stderr="")
        res = thread_sweep.run_once("/bin/hd", "b.kicad_pcb", 2, all_track_errors=True, runner=ok_runner)
        self.assertIn("--all-track-errors", seen[0])
        self.assertAlmostEqual(res["stages_ms"]["custom_stage"], 2.0)

        error_cases = [
            (subprocess.CompletedProcess([], 1, stdout="", stderr="crash"), "exit 1"),
            (subprocess.CompletedProcess([], 0, stdout="{bad", stderr=""), "invalid JSON"),
            (subprocess.CompletedProcess([], 0, stdout="[]", stderr=""), "not a JSON object"),
            (subprocess.CompletedProcess([], 0, stdout=json.dumps({"timing": {"total": True}}), stderr=""), "lacks valid timing.total"),
            (subprocess.CompletedProcess([], 0, stdout=json.dumps({"timing": {"total": 0.1, "parse": "bad"}}), stderr=""), "non-numeric timing"),
        ]
        for proc, expected in error_cases:
            with self.subTest(expected=expected):
                with self.assertRaisesRegex(RuntimeError, expected):
                    thread_sweep.run_once("/bin/hd", "b.kicad_pcb", 1, runner=lambda *a, **kw: proc)

    def test_sweep_board_scaling_flags_and_determinism(self):
        with tempfile.TemporaryDirectory() as tmp:
            board = os.path.join(tmp, "demo.kicad_pcb")
            with open(board, "w", encoding="utf-8") as handle:
                handle.write(FIXTURE_BOARD)

            with self.assertRaises(FileNotFoundError):
                thread_sweep.sweep_board("/bin/hd", os.path.join(tmp, "missing.kicad_pcb"), [1, 2], 1)

            def scaling_runner(cmd, **kwargs):
                t = int(cmd[cmd.index("--threads") + 1])
                # parse scales linearly; build_board does NOT scale (stays 50 ms -> > 15% share at T=8)
                rep = fake_report(t, parse_s=0.160 / t, build_s=0.050, narrow_s=0.080 / t)
                return subprocess.CompletedProcess(cmd, 2, stdout=json.dumps(rep), stderr="")

            row = thread_sweep.sweep_board("/bin/hd", board, [1, 2, 4, 8], repeats=2, runner=scaling_runner)
            self.assertEqual(row["board"], "demo")
            self.assertEqual(row["baseline_threads"], 1)
            self.assertEqual(row["focus_threads"], 8)
            r1 = row["runs"][0]
            r8 = row["runs"][-1]
            self.assertAlmostEqual(r1["speedup"], 1.0)
            self.assertGreater(r8["speedup"], 2.5)
            flagged_names = [f["stage"] for f in row["flagged"]]
            self.assertIn("build_board", flagged_names)
            bb = next(f for f in row["flagged"] if f["stage"] == "build_board")
            self.assertTrue(bb["over_share_threshold"])
            self.assertTrue(bb["poor_scaling"])
            # Tiny stage (< 1% share) is ignored by flagging.
            self.assertNotIn("sort", flagged_names)

            # Report mismatch across threads raises RuntimeError.
            def mismatch_runner(cmd, **kwargs):
                t = int(cmd[cmd.index("--threads") + 1])
                rep = fake_report(t, violations=[] if t == 1 else [{"type": "clearance"}])
                return subprocess.CompletedProcess(cmd, 0 if t == 1 else 2, stdout=json.dumps(rep), stderr="")
            with self.assertRaisesRegex(RuntimeError, "report differed"):
                thread_sweep.sweep_board("/bin/hd", board, [1, 2], repeats=1, runner=mismatch_runner)

    def test_markdown_and_main_and_cli_errors(self):
        with tempfile.TemporaryDirectory() as tmp:
            fake_bin = os.path.join(tmp, "hyperdrc")
            with open(fake_bin, "w", encoding="utf-8") as handle:
                handle.write("#!/bin/sh\n")
            board = os.path.join(tmp, "demo.kicad_pcb")
            with open(board, "w", encoding="utf-8") as handle:
                handle.write(FIXTURE_BOARD)
            out_json = os.path.join(tmp, "sweep.json")
            out_md = os.path.join(tmp, "sweep.md")

            def fake_runner(cmd, **kwargs):
                if cmd[0] == "sysctl":
                    return subprocess.CompletedProcess(cmd, 0, stdout="Apple M5 Max\n", stderr="")
                if cmd[0] == "git":
                    return subprocess.CompletedProcess(cmd, 0, stdout="6771b35\n", stderr="")
                t = int(cmd[cmd.index("--threads") + 1])
                rep = fake_report(t, parse_s=0.100 / t, build_s=0.040, narrow_s=0.060 / t)
                return subprocess.CompletedProcess(cmd, 2, stdout=json.dumps(rep), stderr="")

            buf = io.StringIO()
            with mock.patch("sys.stdout", buf):
                rc = thread_sweep.main(
                    ["--hyperdrc", fake_bin, "--boards", board, "--threads", "1,4,8", "--repeats", "2",
                     "--json", out_json, "--markdown", out_md],
                    runner=fake_runner,
                )
            self.assertEqual(rc, 0)
            with open(out_json, encoding="utf-8") as handle:
                data = json.load(handle)
            self.assertEqual(data["commit"], "6771b35")
            self.assertEqual(data["threads"], [1, 4, 8])
            with open(out_md, encoding="utf-8") as handle:
                md = handle.read()
            self.assertIn("### demo", md)
            self.assertIn("`build_board`", md)
            self.assertIn("Commit: `6771b35`", md)

            # Single-thread run produces "No non-scaling stages flagged" when threshold is high
            buf2 = io.StringIO()
            with mock.patch("sys.stdout", buf2):
                rc2 = thread_sweep.main(
                    ["--hyperdrc", fake_bin, board, "--threads", "1", "--repeats", "1",
                     "--share-threshold", "99.0", "--markdown", "-"],
                    runner=fake_runner,
                )
            self.assertEqual(rc2, 0)
            self.assertIn("No non-scaling stages flagged", buf2.getvalue())

            # CLI error branches
            err = io.StringIO()
            with mock.patch("sys.stderr", err):
                self.assertEqual(thread_sweep.main(["--hyperdrc", fake_bin, "--repeats", "0"]), 1)
                self.assertEqual(thread_sweep.main(["--hyperdrc", os.path.join(tmp, "nope")]), 1)
                self.assertEqual(thread_sweep.main(["--hyperdrc", fake_bin, "--threads", "0"]), 1)
                self.assertEqual(thread_sweep.main(["--hyperdrc", fake_bin]), 1)
                self.assertEqual(thread_sweep.main(["--hyperdrc", fake_bin, os.path.join(tmp, "missing.kicad_pcb")]), 1)
            self.assertIn("--repeats", err.getvalue())
            self.assertIn("hyperdrc binary not found", err.getvalue())
            self.assertIn("thread count must be at least 1", err.getvalue())
            self.assertIn("no boards given", err.getvalue())
            self.assertIn("board file not found", err.getvalue())

            # demo_boards discovery & --demos flag
            empty_root = os.path.join(tmp, "empty_demos")
            os.makedirs(empty_root)
            demo_root = os.path.join(tmp, "demos")
            j_dir = os.path.join(demo_root, "jetson-agx-thor-baseboard")
            os.makedirs(j_dir)
            j_path = os.path.join(j_dir, "jetson-agx-thor-baseboard.kicad_pcb")
            with open(j_path, "w", encoding="utf-8") as handle:
                handle.write(FIXTURE_BOARD)
            self.assertEqual(thread_sweep.demo_boards([os.path.join(tmp, "none"), empty_root, demo_root]), [j_path])
            self.assertEqual(thread_sweep.demo_boards([os.path.join(tmp, "none"), empty_root]), [])
            with mock.patch.object(thread_sweep, "demo_boards", return_value=[j_path]), mock.patch("sys.stdout", io.StringIO()):
                self.assertEqual(
                    thread_sweep.main(["--hyperdrc", fake_bin, "--demos", "--threads", "1", "--repeats", "1"], runner=fake_runner),
                    0,
                )

        # Environment helper fallbacks
        def fail_runner(*args, **kwargs):
            raise OSError("missing")

        def nonzero_runner(cmd, **kwargs):
            return subprocess.CompletedProcess(cmd, 1, stdout="", stderr="err")

        self.assertIsNone(thread_sweep.git_commit(runner=fail_runner))
        self.assertIsNone(thread_sweep.git_commit(runner=nonzero_runner))
        self.assertTrue(thread_sweep.processor_name(runner=fail_runner))
        self.assertTrue(thread_sweep.processor_name(runner=nonzero_runner))
        with mock.patch.object(platform, "system", return_value="Linux"):
            self.assertTrue(thread_sweep.processor_name(runner=fail_runner))
        with mock.patch.object(os, "getloadavg", side_effect=OSError("unsupported"), create=True):
            self.assertIsNone(thread_sweep.load_average())


@unittest.skipUnless(BIN, "HD_BIN is not set")
class RealBinaryEndToEndTests(unittest.TestCase):
    def test_real_hyperdrc_end_to_end(self):
        with tempfile.TemporaryDirectory() as tmp:
            board = os.path.join(tmp, "fixture.kicad_pcb")
            with open(board, "w", encoding="utf-8") as handle:
                handle.write(FIXTURE_BOARD)
            out_json = os.path.join(tmp, "e2e.json")
            out_md = os.path.join(tmp, "e2e.md")
            buf = io.StringIO()
            with mock.patch("sys.stdout", buf):
                rc = thread_sweep.main([
                    "--hyperdrc", BIN,
                    "--boards", board,
                    "--threads", "1,2",
                    "--repeats", "2",
                    "--all-track-errors",
                    "--json", out_json,
                    "--markdown", out_md,
                ])
            self.assertEqual(rc, 0)
            with open(out_json, encoding="utf-8") as handle:
                data = json.load(handle)
            self.assertEqual(len(data["boards"]), 1)
            row = data["boards"][0]
            self.assertEqual(row["board"], "fixture")
            self.assertEqual([r["threads"] for r in row["runs"]], [1, 2])
            self.assertGreaterEqual(row["runs"][0]["total_median_ms"], 0.0)


if __name__ == "__main__":
    unittest.main()
