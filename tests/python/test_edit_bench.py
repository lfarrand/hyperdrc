#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 Lee Farrand
"""Unit and end-to-end tests for tools/edit_bench.py."""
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
import edit_bench  # noqa: E402

BIN = os.environ.get("HD_BIN")

SAMPLE_BOARD = """(kicad_pcb (version 20241229) (generator "test \\"quoted\\" (paren)")
  (layers
    (0 "F.Cu" signal)
    (2 "B.Cu" signal)
    (25 "Edge.Cuts" user)
  )
  (net 0 "")
  (net 1 "SIG")
  (gr_rect (start 0 0) (end 40 40) (stroke (width 0.1) (type solid)) (fill no) (layer "Edge.Cuts") (uuid "00000000-0000-4000-8000-000000000001"))
  (segment (start 2 2) (end 6 2) (width 0.2) (layer "F.Cu") (net 1) (uuid "00000000-0000-4000-8000-000000000002"))
  (via (at 6 2) (size 0.6) (drill 0.3) (layers "F.Cu" "B.Cu") (net 1) (uuid "00000000-0000-4000-8000-000000000003"))
  (footprint "R_0603" (layer "F.Cu") (at 20 20) (uuid "00000000-0000-4000-8000-000000000004")
    (pad "1" smd rect (at 0 0) (size 1 1) (layers "F.Cu") (net 1 "SIG") (uuid "00000000-0000-4000-8000-000000000005"))
  )
  (footprint "R_0603" (layer "F.Cu") (at 25 20) (uuid "00000000-0000-4000-8000-000000000006")
    (pad "1" smd rect (at 0 0) (size 1 1) (layers "F.Cu") (net 1 "SIG") (uuid "00000000-0000-4000-8000-000000000007"))
  )
  (zone (net 0) (layer "F.Cu") (uuid "00000000-0000-4000-8000-000000000008")
    (keepout (tracks not_allowed))
    (polygon (pts (xy 30 30) (xy 35 30) (xy 35 35) (xy 30 35)))
  )
  (zone (net 1) (net_name "SIG") (layer "F.Cu") (uuid "00000000-0000-4000-8000-000000000009")
    (hatch edge 0.5)
    (connect_pads yes (clearance 0.2))
    (min_thickness 0.2)
    (fill yes)
    (polygon (pts (xy 15 10) (xy 30 10) (xy 30 15) (xy 15 15)))
    (filled_polygon (layer "F.Cu") (pts (xy 15 10) (xy 30 10) (xy 30 15) (xy 15 15)))
  )
)
"""


class FakeServeProcess:
    """In-memory stand-in for a `hyperdrc --serve` subprocess."""

    def __init__(self, handler, exit_code=0, stderr_text=""):
        self.handler = handler
        self.exit_code = exit_code
        self.killed = False
        self.requests = []
        self.contents = []
        self._replies = []
        self._closed_stdin = False
        self.stderr = io.StringIO(stderr_text)
        self.stdin = _FakeStdin(self)
        self.stdout = _FakeStdout(self)

    def _on_line(self, line):
        self.requests.append(line)
        try:
            req = json.loads(line)
            path = req.get("input")
            if path and os.path.isfile(path):
                with open(path, "r", encoding="utf-8") as handle:
                    self.contents.append(handle.read())
            else:
                self.contents.append(None)
        except json.JSONDecodeError:
            self.contents.append(None)
        self._replies.append(self.handler(len(self.requests) - 1, line, self.contents[-1]))

    def wait(self, timeout=None):
        return self.exit_code

    def kill(self):
        self.killed = True


class _FakeStdin:
    def __init__(self, proc):
        self._proc = proc
        self._buf = ""
        self.closed = False

    def write(self, data):
        if self._proc.handler == "stdin_error":
            raise OSError("broken pipe")
        self._buf += data
        while "\n" in self._buf:
            line, self._buf = self._buf.split("\n", 1)
            self._proc._on_line(line)

    def flush(self):
        pass

    def close(self):
        self.closed = True


class _FakeStdout:
    def __init__(self, proc):
        self._proc = proc
        self.closed = False

    def readline(self):
        if self._proc._replies:
            return self._proc._replies.pop(0)
        return ""

    def close(self):
        self.closed = True


