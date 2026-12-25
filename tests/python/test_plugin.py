#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 Lee Farrand
"""Tests for the KiCad action plugin, its persistent --serve client, and findings UI helpers."""
import importlib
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
PLUGIN = str(ROOT / "kicad_plugin")
sys.path.insert(0, PLUGIN)
sys.path.insert(0, str(ROOT / "tools"))
import check_schema  # noqa: E402

try:
    import jsonschema  # noqa: F401
    HAS_JSONSCHEMA = True
except ImportError:
    HAS_JSONSCHEMA = False

BOARD = """(kicad_pcb (version 20241229) (layers (0 "F.Cu" signal) (2 "B.Cu" signal))
 (net 0 "") (net 1 "GND") (net 2 "+5V")
 (segment (start 0 0) (end 10 0) (width 0.25) (layer "F.Cu") (net 1) (uuid "t1"))
 (segment (start 0 0.4) (end 10 0.4) (width 0.25) (layer "F.Cu") (net 2) (uuid "t2"))
 (footprint "R" (layer "F.Cu") (at 50 50) (pad "1" smd rect (at 0 0) (size 1 1) (layers "F.Cu")))
 (zone (net 1) (layer "B.Cu") (uuid "z1") (polygon (pts (xy 0 0) (xy 5 0) (xy 5 5)))))
"""


def validate_serve_request(line):
    """Validate one JSON Lines request sent by the plugin against serve-request.schema.json."""
    obj = json.loads(line)
    if HAS_JSONSCHEMA:
        errors = check_schema.validate_instance(obj, check_schema.REQUEST_SCHEMA)
        if errors:
            raise AssertionError("plugin emitted invalid protocol request %r: %s" % (obj, errors))
    return obj


class FakePipe:
    """Line-buffered stdin pipe that invokes a handler for each flushed request line."""

    def __init__(self, on_line, fail_write=False, fail_close=False):
        self._on_line = on_line
        self._fail_write = fail_write
        self._fail_close = fail_close
        self.closed = False
        self._buf = ""

    def write(self, data):
        if self._fail_write or self.closed:
            raise BrokenPipeError("broken pipe")
        self._buf += data
        while "\n" in self._buf:
            line, self._buf = self._buf.split("\n", 1)
            self._on_line(line)
        return len(data)

    def flush(self):
        if self._fail_write:
            raise BrokenPipeError("broken pipe")

    def close(self):
        self.closed = True
        if self._fail_close:
            raise OSError("close failed")


class FakeStdout:
    def __init__(self):
        self.lines = []
        self.closed = False

    def push(self, line):
        self.lines.append(line)

    def readline(self):
        if not self.lines:
            return ""
        return self.lines.pop(0)

    def close(self):
        self.closed = True


class FakeStderr:
    def __init__(self, text="", fail_read=False):
        self._text = text
        self._fail_read = fail_read
        self.closed = False

    def read(self):
        if self._fail_read:
            raise OSError("stderr unreadable")
        return self._text

    def close(self):
        self.closed = True


class FakeServeProcess:
    """In-memory fake hyperdrc --serve subprocess speaking protocol v1."""

    def __init__(self, cmd, handler=None, stderr_text="", fail_write=False,
                 fail_wait=False, fail_terminate=False, fail_close=False, fail_stderr=False):
        self.cmd = list(cmd)
        self.requests = []
        self.raw_lines = []
        self.returncode = None
        self.terminated = False
        self.killed = False
        self._handler = handler
        self._fail_wait = fail_wait
        self._fail_terminate = fail_terminate
        self.stdout = FakeStdout()
        self.stderr = FakeStderr(stderr_text, fail_read=fail_stderr)
        self.stdin = FakePipe(self._handle_line, fail_write=fail_write, fail_close=fail_close)

    def _handle_line(self, line):
        self.raw_lines.append(line)
        req = validate_serve_request(line)
        self.requests.append(req)
        if self._handler is not None:
            reply = self._handler(self, req)
        else:
            reply = self._default_reply(req)
        if reply is None:
            self.returncode = 1
            return
        if isinstance(reply, str):
            self.stdout.push(reply)
        else:
            self.stdout.push(json.dumps(reply) + "\n")

    def _default_reply(self, req):
        op = req.get("op")
        if op == "hello":
            return {"ok": True, "op": "hello", "version": 1, "hyperdrc_version": "0.1.0"}
        if op == "check":
            return {
                "ok": True,
                "op": "check",
                "exit_code": 0,
                "report": {"violations": [], "counts": {}, "seconds": 0.001, "input": req["input"]},
            }
        if op == "quit":
            self.returncode = 0
            return {"ok": True, "op": "quit"}
        return {"ok": False, "exit_code": 1, "code": "unknown_op", "error": "unknown"}

    def poll(self):
        return self.returncode

    def wait(self, timeout=None):
        if self._fail_wait and not self.killed:
            raise subprocess.TimeoutExpired(self.cmd, timeout or 1)
        if self.returncode is None:
            self.returncode = 0
        return self.returncode

    def terminate(self):
        self.terminated = True
        if self._fail_terminate:
            raise OSError("terminate refused")
        if not self._fail_wait:
            self.returncode = -15

    def kill(self):
        self.killed = True
        self.returncode = -9


