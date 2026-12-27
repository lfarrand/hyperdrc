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
import subprocess
import sys
import tempfile
import types
import unittest
from unittest import mock

ROOT = Path(__file__).resolve().parent.parent.parent
sys.path.insert(0, str(ROOT / "tools"))
sys.path.insert(0, str(ROOT / "tests" / "python"))

import bench  # noqa: E402
import ipc_board_timing  # noqa: E402
from hyperdrc import ipc_action  # noqa: E402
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
                 project_path=None, has_get=True, has_save=True, save_accepts_overwrite=True,
                 save_writes=True):
        if project_path is None:
            project_path = os.getcwd()
        self.document = types.SimpleNamespace(
            type=1, board_filename=filename,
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
            Path(path).write_bytes(self._saved_text.encode("utf-8"))

    def _save_copy_pos(self, path):
        if self._save_writes:
            Path(path).write_bytes(self._saved_text.encode("utf-8"))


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

            def get_open_documents(self, doc_type):
                return [parent._board.document]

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
        self.assertEqual(k_none.calls, [{"timeout_ms": 120_000, "socket_path": "ipc:///tmp/a", "kicad_token": "t"}])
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

    def test_repeated_properties_and_uuid_anchors_keep_line_endings(self):
        ipc = ''.join('  (uuid "%d")\n  (stroke (width 1))\n' % i for i in range(500))
        saved = ipc.replace('(stroke (width 1))', '(stroke\n   (width 1)\n  )')
        result = ipc_board_timing.compare_texts(ipc, saved)
        self.assertEqual(result["diff_lines"], 4 * 500)
        result = ipc_board_timing.compare_texts(ipc, saved.replace('")\n', '")\r\n', 1))
        self.assertEqual(result["diff_lines"], 4 * 500 + 2)

    def test_saved_board_line_endings_reach_the_checker(self):
        ipc = BOARD.replace("GND", "GND-µ")
        saved = ipc.replace("\n", "\r\n")
        path = Path(self.tmp) / "saved.kicad_pcb"
        path.write_bytes(saved.encode("utf-8"))
        for source in ("save_copy", "saved"):
            with self.subTest(source=source):
                inputs = []

                def check(cmd, **kwargs):
                    inputs.append(Path(cmd[cmd.index("--input") + 1]).read_bytes())
                    return mock.Mock(returncode=0, stdout="{}")

                result = ipc_board_timing.run_benchmark(
                    repeat=1, kipy_mod=FakeKipy(FakeBoard(ipc, saved)), env={},
                    include_save_copy=source == "save_copy",
                    saved_path=str(path) if source == "saved" else None,
                    hyperdrc="hd", run=check,
                )
                self.assertEqual(inputs, [ipc.encode("utf-8"), saved.encode("utf-8")])
                self.assertFalse(result["text_compare"]["exact_match"])
                self.assertEqual(result["text_compare"]["saved_bytes"], len(inputs[1]))
                self.assertEqual(result["text_compare"]["diff_lines"], 2 * len(ipc.splitlines()))
                if source == "save_copy":
                    self.assertEqual(result["save_copy"]["bytes"], len(inputs[1]))

    def test_save_as_gets_a_new_board_only_path_for_every_measurement(self):
        # KiCad 10.0.9 can report success even if SavePcbCopy failed.
        for second in (None, b"", BOARD.encode("utf-8")):
            with self.subTest(second=second is not None and len(second)):
                paths = []

                def save_as(filename, overwrite=False, include_project=True):
                    self.assertFalse(overwrite)
                    self.assertFalse(include_project)
                    path = Path(filename)
                    self.assertTrue(path.is_absolute())
                    self.assertEqual(path.suffix, ".kicad_pcb")
                    self.assertFalse(path.exists())
                    self.assertNotIn(path, paths)
                    paths.append(path)
                    data = BOARD.encode("utf-8") if len(paths) == 1 else second
                    if data is not None:
                        path.write_bytes(data)

                board = types.SimpleNamespace(name=os.path.join(self.tmp, "live.kicad_pcb"), save_as=save_as)
                if second:
                    stats, text = ipc_board_timing.time_save_copy(board, 2, FakeClock([1, 3, 5, 4]))
                    self.assertEqual(stats["runs"], [3, 4])
                    self.assertEqual(text, BOARD)
                else:
                    with self.assertRaisesRegex(RuntimeError, "nonempty board"):
                        ipc_board_timing.time_save_copy(board, 2)
                self.assertEqual(len(paths), 2)
                self.assertFalse(any(p.parent.exists() for p in paths))

    def test_saved_reference_cannot_bypass_the_open_project_guard(self):
        project = Path(self.tmp) / "live.kicad_pro"
        project.write_bytes(b"{}")
        reference = Path(self.tmp) / "reference.kicad_pcb"
        reference.write_bytes(BOARD.encode("utf-8"))
        board = FakeBoard(filename="live.kicad_pcb", project_path=self.tmp)
        board.save_as = mock.Mock()
        with self.assertRaisesRegex(RuntimeError, "active project"):
            ipc_board_timing.run_benchmark(kipy_mod=FakeKipy(board), saved_path=str(reference))
        result = ipc_board_timing.run_benchmark(
            kipy_mod=FakeKipy(board), saved_path=str(reference), include_save_copy=False)
        self.assertTrue(result["text_compare"]["exact_match"])
        board.save_as.assert_not_called()
        self.assertEqual(project.read_bytes(), b"{}")

    @unittest.skipUnless(BIN, "HD_BIN is not set")
    def test_benchmark_checks_both_texts_with_the_open_project_and_board_rules(self):
        root = Path(self.tmp)
        active = root / "active.kicad_pro"
        active.write_bytes(b'{"board":{"design_settings":{"rules":{"min_track_width":0.3}}}}')
        (root / "open.kicad_pro").write_bytes(b"{}")
        rules = b'(version 1)\n(rule relax (constraint clearance (min 0.1mm)))\n'
        (root / "open.kicad_dru").write_bytes(rules)
        (root / "active.kicad_dru").write_bytes(b"(version 1)")
        reference = root / "reference.kicad_pcb"
        reference.write_bytes(BOARD.encode())
        reference.with_suffix(".kicad_pro").write_bytes(b"{}")
        board = FakeBoard(filename="open.kicad_pcb", project_path=self.tmp)
        board.document.project.name = "active"

        settings = active.read_bytes()

        def run(cmd, **kwargs):
            staged = Path(cmd[cmd.index("--project") + 1])
            self.assertNotEqual(staged, active)
            self.assertEqual(staged.read_bytes(), settings)
            self.assertEqual(Path(cmd[cmd.index("--input") + 1]).with_suffix(".kicad_dru").read_bytes(), rules)
            proc = subprocess.run(cmd, **kwargs)
            reports.append(json.loads(proc.stdout))
            active.write_bytes(b"{}")
            (root / "open.kicad_dru").unlink(missing_ok=True)
            return proc

        for saved in (None, str(reference)):
            active.write_bytes(settings)
            (root / "open.kicad_dru").write_bytes(rules)
            reports = []
            with self.subTest(saved=saved), mock.patch.object(os, "access", return_value=False):
                result = ipc_board_timing.run_benchmark(
                    kipy_mod=FakeKipy(board), repeat=1, saved_path=saved, include_save_copy=saved is None,
                    hyperdrc=BIN, run=run)
                self.assertTrue(result["hyperdrc_compare"]["reports_equal"])
                self.assertEqual(len(reports), 2)
                for report in reports:
                    self.assertEqual(report["counts"]["track_width"], 2)
                    self.assertNotIn("clearance", report["counts"])

    def test_changed_document_stops_measurement_before_save_or_comparison(self):
        board = FakeBoard(project_path=self.tmp)
        kipy = FakeKipy(board)
        other = FakeBoard(project_path=os.path.join(self.tmp, "other"))
        save = board.save_copy
        run = mock.Mock()
        for step in ("read", "save"):
            kipy._board = board

            def read():
                if step == "read":
                    kipy._board = other
                return BOARD

            def copy(path):
                save(path)
                kipy._board = other

            board.get_as_string = read
            board.save_copy = mock.Mock(side_effect=copy)
            with self.assertRaisesRegex(RuntimeError, "board changed"):
                ipc_board_timing.run_benchmark(kipy_mod=kipy, repeat=1, hyperdrc="hd", run=run)
            self.assertEqual(board.save_copy.call_count, int(step == "save"))
            run.assert_not_called()

    def test_comparison_rejects_broken_settings_links(self):
        link = Path(self.tmp, "missing")
        try:
            link.symlink_to("absent")
        except OSError as exc:
            if os.name == "nt" and exc.winerror == 1314:
                self.skipTest("Windows requires permission to create a symbolic link")
            raise
        run = mock.Mock()
        for name in ("project", "custom_rules"):
            with self.assertRaises(FileNotFoundError):
                ipc_board_timing.compare_hyperdrc_reports("hd", BOARD, BOARD, run=run, **{name: link})
            run.assert_not_called()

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

    def test_json_cannot_replace_board_files_or_checker(self):
        root = Path(self.tmp)
        live = root / "live.kicad_pcb"
        saved = root / "reference.kicad_pcb"
        binary = root / "checker.exe"
        board = FakeBoard(filename=live.name, project_path=self.tmp)
        board.document.project.name = "other_project"
        board.get_as_string = mock.Mock(return_value=BOARD)
        inputs = [live, saved, binary]
        for stem in ("live", "reference", "other_project"):
            inputs.extend(root / (stem + ext) for ext in (".kicad_pro", ".kicad_dru"))
        for path in inputs:
            path.write_bytes(path.name.encode("utf-8"))
        before = {p: p.read_bytes() for p in inputs}
        args = ["--saved", str(saved), "--hyperdrc", str(binary)]
        with mock.patch.dict(sys.modules, {"kipy": FakeKipy(board)}):
            for path in inputs:
                link = root / ("link-" + path.name)
                os.link(path, link)
                for output in (path, link):
                    with self.subTest(output=output):
                        self.assert_json_refused(args, output)
                        self.assertTrue(output.samefile(path))
            # A bare command refers to the executable on PATH.
            with mock.patch.object(shutil, "which", return_value=str(binary)):
                self.assert_json_refused(["--hyperdrc", binary.name], binary)
            # Do not create a missing sidecar under an alias either.
            missing = saved.with_suffix(".kicad_pro")
            missing.unlink()
            del before[missing]
            (root / "sub").mkdir()
            self.assert_json_refused(args, root / "sub" / ".." / missing.name)
            self.assertFalse(missing.exists())
        board.get_as_string.assert_not_called()
        self.assertEqual({p: p.read_bytes() for p in before}, before)

    def assert_json_refused(self, args, output):
        err = io.StringIO()
        with contextlib.redirect_stderr(err):
            self.assertEqual(ipc_board_timing.main([*args, "--json", str(output)]), 1)
        self.assertIn("--json must not name an input", err.getvalue())

    def test_json_rechecks_alias_after_measurement(self):
        live = Path(self.tmp) / "live.kicad_pcb"
        live.write_bytes(BOARD.encode("utf-8"))
        output = live.with_suffix(".json")
        board = FakeBoard(filename=str(live))

        def get_board():
            os.link(live, output)
            return BOARD

        board.get_as_string = get_board
        with mock.patch.dict(sys.modules, {"kipy": FakeKipy(board)}):
            self.assert_json_refused(["--repeat", "1", "--no-save-copy"], output)
        self.assertTrue(output.samefile(live))
        self.assertEqual(live.read_bytes(), BOARD.encode("utf-8"))
        self.assertCountEqual(Path(self.tmp).iterdir(), [live, output])

    def test_json_refuses_a_symlink_to_the_open_board(self):
        live = Path(self.tmp) / "live.kicad_pcb"
        live.write_bytes(BOARD.encode("utf-8"))
        link = live.with_suffix(".json")
        try:
            link.symlink_to(live.name)
        except OSError as exc:
            if os.name == "nt" and exc.winerror == 1314:
                self.skipTest("Windows requires permission to create a symbolic link")
            raise
        with mock.patch.dict(sys.modules, {"kipy": FakeKipy(FakeBoard(filename=str(live)))}):
            self.assert_json_refused([], link)
        self.assertTrue(link.is_symlink())
        self.assertEqual(live.read_bytes(), BOARD.encode("utf-8"))

    def test_main_cli_options(self):
        with mock.patch.object(ipc_board_timing, "connect_board") as connect, \
                contextlib.redirect_stderr(io.StringIO()), self.assertRaises(SystemExit) as conflict:
            ipc_board_timing.main(["--json", "-", "--markdown"])
        self.assertEqual(conflict.exception.code, 2)
        connect.assert_not_called()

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
        with mock.patch.dict(sys.modules, {"kipy": FakeKipy(FakeBoard())}), \
                contextlib.redirect_stdout(out):
            self.assertEqual(ipc_board_timing.main(["--json", "-"]), 0)
        self.assertEqual(json.loads(out.getvalue())["board"], "jetson.kicad_pcb")

        # --json FILE --markdown writes file AND prints table.
        json_file = os.path.join(self.tmp, "out.json")
        out2 = io.StringIO()
        Path(json_file).write_bytes(b"previous result")
        with mock.patch.dict(sys.modules, {"kipy": FakeKipy(FakeBoard(filename="b.kicad_pcb"))}), \
                mock.patch.object(ipc_board_timing, "compare_hyperdrc_reports", return_value=sample["hyperdrc_compare"]), \
                contextlib.redirect_stdout(out2):
            self.assertEqual(ipc_board_timing.main(["--json", json_file, "--markdown", "--hyperdrc", "hd"]), 0)
        result = json.loads(Path(json_file).read_bytes())
        self.assertEqual(result["board"], "b.kicad_pcb")
        self.assertEqual(result["hyperdrc_compare"], sample["hyperdrc_compare"])
        self.assertEqual(Path(json_file).read_bytes(), (json.dumps(result, indent=2) + "\n").encode("utf-8"))
        self.assertIn("identical (exit 0)", out2.getvalue())

        # Differing hyperdrc_compare returns exit 1.
        bad_sample = dict(sample, hyperdrc_compare={"exit_ipc": 2, "exit_saved": 0, "reports_equal": False, "error": "mismatch"})
        err2 = io.StringIO()
        with mock.patch.object(ipc_board_timing, "run_benchmark", return_value=bad_sample), \
                contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(err2):
            self.assertEqual(ipc_board_timing.main([]), 1)
        self.assertIn("mismatch", err2.getvalue())

    @unittest.skipUnless(BIN, "HD_BIN is not set")
    def test_board_line_numbers_must_still_match(self):
        moved = BOARD.replace(" (segment", "\n (segment")
        result = ipc_board_timing.compare_hyperdrc_reports(BIN, moved, BOARD)
        self.assertEqual((result["exit_ipc"], result["exit_saved"]), (2, 2))
        self.assertFalse(result["reports_equal"])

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
        for reference in (saved_pcb, None):
            # Model a read-only project for save_as, also on Windows and as root.
            with self.subTest(reference=reference), mock.patch.object(os, "access", return_value=False):
                res = ipc_board_timing.run_benchmark(
                    repeat=2, saved_path=reference, include_save_copy=reference is None,
                    hyperdrc=BIN, kipy_mod=FakeKipy(b), env={},
                )
                self.assertFalse(res["text_compare"]["exact_match"])
                self.assertTrue(res["hyperdrc_compare"]["reports_equal"])
                self.assertEqual(res["hyperdrc_compare"]["exit_ipc"], 2)
                self.assertIn("identical (exit 2)", ipc_board_timing.format_markdown(res))


@unittest.skipUnless(BIN, "HD_BIN is not set")
class IpcSourceLocationTests(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        # Reduce text_dims to one dimension. Its nested text has its own
        # UUID. Expanding the point list moves the text down one line.
        fixture = ROOT / "tests" / "kicad" / "text_dims.kicad_pcb"
        dimension = next(line for line in fixture.read_text(encoding="utf-8").splitlines()
                         if line.lstrip().startswith("(dimension "))
        self.live = ('(kicad_pcb (version 20260206)\n'
                     '(layers (0 "F.Cu" signal) (2 "B.Cu" signal) (5 "F.SilkS" user) (7 "B.SilkS" user) (25 "Edge.Cuts" user))\n'
                     + dimension.replace(" (gr_text", "\n  (gr_text") + "\n"
                     + '(gr_rect (start -5 -5) (end 100 100) (stroke (width 0.05)) (fill no) (layer "Edge.Cuts") (uuid "e0"))\n)')
        self.saved = self.live.replace("(xy 30 42) (xy 55 42)", "(xy 30 42)\n(xy 55 42)")
        self.edited = self.live.replace("(size 0.5 0.5)", "(size 0.6 0.5)")
        parent = bench.child(bench.parse_sexpr(self.live), "dimension")
        self.text_id = bench.child(bench.child(parent, "gr_text"), "uuid")[1]
        self.parent_id = bench.child(parent, "uuid")[1]
        self.assertNotEqual(self.text_id, self.parent_id)
        self.assertEqual(bench.parse_sexpr(self.live), bench.parse_sexpr(self.saved))
        self.board = FakeBoard(self.live, filename="renamed.kicad_pcb", project_path=tmp.name)
        self.board.document.project.name = "active"
        self.project = Path(tmp.name, "active.kicad_pro")
        self.rules = Path(tmp.name, "renamed.kicad_dru")
        for path in (self.project, self.rules):
            shutil.copyfile(fixture.with_suffix(path.suffix), path)

    def test_each_snapshot_matches_a_fresh_check_of_its_own_bytes(self):
        start = mock.Mock(wraps=subprocess.Popen)
        pool = ipc_action.ServePool(popen=start)
        self.addCleanup(pool.close_all)
        key = ipc_action.canonical_board_key(ipc_action.board_file_path(self.board))
        copy = Path(pool.work_dir_for(key), self.board.document.board_filename)
        cases = ((self.live, 4, 0.5), (self.saved, 5, 0.5), (self.edited, 4, 0.6), (self.live, 4, 0.5))
        for text, line, height in cases:
            self.board._ipc_text = text
            self.assertTrue(text.splitlines()[line - 1].lstrip().startswith("(gr_text "))
            for mode in ("auto", "direct"):
                with self.subTest(mode=mode, line=line, height=height):
                    report = ipc_action.check_ipc_board(self.board, BIN, pool, mode)
                    self.assert_matches_fresh(report, mode, text.encode("utf-8"), copy)
                    self.assertEqual(report["counts"], {"nonmirrored_text_on_back_layer": 1,
                                                        "text_height": 1, "text_thickness": 1})
                    self.assertEqual(len(report["violations"]), 3)
                    heights = [v["actual"] for v in report["violations"] if v["type"] == "text_height"]
                    self.assertEqual(heights, [height])
                    for finding in report["violations"]:
                        item, = finding["items"]
                        self.assertEqual((item["kind"], item["line"], item["uuid"]), ("text", line, self.text_id))
                        self.assertIn("(line %d)" % line, finding["description"])
        start.assert_called_once()

    def assert_matches_fresh(self, report, mode, data, copy):
        direct = mode == "direct"
        self.assertEqual(report["source"], "-" if direct else str(copy))
        cmd = [BIN, "--input", report["source"], "--report", "-", "--threads", "1"]
        for flag, path in (("--project", self.project), ("--rules", self.rules)):
            staged = copy.with_suffix(path.suffix)
            self.assertEqual(staged.read_bytes(), path.read_bytes())
            if direct:
                cmd += [flag, str(staged)]
        if direct:
            self.assertFalse(copy.exists())
        else:
            self.assertEqual(copy.read_bytes(), data)
        fresh = subprocess.run(cmd, input=data if direct else None, capture_output=True, timeout=30)
        self.assertEqual(fresh.returncode, 2, fresh.stderr)

        def stable(result):
            return {k: v for k, v in result.items() if k not in ("seconds", "threads", "timing")}

        self.assertEqual(stable(report), stable(json.loads(fresh.stdout)))

    def test_line_shift_and_real_edit_both_fail_the_strict_command(self):
        # Both changes preserve the finding counts and exit codes.
        for reference in (self.saved, self.edited):
            self.board._saved_text = reference
            out, err = io.StringIO(), io.StringIO()
            with mock.patch.dict(sys.modules, {"kipy": FakeKipy(self.board)}), \
                    mock.patch.object(os, "access", return_value=False), \
                    contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
                rc = ipc_board_timing.main(["--repeat", "1", "--hyperdrc", BIN, "--json", "-"])
            comparison = json.loads(out.getvalue())["hyperdrc_compare"]
            self.assertEqual((comparison["exit_ipc"], comparison["exit_saved"]), (2, 2))
            self.assertFalse(comparison["reports_equal"])
            self.assertEqual(rc, 1)
            self.assertIn("reports differ", err.getvalue())

    def test_wrong_line_or_parent_uuid_alone_fails_comparison(self):
        # Keep even the description unchanged. Only the item reference differs.
        for change in ({}, {"line": 3}, {"uuid": self.parent_id}):
            replies = []

            def check(cmd, **kwargs):
                proc = subprocess.run(cmd, **kwargs)
                report = json.loads(proc.stdout)
                item = report["violations"][0]["items"][0]
                self.assertEqual((item["line"], item["uuid"]), (4, self.text_id))
                if replies:
                    item.update(change)
                    proc.stdout = json.dumps(report)
                replies.append(proc)
                return proc

            with self.subTest(change=change):
                result = ipc_board_timing.compare_hyperdrc_reports(
                    BIN, self.live, self.live, self.project, self.rules, run=check)
                self.assertEqual((result["exit_ipc"], result["exit_saved"]), (2, 2))
                self.assertEqual(result["reports_equal"], not change)


if __name__ == "__main__":
    unittest.main()