class HelperTests(unittest.TestCase):
    def test_format_coord(self):
        self.assertEqual(edit_bench.format_coord(0.0), "0")
        self.assertEqual(edit_bench.format_coord(-0.0), "0")
        self.assertEqual(edit_bench.format_coord(10.125), "10.125")
        self.assertEqual(edit_bench.format_coord(-3.5), "-3.5")
        self.assertEqual(edit_bench.format_coord(4.0), "4")

    def test_percentile(self):
        self.assertAlmostEqual(edit_bench.percentile([7.5], 50), 7.5)
        self.assertAlmostEqual(edit_bench.percentile([7.5], 95), 7.5)
        self.assertAlmostEqual(edit_bench.percentile([10, 20, 30, 40], 50), 25.0)
        self.assertAlmostEqual(edit_bench.percentile([1, 2, 3, 4, 5, 6, 7, 8, 9, 10], 50), 5.5)
        self.assertAlmostEqual(edit_bench.percentile([1, 2, 3, 4, 5, 6, 7, 8, 9, 10], 95), 9.55)
        with self.assertRaises(ValueError):
            edit_bench.percentile([], 50)

    def test_scan_board_and_edits(self):
        scan = edit_bench.scan_board(SAMPLE_BOARD, max_footprints=2)
        self.assertEqual(scan["via_layers"], ("F.Cu", "B.Cu"))
        self.assertEqual(len(scan["footprints"]), 2)

        moved0 = edit_bench.edit_move_track(SAMPLE_BOARD, scan, 0)
        moved1 = edit_bench.edit_move_track(SAMPLE_BOARD, scan, 1)
        self.assertIn("(start 2.125 2)", moved0)
        self.assertIn("(end 6.125 2)", moved0)
        self.assertIn("(start 2.25 2)", moved1)
        self.assertNotEqual(moved0, moved1)

        added = edit_bench.edit_add_via(SAMPLE_BOARD, scan, 1)
        self.assertIn("00000000-0000-4000-8000-ed1700000001", added)
        self.assertIn("00000000-0000-4000-8000-ed1700000002", added)
        self.assertEqual(added.count('(via '), 3)

        del1 = edit_bench.edit_delete_footprint(SAMPLE_BOARD, scan, 1)
        self.assertNotIn("00000000-0000-4000-8000-000000000004", del1)
        self.assertIn("00000000-0000-4000-8000-000000000006", del1)
        del2 = edit_bench.edit_delete_footprint(SAMPLE_BOARD, scan, 2)
        self.assertNotIn("00000000-0000-4000-8000-000000000006", del2)

        ref0 = edit_bench.edit_zone_refill(SAMPLE_BOARD, scan, 0)
        ref1 = edit_bench.edit_zone_refill(SAMPLE_BOARD, scan, 1)
        self.assertIn("(xy 15.05 10)", ref0)
        self.assertIn("(xy 30.05 10)", ref0)
        self.assertIn("(xy 15.1 10)", ref1)
        self.assertNotEqual(len(ref0), len(ref1))

    def test_scan_board_layer_fallbacks_and_legacy_module(self):
        # No via: uses first and last copper layer from (layers ...)
        two_layer = """(kicad_pcb (version 20241229)
          (layers (0 "F.Cu" signal) (4 "In1.Cu" signal) (2 "B.Cu" signal))
          (segment (start 0 0) (end 1 0) (width 0.2) (layer "F.Cu"))
          (module "M" (layer "F.Cu"))
          (zone (filled_polygon (pts (xy 0 0) (xy 1 0) (xy 1 1)))))"""
        scan = edit_bench.scan_board(two_layer, max_footprints=1)
        self.assertEqual(scan["via_layers"], ("F.Cu", "B.Cu"))
        self.assertEqual(len(scan["footprints"]), 1)

        # Single copper layer fallback
        one_layer = """(kicad_pcb (version 20241229)
          (layers (0 "F.Cu" signal))
          (segment (start 0 0) (end 1 0) (width 0.2) (layer "F.Cu"))
          (footprint "F" (layer "F.Cu"))
          (zone (filled_polygon (pts (xy 0 0) (xy 1 0) (xy 1 1)))))"""
        self.assertEqual(edit_bench.scan_board(one_layer, max_footprints=1)["via_layers"], ("F.Cu", "F.Cu"))

        # No layers block fallback
        no_layers = """(kicad_pcb (version 20241229)
          (segment (start 0 0) (end 1 0) (width 0.2) (layer "F.Cu"))
          (footprint "F" (layer "F.Cu"))
          (zone (filled_polygon (pts (xy 0 0) (xy 1 0) (xy 1 1)))))"""
        self.assertEqual(edit_bench.scan_board(no_layers, max_footprints=1)["via_layers"], ("F.Cu", "B.Cu"))

    def test_scan_board_errors(self):
        cases = [
            ("not a board", "does not start"),
            ("(kicad_pcb (segment (start 0 0))", "unclosed"),
            ("(kicad_pcb (segment (start 0 0) (end 1 0))", "unclosed"),
            ("(kicad_pcb ", "no closing"),
            ("(kicad_pcb (footprint \"A\") (zone (filled_polygon (pts (xy 0 0)))))", "no top-level segment"),
            ("(kicad_pcb (segment (start 0 0) (end 1 0)) (zone (filled_polygon (pts (xy 0 0)))))", "no top-level footprint"),
            ("(kicad_pcb (segment (start 0 0) (end 1 0)) (footprint \"A\"))", "no top-level filled zone"),
        ]
        for text, expected in cases:
            with self.subTest(text=text):
                with self.assertRaisesRegex(ValueError, expected):
                    edit_bench.scan_board(text, max_footprints=2)

    def test_scan_board_breaks_on_trailing_text_after_close(self):
        # Closing ')' before end of string stops scanning at top-level close, and
        # top-level strings, whitespace after '(', and vias without layers are handled.
        text = """(kicad_pcb "top_str" (version 20241229)
          (  segment (start 0 0) (end 1 0))
          (via (at 0 0) (size 0.5))
          (footprint "F")
          (zone (filled_polygon (pts (xy 0 0) (xy 1 0) (xy 1 1)))))   """
        scan = edit_bench.scan_board(text, max_footprints=5)
        self.assertEqual(text[scan["board_end"]], ")")
        self.assertEqual(scan["via_layers"], ("F.Cu", "B.Cu"))