class FakeUuid:
    def __init__(self, value):
        self._value = value

    def AsString(self):
        return self._value


class FakeBoardItem:
    def __init__(self, uuid_str, selected=False):
        self.m_Uuid = FakeUuid(uuid_str)
        self.selected = selected

    def SetSelected(self):
        self.selected = True

    def ClearSelected(self):
        self.selected = False


def make_fake_wx(messages, dialogs=None, with_dialog=True):
    wx = types.ModuleType("wx")
    wx.OK, wx.ICON_ERROR, wx.ICON_INFORMATION = 1, 2, 4
    wx.ID_OK = 5100
    wx.VERTICAL = 8
    wx.ALL, wx.LEFT, wx.RIGHT, wx.EXPAND, wx.ALIGN_RIGHT = 1, 2, 4, 8, 16
    wx.DEFAULT_DIALOG_STYLE, wx.RESIZE_BORDER = 32, 64
    wx.EVT_LISTBOX, wx.EVT_LISTBOX_DCLICK, wx.EVT_CHECKBOX = 101, 102, 103
    wx.MessageBox = lambda text, title, style: messages.append((text, style))

    if with_dialog:
        class Dialog:
            def __init__(self, parent, title="", style=0):
                self.parent = parent
                self.title = title
                self.style = style
                self.sizer = None
                self.size = None
                self.shown = False
                self.destroyed = False
                if dialogs is not None:
                    dialogs.append(self)

            def SetSizer(self, sizer):
                self.sizer = sizer

            def SetSize(self, size):
                self.size = size

            def ShowModal(self):
                self.shown = True
                return wx.ID_OK

            def Destroy(self):
                self.destroyed = True

        class BoxSizer:
            def __init__(self, orient):
                self.orient = orient
                self.children = []

            def Add(self, widget, *args):
                self.children.append((widget, args))

        class StaticText:
            def __init__(self, parent, label=""):
                self.parent = parent
                self.label = label

            def SetLabel(self, label):
                self.label = label

        class CheckBox:
            def __init__(self, parent, label=""):
                self.parent = parent
                self.label = label
                self.value = False
                self.handlers = {}

            def SetValue(self, value):
                self.value = bool(value)

            def GetValue(self):
                return self.value

            def Bind(self, event, fn):
                self.handlers[event] = fn

            def toggle_and_fire(self, value):
                self.value = bool(value)
                self.handlers[wx.EVT_CHECKBOX](None)

        class ListBox:
            def __init__(self, parent, choices=()):
                self.parent = parent
                self.choices = list(choices)
                self.handlers = {}
                self.selection = -1

            def Bind(self, event, fn):
                self.handlers[event] = fn

            def GetSelection(self):
                return self.selection

            def select_and_fire(self, index, event=wx.EVT_LISTBOX):
                self.selection = index
                self.handlers[event](None)

        class Button:
            def __init__(self, parent, button_id, label):
                self.parent = parent
                self.button_id = button_id
                self.label = label

        wx.Dialog = Dialog
        wx.BoxSizer = BoxSizer
        wx.StaticText = StaticText
        wx.CheckBox = CheckBox
        wx.ListBox = ListBox
        wx.Button = Button

    return wx


def load_action(with_kicad=False, messages=None, board_file="", save=None,
                dialogs=None, with_dialog=True, items=None):
    """Import (or re-import) the plugin, optionally with fake pcbnew/wx modules."""
    old_action = sys.modules.get("hyperdrc.action")
    if old_action is not None and hasattr(old_action, "SERVE_POOL"):
        old_action.SERVE_POOL.close_all()
    for m in ("hyperdrc", "hyperdrc.action", "hyperdrc.background", "hyperdrc.findings", "hyperdrc.serve_client", "pcbnew", "wx"):
        sys.modules.pop(m, None)
    if not with_kicad:
        sys.modules["pcbnew"] = None
        sys.modules["wx"] = None
    if with_kicad:
        pcbnew = types.ModuleType("pcbnew")
        board_items = list(items or [])
        focused = []
        refreshes = []

        class ActionPlugin:
            def register(self):
                self.defaults()
                self.registered = True

        class KIID:
            def __init__(self, value):
                self.value = value

        class Board:
            def __init__(self):
                self._file = board_file

            def GetFileName(self):
                return self._file

            def ResolveItem(self, kiid):
                target = kiid.value.lower()
                for item in board_items:
                    if item.m_Uuid.AsString().lower() == target:
                        return item
                return None

            def GetLayerID(self, name):
                return {"F.Cu": 0, "B.Cu": 2}.get(name, -1)

            def GetTracks(self):
                return board_items

        board_obj = Board()
        pcbnew.ActionPlugin = ActionPlugin
        pcbnew.KIID = KIID
        pcbnew.UNDEFINED_LAYER = -1
        pcbnew.GetBoard = lambda: board_obj
        pcbnew.SaveBoard = save or (lambda path, board: shutil.copy(board.GetFileName(), path))
        pcbnew.GetCurrentSelection = lambda: [i for i in board_items if i.selected]
        pcbnew.FocusOnItem = lambda item, layer=-1: focused.append((item, layer))
        pcbnew.Refresh = lambda: refreshes.append(True)
        pcbnew._focused = focused
        pcbnew._refreshes = refreshes
        pcbnew._board = board_obj
        sys.modules["pcbnew"] = pcbnew
        sys.modules["wx"] = make_fake_wx(messages, dialogs=dialogs, with_dialog=with_dialog)
    return importlib.import_module("hyperdrc.action")


