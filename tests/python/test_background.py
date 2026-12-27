#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 Lee Farrand
"""Deterministic fake-clock, multi-threaded, UI toggle, and live --serve tests for item 49."""
import importlib
import os
from pathlib import Path
import shutil
import sys
import tempfile
import threading
import types
import unittest
from unittest import mock

ROOT = Path(__file__).resolve().parent.parent.parent
sys.path.insert(0, str(ROOT / "kicad_plugin"))
sys.path.insert(0, str(ROOT / "tests" / "python"))

from hyperdrc import background as bg  # noqa: E402
from hyperdrc.serve_client import ServePool  # noqa: E402
import test_plugin  # noqa: E402


BOARD_BAD = """(kicad_pcb (version 20241229) (layers (0 "F.Cu" signal) (2 "B.Cu" signal))
 (net 0 "") (net 1 "GND") (net 2 "+5V")
 (segment (start 0 0) (end 10 0) (width 0.25) (layer "F.Cu") (net 1) (uuid "t1"))
 (segment (start 0 0.4) (end 10 0.4) (width 0.25) (layer "F.Cu") (net 2) (uuid "t2")))
"""

BOARD_CLEAN = """(kicad_pcb (version 20241229) (layers (0 "F.Cu" signal) (2 "B.Cu" signal))
 (net 0 "") (net 1 "GND") (net 2 "+5V")
 (segment (start 0 0) (end 10 0) (width 0.25) (layer "F.Cu") (net 1) (uuid "t1"))
 (segment (start 0 2.0) (end 10 2.0) (width 0.25) (layer "F.Cu") (net 2) (uuid "t2")))
"""


class FakeClock:
    def __init__(self, start=0.0):
        self.now = float(start)

    def __call__(self):
        return self.now

    def advance(self, dt):
        self.now += float(dt)


class ManualExecutor:
    """Queue submitted background jobs so tests drive completion deterministically."""

    def __init__(self):
        self.pending = []

    def submit(self, fn):
        self.pending.append(fn)

    def run_next(self):
        assert self.pending, "no pending job"
        self.pending.pop(0)()


def make_wx_with_checkbox(messages, dialogs):
    wx = test_plugin.make_fake_wx(messages, dialogs=dialogs, with_dialog=True)
    wx.EVT_CHECKBOX = 103
    wx.CallAfter = lambda fn, *args: fn(*args)

    orig_static = wx.StaticText

    class StaticText(orig_static):
        def SetLabel(self, label):
            self.label = label

    orig_listbox = wx.ListBox

    class ListBox(orig_listbox):
        def Set(self, choices):
            self.choices = list(choices)

    class CheckBox:
        def __init__(self, parent, label=""):
            self.parent = parent
            self.label = label
            self.checked = False
            self.handlers = {}

        def Bind(self, event, fn):
            self.handlers[event] = fn

        def GetValue(self):
            return self.checked

        def toggle(self, value):
            self.checked = bool(value)
            self.handlers[wx.EVT_CHECKBOX](None)

    wx.StaticText = StaticText
    wx.ListBox = ListBox
    wx.CheckBox = CheckBox
    return wx


class SnapshotHelperTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.mkdtemp()

    def tearDown(self):
        shutil.rmtree(self.tmp)

    def test_normalize_and_hash_snapshot(self):
        b1, d1 = bg.normalize_snapshot("board-a")
        self.assertEqual((b1, d1), (b"board-a", None))
        b2, d2 = bg.normalize_snapshot((b"board-a", "(version 1)"))
        self.assertEqual((b2, d2), (b"board-a", b"(version 1)"))
        b3, d3 = bg.normalize_snapshot(("board-a", b""))
        self.assertEqual((b3, d3), (b"board-a", b""))

        with self.assertRaises(ValueError):
            bg.normalize_snapshot(("a", "b", "c", "d"))

        self.assertEqual(bg.normalize_snapshot(("a", None, "p")), (b"a", None, b"p"))
        self.assertNotEqual(bg.hash_snapshot(b"a", None, b""), bg.hash_snapshot(b"a", None, None))
        h_none = bg.hash_snapshot(b"board-a", None)
        h_empty = bg.hash_snapshot(b"board-a", b"")
        h_dru = bg.hash_snapshot(b"board-a", b"(version 1)")
        h_other = bg.hash_snapshot(b"board-b", None)
        self.assertEqual(h_none, bg.hash_snapshot(b"board-a", None))
        self.assertEqual(len({h_none, h_empty, h_dru, h_other}), 4)

    def test_write_snapshot_and_read_optional_bytes(self):
        self.assertIsNone(bg.read_optional_bytes(None))
        self.assertIsNone(bg.read_optional_bytes(os.path.join(self.tmp, "missing.kicad_dru")))

        work = os.path.join(self.tmp, "work")
        copy = bg.write_snapshot(work, "b.kicad_pcb", b"pcb-1", b"dru-1")
        dru_path = os.path.join(work, "b.kicad_dru")
        self.assertEqual(bg.read_optional_bytes(copy), b"pcb-1")
        self.assertEqual(bg.read_optional_bytes(dru_path), b"dru-1")

        # Removing dru_bytes deletes stale .kicad_dru file.
        bg.write_snapshot(work, "b.kicad_pcb", b"pcb-2", None)
        self.assertEqual(bg.read_optional_bytes(copy), b"pcb-2")
        self.assertFalse(os.path.exists(dru_path))
        # Second write with dru_bytes=None when already absent is clean.
        bg.write_snapshot(work, "b.kicad_pcb", b"pcb-3", None)
        self.assertFalse(os.path.exists(dru_path))

        # Staging cleanup on replace error for board and for dru.
        with mock.patch("os.replace", side_effect=OSError("replace failed")):
            with self.assertRaises(OSError):
                bg.write_snapshot(work, "b.kicad_pcb", b"pcb-fail", None)
        self.assertFalse(os.path.exists(os.path.join(work, ".staging-b.kicad_pcb")))

        real_replace = os.replace
        calls = [0]

        def fail_second_replace(src, dst):
            calls[0] += 1
            if calls[0] == 2:
                raise OSError("dru replace failed")
            return real_replace(src, dst)

        with mock.patch("os.replace", side_effect=fail_second_replace):
            with self.assertRaises(OSError):
                bg.write_snapshot(work, "b.kicad_pcb", b"pcb-ok", b"dru-fail")
        self.assertFalse(os.path.exists(os.path.join(work, ".staging-b.kicad_dru")))

    def test_make_serve_runner_uses_pool(self):
        procs = []
        pool = ServePool(popen=lambda cmd, **kw: procs.append(test_plugin.FakeServeProcess(cmd)) or procs[-1])
        try:
            runner = bg.make_serve_runner(pool, os.path.join(self.tmp, "b.kicad_pcb"), "hd", board_name="b.kicad_pcb")
            rep = runner(b"(kicad_pcb)", b"(version 1)")
            self.assertEqual(os.path.basename(rep["input"]), "b.kicad_pcb")
            self.assertEqual(len(procs), 1)
        finally:
            pool.close_all()