def _v1_handler(check_reply):
    """Wrap a `check` reply builder with protocol v1 `hello` and `quit` handling."""
    def handler(idx, line, content):
        req = json.loads(line)
        op = req.get("op")
        if op == "hello":
            return json.dumps({"ok": True, "op": "hello", "version": 1, "hyperdrc_version": "0.1.0"}) + "\n"
        if op == "quit":
            return json.dumps({"ok": True, "op": "quit"}) + "\n"
        return check_reply(idx, line, content)
    return handler


class FakeServeTests(unittest.TestCase):
    def _make_board(self, directory, text=SAMPLE_BOARD, with_siblings=True):
        board = os.path.join(directory, "demo.kicad_pcb")
        with open(board, "w", encoding="utf-8") as handle:
            handle.write(text)
        if with_siblings:
            with open(os.path.join(directory, "demo.kicad_pro"), "w", encoding="utf-8") as handle:
                handle.write("{}\n")
            with open(os.path.join(directory, "demo.kicad_dru"), "w", encoding="utf-8") as handle:
                handle.write("(version 1)\n")
        return board

    def test_benchmark_board_with_fake_serve_and_footprint_cycle(self):
        with tempfile.TemporaryDirectory() as tmp:
            board = self._make_board(tmp)
            seen_cmds = []
            procs = []

            def fake_popen(cmd, **kwargs):
                seen_cmds.append(cmd)
                def check_reply(idx, _line, _content):
                    sec = 0.010 + idx * 0.001
                    return json.dumps({
                        "ok": True,
                        "op": "check",
                        "exit_code": 2,
                        "report": {
                            "seconds": sec,
                            "timing": {"total": sec + 0.002},
                            "violations": [{"type": "clearance"}],
                        },
                    }) + "\n"
                proc = FakeServeProcess(_v1_handler(check_reply))
                procs.append(proc)
                return proc

            # repeats=3 on a 2-footprint board exercises the delete_footprint reset cycle!
            row = edit_bench.benchmark_board(
                "/fake/hyperdrc", board, repeats=3, threads=4, all_track_errors=True, popen=fake_popen
            )
            self.assertEqual(seen_cmds[0], ["/fake/hyperdrc", "--serve", "--timing", "--threads", "4", "--all-track-errors"])
            self.assertEqual(row["board"], "demo")
            self.assertEqual(row["initial"]["findings"], 1)
            # 1 hello + 1 init + 3 move + 1 reset + 3 via + 1 reset + (2 del + 1 cycle reset + 1 del) + 1 reset + 3 refill + 1 quit = 19
            self.assertEqual(len(procs[0].requests), 19)
            self.assertEqual(json.loads(procs[0].requests[0]), {"op": "hello", "version": 1})
            self.assertEqual(json.loads(procs[0].requests[-1]), {"op": "quit"})
            for kind in edit_bench.EDIT_TYPES:
                stats = row["edits"][kind]
                self.assertEqual(stats["samples"], 3)
                self.assertGreaterEqual(stats["wall_p95_ms"], stats["wall_median_ms"])
                self.assertGreaterEqual(stats["check_p95_ms"], stats["check_median_ms"])
                self.assertIsNotNone(stats["total_median_ms"])
                self.assertIsNotNone(stats["total_p95_ms"])
            # Original file untouched.
            with open(board, "r", encoding="utf-8") as handle:
                self.assertEqual(handle.read(), SAMPLE_BOARD)

    def test_send_check_protocol_errors_and_no_timing(self):
        # Missing timing field produces total_ms=None.
        proc = FakeServeProcess(
            lambda *_: json.dumps({"ok": True, "op": "check", "exit_code": 0, "report": {"seconds": 0.005, "violations": []}}) + "\n"
        )
        sample = edit_bench.send_check(proc, "/tmp/b.kicad_pcb")
        self.assertIsNone(sample["total_ms"])
        self.assertAlmostEqual(sample["check_ms"], 5.0)

        error_cases = [
            ("stdin_error", "serve stdin failed"),
            (lambda *_: "", "exited unexpectedly"),
            (lambda *_: "{bad json\n", "invalid JSON"),
            (lambda *_: "[]\n", "not a JSON object"),
            (lambda *_: json.dumps({"ok": False, "exit_code": 1, "code": "check_failed", "error": "boom"}) + "\n", "serve returned error: boom"),
            (lambda *_: json.dumps({"op": "check", "exit_code": 0, "report": {"seconds": 0.01}}) + "\n", "lacks ok=true"),
            (lambda *_: json.dumps({"ok": True, "op": "hello", "exit_code": 0, "report": {"seconds": 0.01}}) + "\n", "unexpected serve check op"),
            (lambda *_: json.dumps({"ok": True, "op": "check", "exit_code": 64, "report": {"seconds": 0.01}}) + "\n", "unexpected serve exit_code"),
            (lambda *_: json.dumps({"ok": True, "op": "check", "exit_code": False, "report": {"seconds": 0.01}}) + "\n", "unexpected serve exit_code"),
            (lambda *_: json.dumps({"ok": True, "op": "check", "exit_code": 0, "report": {"seconds": True}}) + "\n", "lacks a valid report"),
            (lambda *_: json.dumps({"ok": True, "op": "check", "exit_code": 0, "report": {}}) + "\n", "lacks a valid report"),
        ]
        for handler, expected in error_cases:
            with self.subTest(expected=expected):
                p = FakeServeProcess(handler, stderr_text="fatal")
                with self.assertRaisesRegex(RuntimeError, expected):
                    edit_bench.send_check(p, "/tmp/b.kicad_pcb")

        with self.assertRaisesRegex(RuntimeError, "unexpected serve hello reply"):
            edit_bench.send_hello(FakeServeProcess(lambda *_: json.dumps({"ok": True, "op": "hello", "version": 2}) + "\n"))
        with self.assertRaisesRegex(RuntimeError, "unexpected serve quit reply"):
            edit_bench.send_quit(FakeServeProcess(lambda *_: json.dumps({"ok": True, "op": "check"}) + "\n"))

    def test_benchmark_board_kills_child_on_error_and_nonzero_exit(self):
        with tempfile.TemporaryDirectory() as tmp:
            board = self._make_board(tmp, with_siblings=False)
            with self.assertRaises(FileNotFoundError):
                edit_bench.benchmark_board("/fake/hyperdrc", os.path.join(tmp, "missing.kicad_pcb"), repeats=1)

            # Error mid-run kills child
            killed_procs = []
            def popen_fail(cmd, **kwargs):
                p = FakeServeProcess(_v1_handler(lambda *_: json.dumps({"ok": False, "exit_code": 1, "code": "check_failed", "error": "parse error"}) + "\n"))
                killed_procs.append(p)
                return p
            with self.assertRaisesRegex(RuntimeError, "parse error"):
                edit_bench.benchmark_board("/fake/hyperdrc", board, repeats=1, popen=popen_fail)
            self.assertTrue(killed_procs[0].killed)

            # Non-zero exit on clean stdin close
            def popen_bad_rc(cmd, **kwargs):
                return FakeServeProcess(
                    _v1_handler(lambda *_: json.dumps({"ok": True, "op": "check", "exit_code": 0, "report": {"seconds": 0.001, "violations": []}}) + "\n"),
                    exit_code=2,
                    stderr_text="bad exit",
                )
            with self.assertRaisesRegex(RuntimeError, "serve exited with code 2"):
                edit_bench.benchmark_board("/fake/hyperdrc", board, repeats=1, popen=popen_bad_rc)

    def test_record_hooks_and_markdown_and_main(self):
        with tempfile.TemporaryDirectory() as tmp:
            fake_bin = os.path.join(tmp, "hyperdrc")
            with open(fake_bin, "w", encoding="utf-8") as handle:
                handle.write("#!/bin/sh\n")
            board = self._make_board(tmp)
            out_json = os.path.join(tmp, "out.json")
            out_md = os.path.join(tmp, "out.md")

            def fake_popen(cmd, **kwargs):
                return FakeServeProcess(
                    _v1_handler(lambda idx, *_: json.dumps({
                        "ok": True,
                        "op": "check",
                        "exit_code": 0,
                        "report": {"seconds": 0.002 + idx * 0.001, "timing": {"total": 0.004 + idx * 0.001}, "violations": []},
                    }) + "\n")
                )

            def fake_runner(cmd, **kwargs):
                if cmd[0] == "sysctl":
                    return subprocess.CompletedProcess(cmd, 0, stdout="Apple M5 Max\n", stderr="")
                return subprocess.CompletedProcess(cmd, 0, stdout="f2f4c4b\n", stderr="")

            buf = io.StringIO()
            with mock.patch("sys.stdout", buf):
                rc = edit_bench.main(
                    ["--hyperdrc", fake_bin, "--boards", board, "--repeats", "2", "--threads", "2",
                     "--json", out_json, "--markdown", out_md],
                    popen=fake_popen,
                    runner=fake_runner,
                )
            self.assertEqual(rc, 0)
            with open(out_json, encoding="utf-8") as handle:
                data = json.load(handle)
            self.assertEqual(data["schema_version"], 1)
            self.assertEqual(data["commit"], "f2f4c4b")
            self.assertEqual(data["repeats"], 2)
            self.assertIn("demo", data["bench_record"])
            for kind in edit_bench.EDIT_TYPES:
                self.assertIn(kind, data["bench_record"]["demo"])

            base_rec = {"commit": "f2f4c4b", "stages": {}}
            merged = edit_bench.merge_into_record(base_rec, data)
            self.assertNotIn("edit_loop", base_rec)
            self.assertEqual(merged["edit_loop"]["boards"], data["bench_record"])

            with open(out_md, encoding="utf-8") as handle:
                md_text = handle.read()
            self.assertIn("| demo | Move a track |", md_text)
            self.assertIn("| demo | Zone refill |", md_text)
            self.assertIn("Commit: `f2f4c4b`", md_text)

    def test_cli_validation_and_env_helpers(self):
        with tempfile.TemporaryDirectory() as tmp:
            fake_bin = os.path.join(tmp, "hyperdrc")
            with open(fake_bin, "w", encoding="utf-8") as handle:
                handle.write("")

            err = io.StringIO()
            with mock.patch("sys.stderr", err):
                self.assertEqual(edit_bench.main(["--hyperdrc", fake_bin, "--repeats", "0"]), 1)
                self.assertEqual(edit_bench.main(["--hyperdrc", fake_bin, "--threads", "-1"]), 1)
                self.assertEqual(edit_bench.main(["--hyperdrc", os.path.join(tmp, "nope")]), 1)
                self.assertEqual(edit_bench.main(["--hyperdrc", fake_bin]), 1)
                self.assertEqual(edit_bench.main(["--hyperdrc", fake_bin, os.path.join(tmp, "missing.kicad_pcb")]), 1)
            self.assertIn("--repeats", err.getvalue())
            self.assertIn("--threads", err.getvalue())
            self.assertIn("hyperdrc binary not found", err.getvalue())
            self.assertIn("no boards given", err.getvalue())
            self.assertIn("board file not found", err.getvalue())

            # demo_boards discovery (missing dir, empty dir, populated dir)
            empty_root = os.path.join(tmp, "empty_demos")
            os.makedirs(empty_root)
            demo_root = os.path.join(tmp, "demos")
            j_dir = os.path.join(demo_root, "jetson-agx-thor-baseboard")
            os.makedirs(j_dir)
            j_path = os.path.join(j_dir, "jetson-agx-thor-baseboard.kicad_pcb")
            with open(j_path, "w", encoding="utf-8") as handle:
                handle.write(SAMPLE_BOARD)
            self.assertEqual(edit_bench.demo_boards([os.path.join(tmp, "none"), empty_root, demo_root]), [j_path])
            self.assertEqual(edit_bench.demo_boards([os.path.join(tmp, "none"), empty_root]), [])

            # --demos flag in main()
            with mock.patch.object(edit_bench, "demo_boards", return_value=[j_path]), mock.patch("sys.stdout", io.StringIO()):
                rc = edit_bench.main(
                    ["--hyperdrc", fake_bin, "--demos", "--repeats", "1", "--markdown", "-"],
                    popen=lambda *a, **kw: FakeServeProcess(
                        _v1_handler(lambda *_: json.dumps({"ok": True, "op": "check", "exit_code": 0, "report": {"seconds": 0.001, "violations": []}}) + "\n")
                    ),
                )
                self.assertEqual(rc, 0)

        # Fallback helpers on OSError, non-zero exit code, and non-Darwin
        def fail_runner(*args, **kwargs):
            raise OSError("missing")

        def nonzero_runner(cmd, **kwargs):
            return subprocess.CompletedProcess(cmd, 1, stdout="", stderr="err")

        self.assertIsNone(edit_bench.git_commit(runner=fail_runner))
        self.assertIsNone(edit_bench.git_commit(runner=nonzero_runner))
        self.assertTrue(edit_bench.processor_name(runner=fail_runner))
        self.assertTrue(edit_bench.processor_name(runner=nonzero_runner))
        with mock.patch.object(platform, "system", return_value="Linux"):
            self.assertTrue(edit_bench.processor_name(runner=fail_runner))
        with mock.patch.object(os, "getloadavg", side_effect=OSError("unsupported"), create=True):
            self.assertIsNone(edit_bench.load_average())