class Proc:
    def __init__(self, rc, err=""):
        self.returncode, self.stderr, self.stdout = rc, err, ""


class HelperTests(unittest.TestCase):
    def setUp(self):
        self.action = load_action()
        self.tmp = tempfile.mkdtemp()

    def tearDown(self):
        self.action.SERVE_POOL.close_all()
        shutil.rmtree(self.tmp)

    def test_no_kicad_means_no_plugin_class(self):
        self.assertFalse(hasattr(self.action, "HyperDrcAction"))
        pkg = importlib.import_module("hyperdrc")  # __init__ swallows the import failure
        self.assertTrue(pkg)

    def test_find_checker(self):
        exe = os.path.join(self.tmp, "bin", self.action.EXE)
        os.makedirs(os.path.dirname(exe))
        with open(exe, "w") as f:
            f.write("#!/bin/sh\n")
        os.chmod(exe, 0o755)
        missing = os.path.join(self.tmp, "missing")
        self.assertEqual(self.action.find_checker({}, here=self.tmp, which=lambda n: None), exe)
        self.assertEqual(self.action.find_checker({"HYPERDRC": exe}, here=missing, which=lambda n: None), exe)
        self.assertEqual(self.action.find_checker({}, here=missing, which=lambda n: os.path.join(missing, n)),
                         os.path.join(missing, "hyperdrc"))
        self.assertIsNone(self.action.find_checker({}, here=missing, which=lambda n: None))

    def test_command(self):
        pro = os.path.join(self.tmp, "b.kicad_pro")
        self.assertEqual(self.action.command("hd", "b.kicad_pcb", pro, "r.json"),
                         ["hd", "--input", "b.kicad_pcb", "--report", "r.json", "-q"])
        open(pro, "w").close()
        self.assertEqual(self.action.command("hd", "b.kicad_pcb", pro, "r.json")[-2:], ["--project", pro])
        self.assertNotIn("--project", self.action.command("hd", "b", None, "r"))

    def test_summary(self):
        report = {"seconds": 0.0123, "counts": {"clearance": 2, "track_width": 1},
                  "violations": [{"description": "clearance: one"}, {"type": "clearance"}, {"description": "w"}],
                  "stats": {"footprints_not_checked": 3, "zones_not_checked": 1},
                  "notes": ["custom rules in b.kicad_dru are not applied yet", "irrelevant"]}
        s = self.action.summary(report, limit=2)
        self.assertIn("3 violations (clearance: 2, track_width: 1) in 0.012 s.", s)
        self.assertIn("  clearance: one", s)
        self.assertIn("  clearance\n", s)
        self.assertIn("... and 1 more", s)
        self.assertIn("Not checked yet: 3 footprints (pads), 1 zones (not filled).", s)
        self.assertIn("custom rules", s)
        self.assertNotIn("irrelevant", s)
        header = self.action.summary(report, include_violations=False)
        self.assertIn("3 violations", header)
        self.assertNotIn("... and", header)
        s = self.action.summary({"violations": [], "seconds": 0, "stats": {"pads_not_checked": 7, "zones_not_checked": 0}})
        self.assertIn("Not checked yet: 7 pads. Run", s)
        s = self.action.summary({"violations": [], "seconds": 0, "stats": {"zones": 4, "zones_not_checked": 2}})
        self.assertIn("Not checked yet: 2 zones (not filled). Run", s)
        self.assertNotIn("Not checked", self.action.summary({"violations": [], "stats": {"zones": 3, "zones_not_checked": 0}}))
        self.assertNotIn("Not checked", self.action.summary({"violations": [], "stats": {"pads_not_checked": 0}}))
        self.assertEqual(self.action.summary({"violations": [{"description": "x"}], "seconds": 1}), "1 violation in 1.000 s.\n  x")

    def test_unchecked_tracks(self):
        stats = {"track_joints_unchecked": 2, "track_lengths_unchecked": 1}
        self.assertIn("Not checked yet: 2 track joint(s), 1 track length(s).",
                      self.action.summary({"stats": stats}))
        self.assertNotIn("Not checked", self.action.summary({"stats": dict.fromkeys(stats, 0)}))

    def test_run_check_failures(self):
        with self.assertRaises(RuntimeError) as e:
            self.action.run_check("hd", "b", None, run=lambda *a, **k: Proc(1, "boom"))
        self.assertIn("boom", str(e.exception))
        with self.assertRaises(RuntimeError):  # exit 0 but no report
            self.action.run_check("hd", "b", None, run=lambda *a, **k: Proc(0))

    def test_finding_label_and_focus_helpers(self):
        self.assertEqual(self.action.finding_label({"severity": "error", "description": "short"}), "[error] short")
        self.assertEqual(self.action.finding_label({"type": "clearance"}), "clearance")
        self.assertEqual(self.action.canonical_board_key(""), "")

        # Resolve via fallback scan when ResolveItem raises or is missing.
        t1 = FakeBoardItem("UUID-1", selected=True)
        t2 = FakeBoardItem("uuid-2")
        no_uuid = types.SimpleNamespace()

        class FallbackBoard:
            def ResolveItem(self, kiid):
                raise RuntimeError("unsupported")

            def GetTracks(self):
                return [no_uuid, t1]

            def Zones(self):
                return [t2]

            def GetLayerID(self, name):
                return 0 if name == "F.Cu" else -1

        focused = []
        refreshed = []
        fake_pcb = types.SimpleNamespace(
            KIID=lambda s: s,
            UNDEFINED_LAYER=-1,
            GetCurrentSelection=lambda: [t1],
            FocusOnItem=lambda item, layer: focused.append((item, layer)),
            Refresh=lambda: refreshed.append(True),
        )
        board = FallbackBoard()
        self.assertIsNone(self.action.resolve_item_by_uuid(board, "", fake_pcb))
        self.assertIsNone(self.action.resolve_item_by_uuid(board, "missing", fake_pcb))
        found = self.action.focus_violation(
            board,
            {"layer": "F.Cu", "items": [{"uuid": "uuid-2"}, {"uuid": "UUID-2"}, {"uuid": ""}, {"uuid": "nope"}]},
            fake_pcb,
        )
        self.assertEqual(found, [t2])
        self.assertFalse(t1.selected)
        self.assertTrue(t2.selected)
        self.assertEqual(focused, [(t2, 0)])
        self.assertEqual(len(refreshed), 1)

        # Missing optional pcbnew hooks (GetCurrentSelection / FocusOnItem / Refresh) do not crash.
        plain_pcb = types.SimpleNamespace()
        plain_board = types.SimpleNamespace(GetTracks=lambda: [types.SimpleNamespace(m_Uuid="raw-id")])
        self.assertEqual(len(self.action.focus_violation(plain_board, {"items": [{"uuid": "raw-id"}]}, plain_pcb)), 1)

    def test_sync_board_copy_removes_stale_dru_and_staging_on_error(self):
        src = os.path.join(self.tmp, "b.kicad_pcb")
        src_dru = os.path.join(self.tmp, "b.kicad_dru")
        work = os.path.join(self.tmp, "work")
        os.makedirs(work)
        Path(src).write_text(BOARD, encoding="utf-8")
        Path(src_dru).write_text("(version 1)\n", encoding="utf-8")

        copy = self.action.sync_board_copy(None, src, work, lambda p, _b: shutil.copyfile(src, p))
        copy_dru = os.path.splitext(copy)[0] + ".kicad_dru"
        self.assertTrue(os.path.exists(copy_dru))

        # Removing source .kicad_dru removes stale copied .kicad_dru on next sync.
        os.remove(src_dru)
        self.action.sync_board_copy(None, src, work, lambda p, _b: shutil.copyfile(src, p))
        self.assertFalse(os.path.exists(copy_dru))

        # Failed save cleans up leftover staging file.
        def bad_save(path, _b):
            Path(path).write_text("partial", encoding="utf-8")
            return False

        with self.assertRaises(RuntimeError):
            self.action.sync_board_copy(None, src, work, bad_save)
        self.assertFalse(os.path.exists(os.path.join(work, ".staging-b.kicad_pcb")))

    @unittest.skipUnless(os.environ.get("HD_BIN"), "HD_BIN not set")
    def test_run_check_with_real_hyperdrc(self):
        board = os.path.join(self.tmp, "b.kicad_pcb")
        Path(board).write_text(BOARD, encoding="utf-8")
        report = self.action.run_check(os.environ["HD_BIN"], board, None)
        self.assertEqual(report["counts"], {"clearance": 1})
        self.assertIn("1 violation (clearance: 1)", self.action.summary(report))