class FakeClockBackgroundTests(unittest.TestCase):
    def test_invalid_intervals_rejected(self):
        with self.assertRaises(ValueError):
            bg.BackgroundChecker(lambda: b"x", lambda b, d: {}, lambda r: None, poll_interval_s=0)
        with self.assertRaises(ValueError):
            bg.BackgroundChecker(lambda: b"x", lambda b, d: {}, lambda r: None, quiet_time_s=-0.1)

    def test_no_check_while_changing_one_check_after_quiet_no_duplicates(self):
        clock = FakeClock(10.0)
        ex = ManualExecutor()
        state = {"board": "v1", "dru": None}
        ran = []
        results = []

        def runner(b, d):
            ran.append((b, d))
            return {"board": b.decode("utf-8"), "dru": None if d is None else d.decode("utf-8")}

        chk = bg.BackgroundChecker(
            lambda: (state["board"], state["dru"]),
            runner,
            results.append,
            poll_interval_s=0.1,
            quiet_time_s=0.5,
            clock=clock,
            submit=ex.submit,
        )

        # Board changes on every poll: never triggers a check.
        for v in ("v1", "v2", "v3", "v4"):
            state["board"] = v
            self.assertFalse(chk.tick())
            clock.advance(0.25)
        self.assertEqual(ex.pending, [])
        self.assertEqual(results, [])

        # Unchanged at t+0.25 (still < 0.5s since last change): no check yet.
        self.assertFalse(chk.tick())
        self.assertEqual(ex.pending, [])

        # Quiet window elapsed (0.5s since last change): dispatches exactly once.
        clock.advance(0.25)
        self.assertTrue(chk.tick())
        self.assertTrue(chk.inflight)
        self.assertEqual(len(ex.pending), 1)
        self.assertEqual(chk.last_hash, bg.hash_snapshot(b"v4", None))

        # Completing the check delivers one result.
        ex.run_next()
        self.assertFalse(chk.inflight)
        self.assertEqual(len(results), 1)
        self.assertEqual(results[0]["board"], "v4")

        # Subsequent unchanged polls do not re-run.
        for _ in range(5):
            clock.advance(1.0)
            self.assertFalse(chk.tick())
        self.assertEqual(len(ran), 1)

        # Changing only .kicad_dru triggers a fresh check after the quiet window.
        state["dru"] = "(version 1)"
        self.assertFalse(chk.tick())
        clock.advance(0.5)
        self.assertTrue(chk.tick())
        ex.run_next()
        self.assertEqual(len(results), 2)
        self.assertEqual(results[1]["dru"], "(version 1)")

    def test_stale_result_and_stale_error_discarded_when_board_changes_in_flight(self):
        clock = FakeClock(0.0)
        ex = ManualExecutor()
        state = {"board": "edit-1"}
        results = []
        errors = []
        fail_next = [False]

        def runner(b, _d):
            if fail_next[0]:
                fail_next[0] = False
                raise RuntimeError("stale boom")
            return {"board": b.decode("utf-8")}

        chk = bg.BackgroundChecker(
            lambda: state["board"],
            runner,
            results.append,
            on_error=errors.append,
            quiet_time_s=0.5,
            clock=clock,
            submit=ex.submit,
        )

        # Dispatch check #1 for edit-1.
        self.assertFalse(chk.tick())
        clock.advance(0.5)
        self.assertTrue(chk.tick())
        self.assertEqual(len(ex.pending), 1)

        # While check #1 is in flight, the board changes to edit-2 and settles.
        clock.advance(0.2)
        state["board"] = "edit-2"
        self.assertFalse(chk.tick())
        clock.advance(0.6)
        # Still in flight -> does not overlap a second check yet.
        self.assertFalse(chk.tick())
        self.assertEqual(len(ex.pending), 1)

        # Check #1 completes: stale result MUST be discarded!
        ex.run_next()
        self.assertEqual(results, [])
        self.assertEqual(errors, [])

        # Next tick immediately dispatches check #2 (edit-2 is already quiet >= 0.5s).
        self.assertTrue(chk.tick())
        ex.run_next()
        self.assertEqual(results, [{"board": "edit-2"}])

        # Stale error while board changes in flight is also discarded.
        clock.advance(0.1)
        state["board"] = "edit-3"
        self.assertFalse(chk.tick())
        clock.advance(0.5)
        fail_next[0] = True
        self.assertTrue(chk.tick())
        clock.advance(0.1)
        state["board"] = "edit-4"
        self.assertFalse(chk.tick())
        ex.run_next()
        self.assertEqual(errors, [])
        clock.advance(0.5)
        self.assertTrue(chk.tick())
        ex.run_next()
        self.assertEqual(results[-1], {"board": "edit-4"})

    def test_snapshot_failure_invalidates_running_and_queued_results_and_rechecks_on_recovery(self):
        for failure in (None, ("board",), (b"", None), OSError("disconnected")):
            with self.subTest(failure=failure):
                state = ["board"]
                jobs, ui, results, errors = [], [], [], []

                def snapshot():
                    if isinstance(state[0], Exception):
                        raise state[0]
                    return state[0]

                checker = bg.BackgroundChecker(
                    snapshot, lambda data, rules: data, results.append, errors.append,
                    quiet_time_s=0, submit=jobs.append,
                    dispatch_ui=lambda fn, value: ui.append(lambda: fn(value)),
                )
                for queued in (False, True):
                    state[0] = "board"
                    self.assertTrue(checker.tick())
                    if queued:
                        jobs.pop()()
                    state[0] = failure
                    self.assertFalse(checker.tick())
                    self.assertIsNone(checker.last_hash)
                    if not queued:
                        jobs.pop()()
                    for deliver in ui:
                        deliver()
                    ui.clear()
                    self.assertFalse(checker.inflight)
                    self.assertEqual(results, [])
                    self.assertIsInstance(errors.pop(), Exception)
                state[0] = "board"
                self.assertTrue(checker.tick())
                jobs.pop()()
                ui.pop()()
                self.assertEqual(results, [b"board"])

    def test_worker_checks_again_if_an_edit_or_disconnect_falls_between_polls(self):
        state = ["board"]
        jobs, results, errors = [], [], []
        checker = bg.BackgroundChecker(
            lambda: state[0], lambda data, rules: data, results.append, errors.append,
            quiet_time_s=0, submit=jobs.append,
        )
        for change in ("edit", None):
            self.assertTrue(checker.tick())
            state[0] = change
            jobs.pop()()
            self.assertFalse(checker.inflight)
            self.assertEqual(results, [])
        self.assertEqual(len(errors), 1)
        state[0] = "edit"
        self.assertTrue(checker.tick())
        jobs.pop()()
        self.assertEqual(results, [b"edit"])

    def test_delayed_ui_callbacks_check_generation_and_stop(self):
        ui, results, errors = [], [], []
        state = ["A"]

        def run(board, rules):
            if board == b"B":
                raise RuntimeError("stale error")
            return board

        checker = bg.BackgroundChecker(
            lambda: state[0], run, results.append, errors.append, quiet_time_s=0,
            submit=lambda job: job(), dispatch_ui=lambda fn, arg: ui.append(lambda: fn(arg)),
        )
        for value in ("A", "B", "A"):
            state[0] = value
            self.assertTrue(checker.tick())
        ui.pop(0)()
        ui.pop(0)()
        self.assertEqual((results, errors), ([], []))
        ui.pop(0)()
        self.assertEqual(results, [b"A"])
        state[0] = "C"
        self.assertTrue(checker.tick())
        checker.stop()
        ui.pop(0)()
        self.assertEqual(results, [b"A"])

    def test_first_unchanged_poll_keeps_the_verified_inputs_without_scheduling_work(self):
        state = [b"board", None, b"project"]
        digest = bg.hash_snapshot
        clock = FakeClock()
        jobs = []
        checker = bg.BackgroundChecker(
            lambda: tuple(state), lambda *inputs: inputs, self.fail, clock=clock,
            quiet_time_s=0.5, initial_hash=digest(*state), submit=jobs.append,
        )
        with mock.patch.object(bg, "hash_snapshot", wraps=digest) as calculate:
            for _ in range(10):
                self.assertFalse(checker.tick())
                clock.advance(1)
            self.assertEqual(calculate.call_count, 1)
            self.assertEqual(jobs, [])
            state[1] = b""
            self.assertFalse(checker.tick())
            clock.advance(0.5)
            self.assertTrue(checker.tick())
            self.assertEqual(len(jobs), 1)
            self.assertEqual(calculate.call_count, 2)

    def test_only_identical_inputs_can_reuse_a_snapshot_hash(self):
        state = [bytearray(b"board"), None, b"project"]
        checker = bg.BackgroundChecker(
            lambda: tuple(state), lambda *inputs: inputs, lambda _: None,
            quiet_time_s=0, submit=lambda job: job(),
        )
        digest = bg.hash_snapshot
        with mock.patch.object(bg, "hash_snapshot", wraps=digest) as calculate:
            for i, (index, change) in enumerate(((0, b"board"), (1, b""), (1, b"x"),
                                                 (1, b"y"), (2, b"Project"), (0, b"Board")), 1):
                if index == 0:
                    state[0][:] = change
                else:
                    state[index] = change
                self.assertTrue(checker.tick())
                self.assertEqual(checker.last_hash, digest(*state))
                self.assertFalse(checker.tick())
                self.assertEqual(calculate.call_count, i)

    def test_edit_before_ui_delivery_discards_clean_result_even_without_a_poll(self):
        original = (b"board", b"rules", b"project")
        for index in range(3):
            with self.subTest(input=index):
                state = list(original)
                ui, results = [], []
                checker = bg.BackgroundChecker(
                    lambda: tuple(state), lambda *args: args, results.append,
                    quiet_time_s=0, submit=lambda job: job(),
                    dispatch_ui=lambda fn, arg: ui.append(lambda: fn(arg)),
                )
                self.assertTrue(checker.tick())
                state[index] = b"changed"
                ui.pop()()
                self.assertEqual(results, [])
                # Undo before the next poll. Do not retain the discarded report's hash.
                state[index] = original[index]
                self.assertTrue(checker.tick())
                ui.pop()()
                self.assertEqual(results, [original])
                self.assertFalse(checker.tick())

    def test_editor_verification_cannot_publish_after_stop_or_revalidate_errors(self):
        events = []
        collect = events.append
        verify = mock.Mock(side_effect=RuntimeError("editor closed"))
        checker = bg.BackgroundChecker(
            lambda: "board", lambda *_: "result", collect, collect,
            validate_result=verify, quiet_time_s=0, submit=lambda job: job(),
        )
        self.assertTrue(checker.tick())
        verify.assert_called_once()
        self.assertEqual(str(events.pop()), "editor closed")
        verify.side_effect = checker.stop
        self.assertTrue(checker.tick())
        self.assertEqual(events, [])
        checker.invalidate(RuntimeError("late"))
        self.assertEqual(events, [])

    def test_initial_hash_and_zero_quiet_time_and_dispatch_ui(self):
        clock = FakeClock(0.0)
        ex = ManualExecutor()
        dispatched = []
        state = {"board": "v0"}
        chk = bg.BackgroundChecker(
            lambda: state["board"],
            lambda b, _d: {"board": b.decode("utf-8")},
            lambda r: dispatched.append(("res", r)),
            quiet_time_s=0.0,
            clock=clock,
            initial_hash=bg.hash_snapshot(b"v0", None),
            dispatch_ui=lambda cb, arg: dispatched.append(("ui", cb(arg))),
            submit=ex.submit,
        )
        # Matching initial_hash does not run.
        self.assertFalse(chk.tick())
        # First edit runs immediately when quiet_time_s == 0.
        state["board"] = "v1"
        self.assertTrue(chk.tick())
        ex.run_next()
        self.assertEqual(dispatched[0], ("res", {"board": "v1"}))
        self.assertEqual(dispatched[1][0], "ui")

    def test_snapshot_none_errors_and_stop_discards_inflight(self):
        clock = FakeClock(0.0)
        ex = ManualExecutor()
        errors = []
        results = []
        mode = ["none"]

        def provider():
            if mode[0] == "none":
                return None
            if mode[0] == "raise":
                raise OSError("cannot snapshot")
            if mode[0] == "bad_tuple":
                return ("a", "b", "c", "d")
            return mode[0]

        def runner(b, _d):
            if b == b"bad_run":
                raise RuntimeError("runner failed")
            return {"board": b.decode("utf-8")}

        chk = bg.BackgroundChecker(
            provider,
            runner,
            results.append,
            on_error=errors.append,
            quiet_time_s=0.0,
            clock=clock,
            submit=ex.submit,
        )
        # None snapshot is skipped cleanly.
        self.assertFalse(chk.tick())
        self.assertEqual(errors, [])

        # Snapshot exception and malformed snapshot report via on_error.
        mode[0] = "raise"
        self.assertFalse(chk.tick())
        self.assertIsInstance(errors[-1], OSError)
        mode[0] = "bad_tuple"
        self.assertFalse(chk.tick())
        self.assertIsInstance(errors[-1], ValueError)

        # Runner exception reports once and does not spam on unchanged polls.
        mode[0] = "bad_run"
        self.assertTrue(chk.tick())
        ex.run_next()
        self.assertEqual(len(errors), 3)
        self.assertFalse(chk.tick())
        self.assertEqual(len(errors), 3)

        # stop() while check is in flight discards result even if started again before it finishes.
        mode[0] = "good_run"
        self.assertTrue(chk.tick())
        chk.stop()
        # Simulate restart before the old queued job completes: gen mismatch still discards it!
        with chk._lock:
            chk._stopped = False
        ex.run_next()
        self.assertEqual(results, [])
        chk.stop()
        self.assertFalse(chk.tick())

        # stop() occurring during snapshot_provider() prevents dispatch.
        chk2 = bg.BackgroundChecker(
            lambda: (chk2.stop(), "x")[1],
            runner,
            results.append,
            on_error=None,  # None on_error is safe
            quiet_time_s=0.0,
            clock=clock,
            submit=ex.submit,
        )
        self.assertFalse(chk2.tick())
        chk2._deliver(None, None)
        chk2._deliver(results.append, {"ignored": True})
        self.assertEqual(results, [])


class ThreadedAndRealServeTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.mkdtemp()

    def tearDown(self):
        shutil.rmtree(self.tmp)

    def test_real_threads_start_idempotent_stale_discard_and_clean_stop(self):
        state = {"board": "v1"}
        entered_first = threading.Event()
        release_first = threading.Event()
        got_v2 = threading.Event()
        results = []

        def runner(b, _d):
            if b == b"v1":
                entered_first.set()
                release_first.wait(timeout=5.0)
            return {"board": b.decode("utf-8")}

        def on_result(rep):
            results.append(rep)
            if rep["board"] == "v2":
                got_v2.set()

        chk = bg.BackgroundChecker(
            lambda: state["board"],
            runner,
            on_result,
            poll_interval_s=0.01,
            quiet_time_s=0.03,
        )
        chk.start()
        chk.start()  # idempotent
        self.assertTrue(chk.running)
        self.assertTrue(entered_first.wait(timeout=5.0), "first background check did not start")

        # Edit board while v1 check is blocked in flight, then release v1.
        state["board"] = "v2"
        # Wait until poll loop observes v2 before releasing v1.
        deadline = threading.Event()
        while chk.last_hash != bg.hash_snapshot(b"v2", None):
            deadline.wait(0.005)
        release_first.set()

        self.assertTrue(got_v2.wait(timeout=5.0), "v2 result was not delivered")
        self.assertEqual(results, [{"board": "v2"}])

        chk.stop()
        chk.stop()  # idempotent
        self.assertFalse(chk.running)
        alive = [t.name for t in threading.enumerate() if t.name.startswith("hyperdrc-bg-")]
        self.assertEqual(alive, [])

    def test_launch_after_stop_clears_inflight(self):
        chk = bg.BackgroundChecker(lambda: b"x", lambda b, d: {}, lambda r: None, quiet_time_s=0.0)
        chk.stop()
        chk._inflight_gen = 1
        chk._launch(1, b"h", (b"x", None))
        self.assertFalse(chk.inflight)

    @unittest.skipUnless(os.environ.get("HD_BIN"), "HD_BIN not set")
    def test_end_to_end_with_real_hyperdrc_serve(self):
        pool = ServePool()
        board_path = os.path.join(self.tmp, "live.kicad_pcb")
        state = {"board": BOARD_BAD}
        reports = []
        got_bad = threading.Event()
        got_clean = threading.Event()

        def on_result(rep):
            reports.append(rep)
            if rep["counts"].get("clearance") == 1:
                got_bad.set()
            elif rep["counts"].get("clearance", 0) == 0:
                got_clean.set()

        try:
            runner = bg.make_serve_runner(pool, board_path, os.environ["HD_BIN"], board_name="live.kicad_pcb")
            chk = bg.BackgroundChecker(
                lambda: (state["board"], None),
                runner,
                on_result,
                poll_interval_s=0.02,
                quiet_time_s=0.04,
            )
            chk.start()
            try:
                self.assertTrue(got_bad.wait(timeout=10.0), "initial violation report not received")
                state["board"] = BOARD_CLEAN
                self.assertTrue(got_clean.wait(timeout=10.0), "updated clean report not received")
            finally:
                chk.stop()
            self.assertGreaterEqual(len(reports), 2)
            self.assertEqual(reports[0]["counts"]["clearance"], 1)
            self.assertEqual(reports[-1]["counts"].get("clearance", 0), 0)
        finally:
            pool.close_all()


class ActionBackgroundToggleTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.mkdtemp()
        self.board = os.path.join(self.tmp, "b.kicad_pcb")
        Path(self.board).write_text(BOARD_BAD, encoding="utf-8")

    def tearDown(self):
        test_plugin.load_action()
        shutil.rmtree(self.tmp)

    def test_board_snapshot_provider_and_create_checker(self):
        action = test_plugin.load_action()
        dru = os.path.join(self.tmp, "b.kicad_dru")
        Path(dru).write_bytes(b"(version 1)\n")
        board = types.SimpleNamespace(GetFileName=lambda: self.board)
        work = os.path.join(self.tmp, "work")

        prov = action.make_board_snapshot_provider(board, lambda p, _b: shutil.copyfile(self.board, p), work)
        b_bytes, d_bytes, project = prov()
        self.assertIsNone(project)
        self.assertIn(b"(kicad_pcb", b_bytes)
        self.assertEqual(d_bytes, b"(version 1)\n")
        self.assertFalse(os.path.exists(os.path.join(work, ".poll-b.kicad_pcb")))

        # SaveBoard returning False raises and removes staging file.
        def bad_save(p, _b):
            Path(p).write_text("partial", encoding="utf-8")
            return False

        bad_prov = action.make_board_snapshot_provider(board, bad_save, work)
        with self.assertRaises(RuntimeError):
            bad_prov()
        self.assertFalse(os.path.exists(os.path.join(work, ".poll-b.kicad_pcb")))

        # Unnamed board works with dru=None.
        unnamed = types.SimpleNamespace(GetFileName=lambda: "")
        u_prov = action.make_board_snapshot_provider(unnamed, lambda p, _b: shutil.copyfile(self.board, p), work)
        self.assertIsNone(u_prov()[1])

        # create_background_checker wires provider + ServePool runner.
        procs = []
        pool = ServePool(popen=lambda cmd, **kw: procs.append(test_plugin.FakeServeProcess(cmd)) or procs[-1])
        try:
            got = []
            ex = ManualExecutor()
            chk = action.create_background_checker(
                board,
                "hd",
                lambda p, _b: shutil.copyfile(self.board, p),
                got.append,
                pool=pool,
                quiet_time_s=0.0,
                submit=ex.submit,
            )
            self.assertTrue(chk.tick())
            ex.run_next()
            self.assertEqual(len(got), 1)
            self.assertEqual(len(procs), 1)
        finally:
            pool.close_all()

    @unittest.skipUnless(os.environ.get("HD_BIN"), "HD_BIN not set")
    def test_saved_project_changes_alone_update_background_results(self):
        action = test_plugin.load_action()
        board = types.SimpleNamespace(GetFileName=lambda: self.board)
        project = Path(self.board).with_suffix(".kicad_pro")
        project.write_bytes(b'{"net_settings":{"classes":[{"name":"Default","clearance":0.1}]}}')
        reports = []
        jobs = []
        pool = ServePool()
        self.addCleanup(pool.close_all)
        save = lambda path, _: Path(path).write_text(BOARD_BAD, encoding="utf-8")
        report = action.run_board_check(board, os.environ["HD_BIN"], save, pool=pool)
        self.assertEqual(report["counts"].get("clearance", 0), 0)
        checker = action.create_background_checker(
            board, os.environ["HD_BIN"], save, reports.append, pool=pool,
            initial_hash=action.current_board_hash(board, pool), quiet_time_s=0, submit=jobs.append,
        )
        self.assertFalse(checker.tick())
        project.write_bytes(b'{"net_settings":{"classes":[{"name":"Default","clearance":0.25}]}}')
        self.assertTrue(checker.tick())
        # The worker must use the project bytes from the poll, even if the file changes again.
        project.write_bytes(b'{"net_settings":{"classes":[{"name":"Default","clearance":0.1}]}}')
        checked = []
        runner = checker._runner

        def record(*snapshot):
            checked.append(runner(*snapshot))
            return checked[-1]

        with mock.patch.object(checker, "_runner", record):
            jobs.pop()()
        self.assertEqual(checked[-1]["counts"]["clearance"], 1)
        self.assertEqual(reports, [])  # The completed report is already stale.
        self.assertTrue(checker.tick())
        jobs.pop()()
        self.assertEqual(reports[-1]["counts"].get("clearance", 0), 0)
        project.unlink()
        self.assertTrue(checker.tick())
        jobs.pop()()
        self.assertEqual(reports[-1]["counts"]["clearance"], 1)
        self.assertFalse(checker.tick())

    def test_checkbox_restart_cannot_overwrite_a_running_check(self):
        action = test_plugin.load_action()
        board = types.SimpleNamespace(GetFileName=lambda: self.board)
        pool = ServePool()
        self.addCleanup(pool.close_all)
        state = [BOARD_BAD]
        save = lambda path, _: Path(path).write_text(state[0])
        jobs, results = [], []

        def create():
            return action.create_background_checker(
                board, "hd", save, results.append, pool=pool, quiet_time_s=0, submit=jobs.append,
            )

        old = create()
        self.assertTrue(old.tick())
        old.stop(timeout=0)
        state[0] = BOARD_CLEAN
        new = create()
        self.assertTrue(new.tick())
        pool.check = mock.Mock(side_effect=lambda key, exe, path: Path(path).read_text())
        # The queued old job wakes up only after the new worker has finished.
        jobs.pop()()
        jobs.pop()()
        self.assertEqual(results, [BOARD_CLEAN])
        pool.check.assert_called_once()
        self.assertEqual(Path(pool.check.call_args.args[2]).read_text(), BOARD_CLEAN)

    def test_delivery_never_waits_for_a_poll_waiting_on_the_swig_ui(self):
        action = test_plugin.load_action()
        board = types.SimpleNamespace(GetFileName=lambda: self.board)
        ui, results, errors = [], [], []
        waiting = threading.Event()

        def dispatch(fn, *args):
            ui.append(lambda: fn(*args))
            if not args:  # The poll has queued its SaveBoard call on this thread.
                waiting.set()

        provider = action.make_board_snapshot_provider(
            board, lambda path, _: shutil.copyfile(self.board, path), self.tmp,
            dispatch_ui=dispatch, ui_timeout_s=2,
        )
        checker = bg.BackgroundChecker(
            provider, lambda *args: args[0], results.append, errors.append,
            quiet_time_s=0, submit=lambda job: job(), dispatch_ui=dispatch,
        )
        self.assertTrue(checker.tick())
        poll = threading.Thread(target=checker.tick)
        poll.start()
        try:
            self.assertTrue(waiting.wait(2))
            ui.pop(0)()  # Result delivery precedes the poll's snapshot.
            self.assertEqual(results, [])
        finally:
            ui.pop(0)()
            poll.join(3)
        self.assertFalse(poll.is_alive())
        for callback in ui:
            callback()
        self.assertEqual(errors, [])
        self.assertEqual(results, [BOARD_BAD.encode()])
        self.assertFalse(checker.tick())

    def test_board_snapshot_provider_marshals_to_ui_thread_and_cancels(self):
        action = test_plugin.load_action()
        board = types.SimpleNamespace(GetFileName=lambda: self.board)
        work = os.path.join(self.tmp, "work-marshal")

        # 1. Worker thread call is marshaled onto the UI thread via dispatch_ui.
        ui_tid = threading.get_ident()
        observed_tids = []
        queue = []
        queued_evt = threading.Event()

        def dispatch_ui(fn, *args):
            queue.append((fn, args))
            queued_evt.set()

        def save_recording_tid(path, _b):
            observed_tids.append(threading.get_ident())
            shutil.copyfile(self.board, path)

        prov = action.make_board_snapshot_provider(
            board, save_recording_tid, work, dispatch_ui=dispatch_ui, ui_thread_id=ui_tid, ui_timeout_s=2.0
        )
        out = {}

        def worker():
            out["res"] = prov()

        t = threading.Thread(target=worker)
        t.start()
        self.assertTrue(queued_evt.wait(timeout=2.0))
        fn, args = queue.pop(0)
        fn(*args)  # execute on UI thread
        t.join(timeout=2.0)
        self.assertFalse(t.is_alive())
        self.assertEqual(observed_tids, [ui_tid])
        self.assertIn(b"(kicad_pcb", out["res"][0])

        # 2. Exceptions raised on UI thread propagate back to worker thread.
        queued_evt.clear()

        def failing_save(_path, _b):
            raise RuntimeError("save failed on ui")

        prov_err = action.make_board_snapshot_provider(
            board, failing_save, work, dispatch_ui=dispatch_ui, ui_thread_id=ui_tid, ui_timeout_s=2.0
        )
        err_box = {}

        def worker_err():
            try:
                prov_err()
            except Exception as exc:
                err_box["exc"] = exc

        t2 = threading.Thread(target=worker_err)
        t2.start()
        self.assertTrue(queued_evt.wait(timeout=2.0))
        fn, args = queue.pop(0)
        fn(*args)
        t2.join(timeout=2.0)
        self.assertIsInstance(err_box.get("exc"), RuntimeError)
        self.assertIn("save failed on ui", str(err_box["exc"]))

        # 3. cancel_event unblocks worker immediately without running save_board (prevents Destroy deadlock).
        cancel = threading.Event()
        queued_evt.clear()
        called = []
        prov_cancel = action.make_board_snapshot_provider(
            board, lambda p, _b: called.append(p), work,
            dispatch_ui=dispatch_ui, ui_thread_id=ui_tid, cancel_event=cancel, ui_timeout_s=5.0,
        )
        cancel_out = {}

        def worker_cancel():
            cancel_out["res"] = prov_cancel()

        t3 = threading.Thread(target=worker_cancel)
        t3.start()
        self.assertTrue(queued_evt.wait(timeout=2.0))
        cancel.set()
        t3.join(timeout=2.0)
        self.assertFalse(t3.is_alive())
        self.assertIsNone(cancel_out["res"])
        # Late queued UI callback sees cancel_event and does not touch board.
        fn, args = queue.pop(0)
        fn(*args)
        self.assertEqual(called, [])
        # Already-cancelled provider returns None immediately.
        self.assertIsNone(prov_cancel())

        # 4. Timeout raises TimeoutError when UI thread never drains dispatch_ui.
        prov_timeout = action.make_board_snapshot_provider(
            board, save_recording_tid, work,
            dispatch_ui=lambda _fn: None, ui_thread_id=ui_tid, ui_timeout_s=0.03,
        )
        to_box = {}

        def worker_timeout():
            try:
                prov_timeout()
            except Exception as exc:
                to_box["exc"] = exc

        t4 = threading.Thread(target=worker_timeout)
        t4.start()
        t4.join(timeout=2.0)
        self.assertIsInstance(to_box.get("exc"), TimeoutError)

    def test_findings_dialog_background_toggle_lifecycle(self):
        messages = []
        dialogs = []
        action = test_plugin.load_action(with_kicad=True, messages=messages, board_file=self.board, dialogs=dialogs)
        sys.modules["wx"] = make_wx_with_checkbox(messages, dialogs)
        # Re-import action so it picks up CheckBox on fake wx.
        sys.modules.pop("hyperdrc.action", None)
        action = importlib.import_module("hyperdrc.action")

        board = sys.modules["pcbnew"]._board
        initial_report = {
            "seconds": 0.005,
            "counts": {"clearance": 1},
            "violations": [{"severity": "error", "description": "old violation"}],
        }
        created = []

        class FakeBg:
            def __init__(self, on_result, on_error, dispatch_ui):
                self.on_result = on_result
                self.on_error = on_error
                self.dispatch_ui = dispatch_ui
                self.started = 0
                self.stopped = 0

            def start(self):
                self.started += 1

            def stop(self):
                self.stopped += 1

        def factory(on_result, on_error, dispatch_ui):
            f = FakeBg(on_result, on_error, dispatch_ui)
            created.append(f)
            return f

        dlg = action.make_swig_findings_dialog(None, board, initial_report, binary="hd", background_factory=factory)
        # Off by default: zero background checker created.
        self.assertIsNotNone(dlg.bg_toggle)
        self.assertFalse(dlg.bg_toggle.GetValue())
        self.assertEqual(created, [])

        # Turning toggle ON starts background checker; second _start_background is idempotent.
        dlg.bg_toggle.toggle(True)
        dlg._start_background()
        self.assertEqual(len(created), 1)
        self.assertEqual(created[0].started, 1)

        # Background report updates header and listbox.
        created[0].on_result({
            "seconds": 0.002,
            "counts": {"clearance": 2},
            "violations": [
                {"severity": "error", "description": "v1"},
                {"severity": "warning", "description": "v2"},
            ],
        })
        self.assertIn("2 violations", dlg.header.label)
        self.assertEqual(dlg.listbox.choices, ["[error] v1", "[warning] v2"])

        # Background error updates header without crashing.
        created[0].on_error(RuntimeError("serve crashed"))
        self.assertIn("background check failed: serve crashed", dlg.header.label)
        self.assertEqual(dlg.listbox.choices, [])
        self.assertEqual(dlg.violations, [])
        self.assertIsNone(dlg.report)

        # Turning toggle OFF stops the checker.
        dlg.bg_toggle.toggle(False)
        self.assertEqual(created[0].stopped, 1)

        # Turning toggle ON again and destroying the dialog stops it and ignores late callbacks.
        dlg.bg_toggle.toggle(True)
        self.assertEqual(len(created), 2)
        dlg.Destroy()
        self.assertEqual(created[1].stopped, 1)
        prev_label = dlg.header.label
        dlg.update_report({"violations": [], "seconds": 0.0})
        dlg.on_background_error(RuntimeError("late"))
        self.assertEqual(dlg.header.label, prev_label)

        # Also exercise the default (non-factory) background path with real ServePool mock,
        # both with existing board copy (non-None initial_hash) and without (None initial_hash).
        procs = []
        pool = ServePool(popen=lambda cmd, **kw: procs.append(test_plugin.FakeServeProcess(cmd)) or procs[-1])
        try:
            dlg2 = action.make_swig_findings_dialog(None, board, initial_report, binary="hd", pool=pool)
            self.assertIsNone(action.current_board_hash(board, pool=pool))
            action.sync_board_copy(board, self.board, pool.work_dir_for(action.canonical_board_key(self.board)),
                                   lambda p, _b: shutil.copyfile(self.board, p))
            self.assertIsNotNone(action.current_board_hash(board, pool=pool))
            dlg2.bg_toggle.toggle(True)
            self.assertTrue(dlg2._bg_checker.running)
            dlg2.bg_toggle.toggle(False)
            # The copy may contain a result that the UI never received.
            with mock.patch.object(action.BackgroundChecker, "start"):
                dlg2.bg_toggle.toggle(True)
                self.assertIsNone(dlg2._bg_checker.last_hash)
            with mock.patch.object(action.pcbnew, "GetBoard", return_value=None):
                dlg2.listbox.select_and_fire(0)
                self.assertIn("open board changed", dlg2.header.label)
                checker = dlg2._bg_checker
                checker._deliver(checker._on_result, initial_report, result=True)
                self.assertIn("open board changed", dlg2.header.label)
                self.assertIsNone(dlg2.report)
            dlg2.Destroy()
            self.assertIsNone(dlg2._bg_checker)
        finally:
            pool.close_all()

    def test_queued_runner_error_rechecks_rules_at_delivery_without_recursing(self):
        messages, dialogs = [], []
        action = test_plugin.load_action(with_kicad=True, messages=messages, board_file=self.board, dialogs=dialogs)
        sys.modules["wx"] = make_wx_with_checkbox(messages, dialogs)
        sys.modules.pop("hyperdrc.action", None)
        action = importlib.import_module("hyperdrc.action")

        board = sys.modules["pcbnew"]._board
        initial_report = {
            "seconds": 0.005,
            "counts": {"clearance": 1},
            "violations": [{"severity": "error", "description": "initial finding"}],
        }
        dlg = action.make_swig_findings_dialog(None, board, initial_report, binary="hd")

        state = {"board": b"board-1", "dru": b"(bad rule)"}
        jobs, ui_queue = [], []
        runner_calls = []

        def provider():
            return state["board"], state["dru"], None

        def runner(b_bytes, d_bytes, _p):
            runner_calls.append((b_bytes, d_bytes))
            if d_bytes == b"(bad rule)":
                raise RuntimeError("bad custom rule")
            return {"seconds": 0.001, "counts": {}, "violations": []}

        checker = bg.BackgroundChecker(
            provider,
            runner,
            dlg.update_report,
            on_error=dlg.on_background_error,
            quiet_time_s=0.0,
            submit=jobs.append,
            dispatch_ui=lambda fn, arg: ui_queue.append(lambda: fn(arg)),
        )
        # 1. Bad rules trigger a worker error that is queued for UI delivery.
        self.assertTrue(checker.tick())
        self.assertEqual(len(jobs), 1)
        jobs.pop(0)()
        self.assertEqual(len(ui_queue), 1)

        # 2. User fixes the rules BEFORE UI delivery, without another tick().
        state["dru"] = b"(version 1)"
        ui_queue.pop(0)()

        # Stale error must NOT reach on_background_error or clear the findings list.
        self.assertIs(dlg.report, initial_report)
        self.assertEqual(dlg.listbox.choices, ["[error] initial finding"])
        self.assertNotIn("background check failed", dlg.header.label)

        # 3. Next tick checks the fixed rules and delivers the fresh clean result.
        self.assertTrue(checker.tick())
        jobs.pop(0)()
        ui_queue.pop(0)()
        self.assertEqual(dlg.violations, [])
        self.assertEqual(dlg.listbox.choices, [])
        self.assertIn("0 violations", dlg.header.label)

        # 4. If rules stay broken at delivery, the runner error IS delivered and clears findings.
        state["dru"] = b"(bad rule)"
        self.assertTrue(checker.tick())
        jobs.pop(0)()
        ui_queue.pop(0)()
        self.assertIsNone(dlg.report)
        self.assertIn("background check failed: bad custom rule", dlg.header.label)

        # 5. A snapshot error raised during runner-error delivery must NOT recurse into _refresh().
        refresh_calls = 0
        errors = []
        ui_queue2, jobs2 = [], []
        broken_snap = {"fail": False}

        def snap_provider():
            nonlocal refresh_calls
            refresh_calls += 1
            if broken_snap["fail"]:
                raise RuntimeError("snapshot disappeared")
            return b"board-2", b"(bad rule)", None

        chk2 = bg.BackgroundChecker(
            snap_provider,
            runner,
            lambda _r: None,
            on_error=errors.append,
            quiet_time_s=0.0,
            submit=jobs2.append,
            dispatch_ui=lambda fn, arg: ui_queue2.append(lambda: fn(arg)),
        )
        self.assertTrue(chk2.tick())
        self.assertEqual(refresh_calls, 1)
        jobs2.pop(0)()
        self.assertEqual(len(ui_queue2), 1)
        broken_snap["fail"] = True
        ui_queue2.pop(0)()  # Runs delivery refresh -> snapshot fails -> calls invalidate() -> queues snapshot error.
        self.assertEqual(refresh_calls, 2)
        self.assertEqual(len(ui_queue2), 1)
        ui_queue2.pop(0)()  # Delivers snapshot error WITHOUT calling _refresh() again.
        self.assertEqual(refresh_calls, 2)
        self.assertEqual([str(e) for e in errors], ["snapshot disappeared"])
        dlg.Destroy()


if __name__ == "__main__":
    unittest.main()