@unittest.skipUnless(BIN, "HD_BIN is not set")
class RealServeEndToEndTests(unittest.TestCase):
    def test_real_hyperdrc_serve_end_to_end(self):
        with tempfile.TemporaryDirectory() as tmp:
            board = os.path.join(tmp, "fixture.kicad_pcb")
            with open(board, "w", encoding="utf-8") as handle:
                handle.write(SAMPLE_BOARD)
            out_json = os.path.join(tmp, "e2e.json")
            out_md = os.path.join(tmp, "e2e.md")
            buf = io.StringIO()
            with mock.patch("sys.stdout", buf):
                rc = edit_bench.main([
                    "--hyperdrc", BIN,
                    "--boards", board,
                    "--threads", "1",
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
            for kind in edit_bench.EDIT_TYPES:
                stats = row["edits"][kind]
                self.assertEqual(stats["samples"], 2)
                self.assertGreaterEqual(stats["wall_median_ms"], 0.0)
                self.assertGreaterEqual(stats["wall_p95_ms"], stats["wall_median_ms"])
                self.assertIsNotNone(stats["total_median_ms"])
            with open(board, "r", encoding="utf-8") as handle:
                self.assertEqual(handle.read(), SAMPLE_BOARD)


if __name__ == "__main__":
    unittest.main()