class ServeClientAndPoolTests(unittest.TestCase):
    def setUp(self):
        load_action()
        self.sc = importlib.import_module("hyperdrc.serve_client")
        self.tmp = tempfile.mkdtemp()

    def tearDown(self):
        shutil.rmtree(self.tmp)

    def test_serve_command_with_and_without_project(self):
        pro = os.path.join(self.tmp, "b.kicad_pro")
        self.assertEqual(self.sc.serve_command("hd", pro), ["hd", "--serve"])
        Path(pro).write_text("{}", encoding="utf-8")
        self.assertEqual(self.sc.serve_command("hd", pro, ("-v",)), ["hd", "--serve", "--project", pro, "-v"])

    def test_client_handshake_reuse_and_clean_quit(self):
        procs = []

        def popen(cmd, **kw):
            p = FakeServeProcess(cmd)
            procs.append(p)
            return p

        client = self.sc.ServeClient("hd", popen=popen)
        self.assertEqual(client.hyperdrc_version, "0.1.0")
        self.assertTrue(client.is_alive())
        r1 = client.check("a.kicad_pcb")
        r2 = client.check("a.kicad_pcb")
        self.assertEqual(r1["input"], "a.kicad_pcb")
        self.assertEqual(r2["input"], "a.kicad_pcb")
        client.close()
        client.close()  # idempotent
        self.assertFalse(client.is_alive())
        self.assertEqual(len(procs), 1)
        self.assertEqual([r["op"] for r in procs[0].requests], ["hello", "check", "check", "quit"])
        self.assertTrue(procs[0].stdin.closed and procs[0].stdout.closed and procs[0].stderr.closed)

    def test_client_handshake_and_reply_errors(self):
        # OSError starting process.
        with self.assertRaises(self.sc.ServeCrashedError):
            self.sc.ServeClient("hd", popen=mock.Mock(side_effect=OSError("no such binary")))

        # Unsupported version refused cleanly.
        def unsupported(proc, req):
            return {"ok": False, "op": "hello", "exit_code": 1, "code": "unsupported_version",
                    "error": "unsupported protocol version 1", "supported_versions": [2]}

        with self.assertRaises(self.sc.UnsupportedVersionError):
            self.sc.ServeClient("hd", popen=lambda cmd, **kw: FakeServeProcess(cmd, handler=unsupported))

        # Generic handshake error.
        def bad_hello_err(proc, req):
            return {"ok": False, "op": "hello", "exit_code": 1, "code": "invalid_request", "error": "bad hello"}

        with self.assertRaises(self.sc.ProtocolError):
            self.sc.ServeClient("hd", popen=lambda cmd, **kw: FakeServeProcess(cmd, handler=bad_hello_err))

        # Mismatched or boolean version in ok=true hello reply.
        for bad_ver in (2, True):
            def wrong_ver(proc, req, v=bad_ver):
                return {"ok": True, "op": "hello", "version": v, "hyperdrc_version": "0.1.0"}

            with self.assertRaises(self.sc.ProtocolError):
                self.sc.ServeClient("hd", popen=lambda cmd, **kw: FakeServeProcess(cmd, handler=wrong_ver))

        # EOF with stderr text, invalid JSON, non-object JSON, broken pipe, unreadable stderr.
        with self.assertRaises(self.sc.ServeCrashedError) as cm:
            self.sc.ServeClient("hd", popen=lambda cmd, **kw: FakeServeProcess(cmd, handler=lambda p, r: None, stderr_text="segfault"))
        self.assertIn("segfault", str(cm.exception))

        with self.assertRaises(self.sc.ServeCrashedError):
            self.sc.ServeClient("hd", popen=lambda cmd, **kw: FakeServeProcess(cmd, handler=lambda p, r: None, fail_stderr=True))

        with self.assertRaises(self.sc.ServeCrashedError):
            self.sc.ServeClient("hd", popen=lambda cmd, **kw: FakeServeProcess(cmd, handler=lambda p, r: "not-json\n"))

        with self.assertRaises(self.sc.ServeCrashedError):
            self.sc.ServeClient("hd", popen=lambda cmd, **kw: FakeServeProcess(cmd, handler=lambda p, r: "[]\n"))

        with self.assertRaises(self.sc.ServeCrashedError):
            self.sc.ServeClient("hd", popen=lambda cmd, **kw: FakeServeProcess(cmd, fail_write=True))

        # Malformed check reply (missing report dict), protocol error on check, and closed client check.
        def malformed_check(proc, req):
            if req["op"] == "hello":
                return proc._default_reply(req)
            return {"ok": True, "op": "check", "exit_code": 0, "report": "bad"}

        c = self.sc.ServeClient("hd", popen=lambda cmd, **kw: FakeServeProcess(cmd, handler=malformed_check))
        with self.assertRaises(self.sc.ServeCrashedError):
            c.check("b.kicad_pcb")
        c.close()
        with self.assertRaises(self.sc.ServeCrashedError):
            c.check("b.kicad_pcb")

    def test_client_close_fallback_to_terminate_and_kill(self):
        # Unresponsive to quit -> terminate; fail_close on stdin is ignored.
        p1 = FakeServeProcess(["hd", "--serve"], fail_close=True)
        p1._handler = lambda p, r: p._default_reply(r) if r["op"] == "hello" else None
        c1 = self.sc.ServeClient("hd", popen=lambda cmd, **kw: p1)
        p1.returncode = None  # stays alive after quit
        p1._handler = lambda p, r: (_ for _ in ()).throw(OSError("hung"))
        c1.close()
        self.assertTrue(p1.terminated)

        # Unresponsive to terminate too -> kill.
        p2 = FakeServeProcess(["hd", "--serve"], fail_wait=True, fail_terminate=True)
        c2 = self.sc.ServeClient("hd", popen=lambda cmd, **kw: p2)
        p2._handler = lambda p, r: ""  # stays alive (returncode remains None) after quit
        c2.close()
        self.assertTrue(p2.terminated)
        self.assertTrue(p2.killed)

    def test_pool_reuse_crash_restart_guard_and_board_switch(self):
        procs = []
        crash_first_check = [True]

        def popen(cmd, **kw):
            idx = len(procs)

            def handler(proc, req):
                if req["op"] == "hello":
                    return proc._default_reply(req)
                if req["op"] == "check" and idx == 0 and crash_first_check[0]:
                    crash_first_check[0] = False
                    return None  # simulate crash mid-check
                return proc._default_reply(req)

            p = FakeServeProcess(cmd, handler=handler)
            procs.append(p)
            return p

        pool = self.sc.ServePool(popen=popen, max_boards=2, max_restarts=1)
        try:
            # First process crashes on check -> pool restarts once and succeeds.
            rep = pool.check("/boards/a.kicad_pcb", "hd", "a_copy.kicad_pcb")
            self.assertEqual(rep["input"], "a_copy.kicad_pcb")
            self.assertEqual(len(procs), 2)

            # Second check on same board reuses process #2, and recreates work_dir if OS pruned it.
            a_work = pool.work_dir_for("/boards/a.kicad_pcb")
            shutil.rmtree(a_work)
            self.assertTrue(os.path.isdir(pool.work_dir_for("/boards/a.kicad_pcb")))
            pool.check("/boards/a.kicad_pcb", "hd", "a_copy.kicad_pcb")
            self.assertEqual(len(procs), 2)

            # Switching to board B starts a second persistent process; switching to board C evicts A cleanly.
            pool.check("/boards/b.kicad_pcb", "hd", "b_copy.kicad_pcb")
            self.assertEqual(len(procs), 3)
            a_dir = pool._entries["/boards/a.kicad_pcb"].work_dir
            self.assertTrue(os.path.isdir(a_dir))

            pool.check("/boards/c.kicad_pcb", "hd", "c_copy.kicad_pcb")
            self.assertEqual(len(procs), 4)
            self.assertEqual(procs[1].requests[-1]["op"], "quit")
            self.assertFalse(os.path.exists(a_dir))

            # Project appearing restarts that board's process cleanly.
            pro = os.path.join(self.tmp, "c.kicad_pro")
            Path(pro).write_text("{}", encoding="utf-8")
            pool.check("/boards/c.kicad_pcb", "hd", "c_copy.kicad_pcb", project=pro)
            self.assertEqual(len(procs), 5)
            self.assertEqual(procs[3].requests[-1]["op"], "quit")
            self.assertIn("--project", procs[4].cmd)

            # Closing an unknown board is a no-op.
            pool.close_board("/boards/unknown.kicad_pcb")
        finally:
            pool.close_all()

        # Verify restart-loop guard: every check crashes -> stops after max_restarts=1 (2 starts total).
        always_crash = []

        def crash_popen(cmd, **kw):
            def handler(proc, req):
                return proc._default_reply(req) if req["op"] == "hello" else None

            p = FakeServeProcess(cmd, handler=handler)
            always_crash.append(p)
            return p

        pool2 = self.sc.ServePool(popen=crash_popen, max_restarts=1)
        try:
            with self.assertRaises(self.sc.ServeCrashedError):
                pool2.check("/boards/x.kicad_pcb", "hd", "x.kicad_pcb")
            self.assertEqual(len(always_crash), 2)
        finally:
            pool2.close_all()

        # check_failed does NOT restart the warm process; protocol error DOES restart once.
        check_err_procs = []

        def check_err_popen(cmd, **kw):
            def handler(proc, req):
                if req["op"] == "hello":
                    return proc._default_reply(req)
                if req["op"] == "check" and req["input"] == "broken.kicad_pcb":
                    return {"ok": False, "op": "check", "exit_code": 1, "code": "check_failed", "error": "bad file"}
                if req["op"] == "check" and req["input"] == "proto.kicad_pcb":
                    return {"ok": False, "op": "check", "exit_code": 1, "code": "invalid_request", "error": "desync"}
                return proc._default_reply(req)

            p = FakeServeProcess(cmd, handler=handler)
            check_err_procs.append(p)
            return p

        pool3 = self.sc.ServePool(popen=check_err_popen, max_restarts=1)
        try:
            with self.assertRaises(self.sc.CheckError):
                pool3.check("/boards/y.kicad_pcb", "hd", "broken.kicad_pcb")
            self.assertEqual(len(check_err_procs), 1)
            # Same warm process handles the next valid check.
            pool3.check("/boards/y.kicad_pcb", "hd", "good.kicad_pcb")
            self.assertEqual(len(check_err_procs), 1)
            # Protocol error triggers restart once and fails on second protocol error.
            with self.assertRaises(self.sc.ProtocolError):
                pool3.check("/boards/y.kicad_pcb", "hd", "proto.kicad_pcb")
            self.assertEqual(len(check_err_procs), 2)
        finally:
            pool3.close_all()

    @unittest.skipUnless(os.environ.get("HD_BIN"), "HD_BIN not set")
    def test_real_serve_cache_hit_and_incremental_edit(self):
        board = os.path.join(self.tmp, "live.kicad_pcb")
        Path(board).write_text(BOARD, encoding="utf-8")
        # Run with -v on stderr so we can verify 0 elements parsed on unchanged check
        # and 1 element parsed on a single-track edit!
        client = self.sc.ServeClient(os.environ["HD_BIN"], extra_args=("--threads", "1", "-v"))
        try:
            r1 = client.check(board)
            r2 = client.check(board)
            Path(board).write_text(BOARD.replace("(end 10 0)", "(end 12 0)"), encoding="utf-8")
            r3 = client.check(board)
            if HAS_JSONSCHEMA:
                for rep in (r1, r2, r3):
                    self.assertEqual(check_schema.validate_instance(rep, check_schema.REPORT_SCHEMA), [])
            self.assertEqual(r1["counts"], {"clearance": 1})
            self.assertEqual(r2["counts"], r1["counts"])
            self.assertEqual(r3["counts"], {"clearance": 1})
            client.close()
            diag = client.stderr_text()
            self.assertIn("local check, 0 elements parsed", diag)
            self.assertIn("local check, 1 elements parsed", diag)
        finally:
            client.close()

    def test_stderr_draining_prevents_deadlock_and_bounds_buffer(self):
        # A noisy child process writing >128 KiB to stderr must not deadlock the pipe.
        script = (
            "import json, sys\n"
            "for line in sys.stdin:\n"
            "    req = json.loads(line)\n"
            "    op = req.get('op')\n"
            "    if op == 'hello':\n"
            "        print(json.dumps({'ok': True, 'op': 'hello', 'version': 1, 'hyperdrc_version': '0.1.0'}), flush=True)\n"
            "    elif op == 'check':\n"
            "        for i in range(2500):\n"
            "            sys.stderr.write(f'noisy-line-{i:04d} ' + 'x' * 64 + '\\n')\n"
            "        sys.stderr.flush()\n"
            "        print(json.dumps({'ok': True, 'op': 'check', 'exit_code': 0, 'report': {'violations': [], 'counts': {}, 'seconds': 0.0}}), flush=True)\n"
            "    elif op == 'quit':\n"
            "        print(json.dumps({'ok': True, 'op': 'quit'}), flush=True)\n"
            "        break\n"
        )
        client = self.sc.ServeClient(
            sys.executable,
            popen=lambda _cmd, **kw: subprocess.Popen([sys.executable, "-c", script], **kw),
        )
        try:
            rep = client.check("dummy.kicad_pcb")
            self.assertEqual(rep["counts"], {})
            client.close()
            tail = client.stderr_text().splitlines()
            self.assertLessEqual(len(tail), self.sc.STDERR_MAX_LINES)
            self.assertTrue(any("noisy-line-2499" in line for line in tail), tail[-5:])
            self.assertFalse(any("noisy-line-0000" in line for line in tail))
        finally:
            client.close()


class PluginTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.mkdtemp()
        self.board = os.path.join(self.tmp, "b.kicad_pcb")
        Path(self.board).write_text(BOARD, encoding="utf-8")
        self.old = os.environ.get("HYPERDRC")

    def tearDown(self):
        load_action()  # closes SERVE_POOL and restores plain module
        shutil.rmtree(self.tmp)
        if self.old is None:
            os.environ.pop("HYPERDRC", None)
        else:
            os.environ["HYPERDRC"] = self.old

    def plugin(self, messages, **kw):
        action = load_action(with_kicad=True, messages=messages, board_file=self.board, **kw)
        p = action.HyperDrcAction()
        p.register()
        return action, p

    def test_defaults_and_missing_binary(self):
        messages = []
        action, p = self.plugin(messages)
        self.assertEqual(p.name, "HyperDRC")
        self.assertTrue(p.registered)
        action.find_checker = lambda: None
        p.Run()
        self.assertIn("not found", messages[-1][0])

    def test_failure_is_shown_not_raised(self):
        messages = []
        action, p = self.plugin(messages, save=lambda path, board: (_ for _ in ()).throw(IOError("disk full")))
        action.find_checker = lambda: "hd"
        p.Run()
        self.assertIn("HyperDRC failed: disk full", messages[-1][0])

    def test_save_returns_false(self):
        messages = []
        action, p = self.plugin(messages, save=lambda path, board: False)
        action.find_checker = lambda: "hd"
        p.Run()
        self.assertIn("could not save the board copy", messages[-1][0])
        self.assertEqual(messages[-1][1], 1 | 2)

    def test_rules_copy_failure(self):
        messages = []
        os.mkdir(os.path.splitext(self.board)[0] + ".kicad_dru")
        action, p = self.plugin(messages)
        action.find_checker = lambda: "hd"
        action.SERVE_POOL.check = mock.Mock()
        p.Run()
        action.SERVE_POOL.check.assert_not_called()
        self.assertIn("HyperDRC failed", messages[-1][0])
        self.assertEqual(messages[-1][1], 1 | 2)

    def test_unnamed_board_and_clean_messagebox(self):
        messages = []
        dialogs = []

        def save(path, board):
            return shutil.copyfile(self.board, path)

        action = load_action(with_kicad=True, messages=messages, dialogs=dialogs, save=save)
        action.find_checker = lambda: "hd"
        calls = []

        def fake_check(key, binary, path, project=None):
            calls.append((key, os.path.basename(path), project))
            return {"violations": [], "counts": {}, "seconds": 0.002}

        action.SERVE_POOL.check = fake_check
        action.HyperDrcAction().Run()
        self.assertEqual(calls, [("", "board.kicad_pcb", None)])
        self.assertEqual(dialogs, [])
        self.assertIn("0 violations", messages[-1][0])

    def test_findings_dialog_selects_and_zooms_items(self):
        messages = []
        dialogs = []
        t1 = FakeBoardItem("t1")
        t2 = FakeBoardItem("t2")
        action, p = self.plugin(messages, dialogs=dialogs, items=[t1, t2])
        action.find_checker = lambda: "hd"
        report = {
            "seconds": 0.005,
            "counts": {"clearance": 1},
            "violations": [{
                "type": "clearance",
                "severity": "error",
                "layer": "F.Cu",
                "description": "clearance: 0.150 mm < 0.200 mm",
                "items": [{"uuid": "t1"}, {"uuid": "t2"}],
            }],
        }
        action.SERVE_POOL.check = lambda *a, **k: report
        p.Run()
        self.assertEqual(len(dialogs), 1)
        dlg = dialogs[0]
        self.assertTrue(dlg.shown and dlg.destroyed)
        self.assertEqual(dlg.listbox.choices, ["[error] clearance: 0.150 mm < 0.200 mm"])
        # Out-of-range selection does nothing; valid selection selects and focuses items.
        dlg.listbox.select_and_fire(-1)
        pcbnew = sys.modules["pcbnew"]
        self.assertEqual(pcbnew._focused, [])
        dlg.listbox.select_and_fire(0)
        self.assertTrue(t1.selected and t2.selected)
        self.assertEqual(pcbnew._focused, [(t1, 0)])
        self.assertEqual(len(pcbnew._refreshes), 1)

    @unittest.skipUnless(os.environ.get("HD_BIN"), "HD_BIN not set")
    def test_custom_rules_on_board_copy(self):
        os.environ["HYPERDRC"] = os.environ["HD_BIN"]
        base = os.path.join(self.tmp, "board rev.2")
        self.board = base + ".kicad_pcb"
        for tracks, rules, expected in [
                ([(1005, 5, 1012, 5, 0.2), (1012, 5, 1006, 8, 0.3)],
                 "(rule a (constraint track_angle (min 10)))\n(rule w (constraint track_width (min 0.3mm)))",
                 ("track_width: 1", "1 track joint(s)")),
                ([(-800, -800, 800, 800, 0.2)], "(rule len (constraint track_segment_length (max 1000mm)))",
                 ("0 violations", "1 track length(s)"))]:
            with self.subTest(rules=rules):
                with open(self.board, "w") as f:
                    f.write('(kicad_pcb (version 20241229) (layers (0 "F.Cu" signal) (2 "B.Cu" signal)) (net 1 "N")')
                    for track in tracks:
                        f.write('(segment (start %g %g) (end %g %g) (width %g) (layer "F.Cu") (net 1))' % track)
                    f.write(")")
                with open(base + ".kicad_dru", "w") as f:
                    f.write("(version 1)\n" + rules)
                messages = []
                _, plugin = self.plugin(messages, with_dialog=False)
                plugin.Run()
                text, style = messages[-1]
                self.assertEqual(style, 1 | 4, text)
                for part in expected:
                    self.assertIn(part, text)
                with open(base + ".kicad_dru") as f:
                    self.assertEqual(f.read(), "(version 1)\n" + rules)

    @unittest.skipUnless(os.environ.get("HD_BIN"), "HD_BIN not set")
    def test_run_end_to_end_reuses_real_serve_process(self):
        os.environ["HYPERDRC"] = os.environ["HD_BIN"]
        messages = []
        dialogs = []
        t1 = FakeBoardItem("t1")
        t2 = FakeBoardItem("t2")
        action, p = self.plugin(messages, dialogs=dialogs, items=[t1, t2])
        p.Run()
        key = action.canonical_board_key(self.board)
        pid1 = action.SERVE_POOL._entries[key].client._proc.pid
        # Second Run on the same board reuses the exact same hyperdrc --serve process.
        p.Run()
        pid2 = action.SERVE_POOL._entries[key].client._proc.pid
        self.assertEqual(pid1, pid2)
        self.assertEqual(len(dialogs), 2)
        self.assertEqual(len(dialogs[0].listbox.choices), 1)
        dialogs[0].listbox.select_and_fire(0)
        self.assertTrue(t1.selected or t2.selected)
        action.SERVE_POOL.close_all()
        self.assertEqual(len(action.SERVE_POOL._entries), 0)


if __name__ == "__main__":
    unittest.main()
