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
import threading
import types
import unittest
from unittest import mock

from macho_fixtures import ARM, X64, fake_macho, invalid_images, universal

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

BOARD = """(kicad_pcb (version 20241229) (layers (0 "F.Cu" signal) (2 "B.Cu" signal) (25 "Edge.Cuts" user))
 (net 0 "") (net 1 "GND") (net 2 "+5V")
 (gr_rect (start -5 -5) (end 60 60) (stroke (width 0.05)) (fill no) (layer "Edge.Cuts") (uuid "e0"))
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
    wx.ID_OK, wx.ID_CANCEL = 5100, 5101
    wx.EVT_CLOSE, wx.EVT_BUTTON = 104, 105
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
                self.layouts = 0
                self.handlers = {}
                self.modal = False
                self.shown = False
                self.destroyed = False
                if dialogs is not None:
                    dialogs.append(self)

            def SetSizer(self, sizer):
                self.sizer = sizer

            def SetSize(self, size):
                self.size = size

            def GetClientSize(self):
                return self.size

            def Layout(self):
                self.layouts += 1

            def Bind(self, event, handler, id=None):
                self.handlers[event, id] = handler

            def Show(self):
                self.shown = True

            def ShowModal(self):
                self.modal = True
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

            def Wrap(self, width):
                self.wrap_width = width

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

            def Set(self, items):
                self.choices = list(items)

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

        def save_board(path, board, aSkipSettings=False):
            if not aSkipSettings:
                raise AssertionError("SaveBoard would redirect the active project")
            return save(path, board) if save else shutil.copy(board.GetFileName(), path)

        pcbnew.SaveBoard = save_board
        pcbnew.GetCurrentSelection = lambda: [i for i in board_items if i.selected]
        pcbnew.FocusOnItem = lambda item, layer=-1: focused.append((item, layer))
        pcbnew.Refresh = lambda: refreshes.append(True)
        pcbnew._focused = focused
        pcbnew._refreshes = refreshes
        pcbnew._board = board_obj
        sys.modules["pcbnew"] = pcbnew
        sys.modules["wx"] = make_fake_wx(messages, dialogs=dialogs, with_dialog=with_dialog)
        sys.modules["wx"].GetApp = lambda: object()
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
        pkg = importlib.import_module("hyperdrc")
        with mock.patch.object(sys, "stderr", new_callable=io.StringIO) as err:
            importlib.reload(pkg)
        self.assertFalse(hasattr(pkg, "HyperDrcAction"))
        self.assertEqual(err.getvalue(), "")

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
        report["violations"][0]["items"] = [{"line": 45}]
        self.assertIn("temporary copy", self.action.summary(report, include_violations=False))
        self.assertIn("temporary copy", self.action.summary(report))
        s = self.action.summary({"violations": [], "seconds": 0, "stats": {"pads_not_checked": 7, "zones_not_checked": 0}})
        self.assertIn("Not checked yet: 7 pads. Run", s)
        s = self.action.summary({"violations": [], "seconds": 0, "stats": {"zones": 4, "zones_not_checked": 2}})
        self.assertIn("Not checked yet: 2 zones (not filled). Run", s)
        s = self.action.summary({"violations": [], "seconds": 0, "stats": {"zones_not_checked": 1, "items_not_checked": 3}})
        self.assertIn("Not checked yet: 1 zones (not filled), 3 items of a kind HyperDRC does not check. Run", s)
        self.assertNotIn("Not checked", self.action.summary({"violations": [], "stats": {"items_not_checked": 0}}))
        self.assertNotIn("Not checked", self.action.summary({"violations": [], "stats": {"zones": 3, "zones_not_checked": 0}}))
        self.assertNotIn("Not checked", self.action.summary({"violations": [], "stats": {"pads_not_checked": 0}}))
        self.assertEqual(self.action.summary({"violations": [{"description": "x"}], "seconds": 1}), "1 violation in 1.000 s.\n  x")

    def test_unchecked_tracks(self):
        stats = {"track_joints_unchecked": 2, "track_lengths_unchecked": 1, "net_lengths_unchecked": 3, "zone_pairs_unchecked": 4}
        self.assertIn("Not checked yet: 2 track joint(s), 1 track length(s), 3 net length(s), 4 zone pair(s).",
                      self.action.summary({"stats": stats}))
        self.assertNotIn("Not checked", self.action.summary({"stats": dict.fromkeys(stats, 0)}))

    def test_unchecked_annular_widths(self):
        report = {"complete": False, "stats": {"annular_widths_unchecked": 2}}
        header = self.action.summary(report, include_violations=False)
        self.assertTrue(header.startswith("The check is incomplete.\n0 violations"))
        self.assertIn("annular width on 2 pad layer(s)", header)
        report["stats"]["annular_widths_unchecked"] = 0
        self.assertNotIn("annular width", self.action.summary(report))
        for clean in ({}, {"complete": True, "stats": report["stats"]}):
            self.assertEqual(self.action.summary(clean), "0 violations in 0.000 s.")

    def test_incomplete_pair_checks_are_visible_even_without_findings(self):
        notes = ["diff_pair_gap not fully checked: coordinate outside the integer range or a custom pad boundary",
                 "diff_pair_uncoupled not fully checked: integer range, uncertain gap or unread copper"]
        for include in (False, True):
            text = self.action.summary({"complete": False, "notes": notes}, include_violations=include)
            self.assertTrue(text.startswith("The check is incomplete."))
            for note in notes:
                self.assertIn(note, text)
        self.assertNotIn("The check is incomplete.", self.action.summary({"complete": True}))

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
        # Each track touches nothing, so it is dangling too.
        self.assertEqual(report["counts"], {"clearance": 1, "track_dangling": 2})
        self.assertIn("3 violations (clearance: 1, track_dangling: 2)", self.action.summary(report))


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
        # Keep all four verbose reports for this test. The normal 64-line buffer
        # drops the cache hit before the second edit finishes.
        with mock.patch.object(self.sc, "STDERR_MAX_LINES", 256):
            client = self.sc.ServeClient(os.environ["HD_BIN"], extra_args=("--threads", "1", "-v"))
        try:
            r1 = client.check(board)
            r2 = client.check(board)
            extended = BOARD.replace("(end 10 0)", "(end 12 0)")
            Path(board).write_text(extended, encoding="utf-8")
            r3 = client.check(board)
            if HAS_JSONSCHEMA:
                for rep in (r1, r2, r3):
                    self.assertEqual(check_schema.validate_instance(rep, check_schema.REPORT_SCHEMA), [])
            self.assertEqual(r1["counts"], {"clearance": 1, "track_dangling": 2})
            self.assertEqual(r2["counts"], r1["counts"])
            self.assertEqual(r2["violations"], r1["violations"])
            self.assertEqual(r3["counts"], r1["counts"])
            # Moving the second track clears the clearance error. Both tracks still dangle.
            Path(board).write_text(extended.replace(" 0.4)", " 2.0)"), encoding="utf-8")
            moved = client.check(board)
            self.assertEqual(moved["counts"], {"track_dangling": 2})
            self.assertCountEqual([v["items"][0]["uuid"] for v in moved["violations"]], ["t1", "t2"])
            client.close()
            checks = [line for line in client.stderr_text().splitlines() if line.startswith("local check,")]
            self.assertEqual(checks, [f"local check, {n} elements parsed" for n in (0, 1, 1)])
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

    def test_registration_failure_is_reported_inside_kicad(self):
        action, _ = self.plugin([])
        with mock.patch.object(action.HyperDrcAction, "register", side_effect=RuntimeError("no toolbar")), \
                mock.patch.object(sys, "stderr", new_callable=io.StringIO) as err:
            importlib.reload(sys.modules["hyperdrc"])
        self.assertIn("plugin not loaded: no toolbar", err.getvalue())

    def test_import_outside_the_editor_does_not_register_a_swig_plugin(self):
        action, _ = self.plugin([])
        with mock.patch.object(action.HyperDrcAction, "register") as register:
            with mock.patch.object(action.wx, "GetApp", return_value=None):
                importlib.reload(sys.modules["hyperdrc"])
            register.assert_not_called()
            importlib.reload(sys.modules["hyperdrc"])
            register.assert_called_once_with()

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

    @unittest.skipUnless(os.environ.get("HD_BIN"), "HD_BIN not set")
    def test_swig_checks_and_polls_the_active_project_after_a_board_rename(self):
        action, _ = self.plugin([])
        board = action.pcbnew.GetBoard()
        active = object()
        board.GetProject = lambda: active
        folder = Path(self.tmp, "project")
        folder.mkdir()
        project = folder / "active.kicad_pro"
        rules = folder / "b.kicad_dru"
        strict = b'{"board":{"design_settings":{"rules":{"min_track_width":0.3}}}}'
        project.write_bytes(strict)
        rules.write_bytes(b"(version 1)\n(rule relax (constraint clearance (min 0.1mm)))\n")
        for wrong in (Path(self.board).with_suffix(".kicad_pro"), Path(self.board).with_suffix(".kicad_dru"),
                      folder / "active.kicad_dru", folder / "b.kicad_pro"):
            wrong.write_bytes(b"wrong file")
        manager = types.SimpleNamespace(GetProject=lambda name: active if name == str(project) else None)
        action.pcbnew.GetSettingsManager = lambda: manager
        action.pcbnew.ResolveProjectPath = mock.Mock(return_value=str(project))
        binary = os.environ["HD_BIN"]
        report, digest = action.run_board_check(board, binary, action._save_board_only, include_hash=True)
        self.assertEqual(report["counts"]["track_width"], 2)
        self.assertNotIn("clearance", report["counts"])
        self.assertEqual(digest, action.hash_snapshot(Path(self.board).read_bytes(), rules.read_bytes(), strict))
        action.pcbnew.ResolveProjectPath.assert_called_once_with("${PROJECTNAME}.kicad_pro", active)
        jobs, reports, errors = [], [], []
        checker = action.create_background_checker(
            board, binary, action._save_board_only, reports.append, errors.append,
            initial_hash=digest, quiet_time_s=0, submit=jobs.append)
        self.assertFalse(checker.tick())
        project.write_bytes(b"{}")
        self.assertTrue(checker.tick())
        jobs.pop()()
        self.assertNotIn("track_width", reports[-1]["counts"])
        self.assertNotIn("clearance", reports[-1]["counts"])
        rules.unlink()
        self.assertTrue(checker.tick())
        jobs.pop()()
        self.assertEqual(reports[-1]["counts"]["clearance"], 1)
        action.pcbnew.ResolveProjectPath.return_value = self.board
        self.assertFalse(checker.tick())
        self.assertIsNone(checker.last_hash)
        self.assertIn("Cannot verify", str(errors.pop()))
        with self.assertRaisesRegex(RuntimeError, "Cannot verify"):
            action.run_board_check(board, binary, action._save_board_only)
        action.pcbnew.ResolveProjectPath.return_value = str(project)
        self.assertTrue(checker.tick())
        jobs.pop()()
        self.assertEqual(len(reports), 3)
        self.assertEqual(errors, [])

    def test_swig_verifies_the_project_pointer_and_directory(self):
        action, _ = self.plugin([])
        board = action.pcbnew.GetBoard()
        project = str(Path(self.board).with_suffix(".kicad_pro"))
        active = object()
        board.GetProject = lambda: active
        paths = {project: active}
        action.pcbnew.GetSettingsManager = lambda: types.SimpleNamespace(GetProject=paths.get)
        self.assertEqual(action._swig_rule_paths(board, self.board), (str(Path(self.tmp, "b.kicad_dru")), project))
        with self.assertRaisesRegex(RuntimeError, "Cannot verify"):
            action._swig_rule_paths(board, "")
        action.pcbnew.ResolveProjectPath = lambda name, obj: project
        self.assertEqual(action._swig_rule_paths(board, ""), (None, project))
        with mock.patch.object(os.path, "isdir", return_value=False):
            with self.assertRaisesRegex(RuntimeError, "project directory"):
                action._swig_rule_paths(board, self.board)
        paths[""] = active
        self.assertEqual(action._swig_rule_paths(board, ""), (None, None))
        with self.assertRaisesRegex(RuntimeError, "Cannot verify"):
            action._swig_rule_paths(board, self.board)
        board.GetProject = lambda: None
        with self.assertRaisesRegex(RuntimeError, "Cannot verify"):
            action._swig_rule_paths(board, self.board)

    def test_action_and_background_skip_project_save_as(self):
        dialogs = []
        action, plugin = self.plugin([], dialogs=dialogs)
        action.find_checker = lambda: "hd"
        action.SERVE_POOL.check = mock.Mock(return_value={"violations": [], "counts": {}, "seconds": 0.0})
        with mock.patch.object(action.pcbnew, "SaveBoard", wraps=action.pcbnew.SaveBoard) as save:
            plugin.Run()
            checker = dialogs[0]._background_factory(lambda report: None, None, None)
            checker.tick()
            self.assertEqual(save.call_count, 2)
            for call in save.call_args_list:
                self.assertEqual(call.args[1:], (action.pcbnew.GetBoard(), True))
                self.assertNotEqual(call.args[0], self.board)

    @unittest.skipUnless(os.environ.get("HD_BIN"), "HD_BIN not set")
    def test_toolbar_rerun_and_undo_after_a_delayed_worker(self):
        os.environ["HYPERDRC"] = os.environ["HD_BIN"]
        messages, dialogs = [], []
        action, plugin = self.plugin(messages, dialogs=dialogs)
        clean = BOARD.replace(" 0.4)", " 2.0)")
        Path(self.board).write_text(clean)
        plugin.Run()
        dlg = dialogs[-1]
        with mock.patch.object(action.BackgroundChecker, "start"):
            dlg.bg_toggle.toggle_and_fire(True)
        old = dlg._bg_checker
        old._quiet_time_s = 0
        entered, resume = threading.Event(), threading.Event()
        run = old._runner

        def delayed(*inputs):
            entered.set()
            resume.wait(10)
            return run(*inputs)

        old._runner = delayed
        Path(self.board).write_text(BOARD)
        self.assertTrue(old.tick())
        worker = old._worker_thread
        try:
            self.assertTrue(entered.wait(5))
            Path(self.board).write_text(clean)
            # Destroy times out before the previous worker enters the runner.
            stop = old.stop
            with mock.patch.object(old, "stop", side_effect=lambda: stop(timeout=0)):
                plugin.Run()
            self.assertTrue(dlg.destroyed)
            self.assertEqual(messages, [])
            self.assertNotIn("clearance", dialogs[-1].report["counts"])
        finally:
            resume.set()
            worker.join(5)
        self.assertFalse(worker.is_alive())
        key = action.canonical_board_key(self.board)
        staged = Path(action.SERVE_POOL.work_dir_for(key), "b.kicad_pcb")
        self.assertEqual(staged.read_text(), clean)
        # Independently overwrite the work copy before the first enable.
        # The initial digest must belong to the report displayed above.
        staged.write_text(BOARD)
        Path(self.board).write_text(BOARD)
        current = dialogs[-1]
        checker = current._background_factory(current.update_report, self.fail, None)
        checker._quiet_time_s = 0
        checker._submit = lambda job: job()
        self.assertTrue(checker.tick())
        self.assertEqual(current.report["counts"]["clearance"], 1)
        current.Destroy()

    def test_toolbar_does_not_wait_for_a_stopped_worker_to_release_the_copy(self):
        messages, dialogs = [], []
        action, plugin = self.plugin(messages, dialogs=dialogs)
        action.find_checker = lambda: "hd"
        action.SERVE_POOL.check = mock.Mock(return_value={"violations": []})
        plugin.Run()
        old = dialogs[-1]
        with mock.patch.object(action.BackgroundChecker, "start"):
            old.bg_toggle.toggle_and_fire(True)
        checker = old._bg_checker
        checker._quiet_time_s = 0
        entered, resume = threading.Event(), threading.Event()

        def busy(*args):
            entered.set()
            resume.wait(10)
            return {"violations": []}

        action.SERVE_POOL.check.side_effect = busy
        Path(self.board).write_text(BOARD + " ")
        self.assertTrue(checker.tick())
        worker = checker._worker_thread
        try:
            self.assertTrue(entered.wait(5))
            stop = checker.stop
            with mock.patch.object(checker, "stop", side_effect=lambda: stop(timeout=0)):
                plugin.Run()
            self.assertTrue(old.destroyed)
            self.assertIn("previous check is still running", messages[-1][0])
            self.assertEqual(action.SERVE_POOL.check.call_count, 2)
        finally:
            resume.set()
            worker.join(5)
        action.SERVE_POOL.check.side_effect = None
        plugin.Run()
        self.assertEqual(len(dialogs), 2)
        dialogs[-1].Destroy()

    def test_incomplete_checks_together_in_the_dialog_and_text_summary(self):
        notes = ["diff_pair_gap not fully checked: coordinate outside the integer range or a custom pad boundary",
                 "diff_pair_uncoupled not fully checked: integer range, uncertain gap or unread copper",
                 "net-tie pad groups not fully checked: complex outline",
                 "creepage not fully checked: graphic on a copper layer",
                 "fromTo() selected different items in another search order. KiCad can select a different path."]
        report = {"complete": False, "notes": notes, "stats": {"net_lengths_unchecked": 3,
                                                              "annular_widths_unchecked": 2,
                                                              "items_not_checked": 4,
                                                              "text_thickness_unchecked": 5}}
        action, _ = self.plugin([])
        dialog = action.make_swig_findings_dialog(None, action.pcbnew.GetBoard(), report)
        self.addCleanup(dialog.Destroy)
        for findings in ([], [{"type": "clearance", "items": [{"line": 12}]}]):
            current = dict(report, violations=findings)
            if findings:
                dialog.update_report(current)
            for text in (dialog.header.label, action.summary(current)):
                self.assertTrue(text.startswith("The check is incomplete.\n%d violation" % len(findings)))
                self.assertIn("3 net length(s)", text)
                self.assertIn("annular width on 2 pad layer(s)", text)
                self.assertIn("4 items of a kind HyperDRC does not check", text)
                self.assertIn("stroke thickness on 5 text item(s)", text)
                self.assertEqual("temporary copy" in text, bool(findings))
                for note in notes:
                    self.assertIn(note, text)
        self.assertEqual(dialog.header.wrap_width, dialog.GetClientSize()[0] - 16)
        self.assertEqual(dialog.layouts, 2)
        dialog.update_report({"complete": True})
        self.assertEqual(dialog.header.label, "0 violations in 0.000 s.")

    @unittest.skipUnless(os.environ.get("HD_BIN"), "HD_BIN not set")
    def test_unchecked_annular_width_before_zero_violations(self):
        os.environ["HYPERDRC"] = os.environ["HD_BIN"]
        board = Path(self.board)
        board.write_text("""(kicad_pcb (version 20241229) (layers (0 "F.Cu" signal) (2 "B.Cu" signal) (25 "Edge.Cuts" user))
 (gr_rect (start -5 -5) (end 10 10) (stroke (width 0.05)) (fill no) (layer "Edge.Cuts") (uuid "e0"))
 (footprint "L:J" (layer "F.Cu") (at 0 0)
  (pad "1" thru_hole custom (at 0 0) (size 1.6 1.6) (drill 0.8) (layers "*.Cu") (net "GND") (options (anchor circle)))
  (pad "1" thru_hole circle (at 1.2 0) (size 1.6 1.6) (drill 0.8) (layers "*.Cu") (net "GND"))))""")
        board.with_suffix(".kicad_dru").write_text("(version 1) (rule ring (constraint annular_width (max 2mm)))")
        messages, dialogs = [], []
        _, plugin = self.plugin(messages, dialogs=dialogs)
        for _ in range(2):
            plugin.Run()
            self.assertEqual(messages, [])
            text = dialogs[-1].header.label
            self.assertTrue(text.startswith("The check is incomplete.\n0 violations"), text)
            self.assertIn("annular width on 2 pad layer(s)", text)

    def test_unnamed_clean_board_can_start_background_checks(self):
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
        self.assertEqual(messages, [])
        dlg = dialogs[0]
        self.assertIn("0 violations", dlg.header.label)
        self.assertFalse(dlg.modal)
        checker = mock.Mock()
        dlg._background_factory = lambda *_: checker
        dlg.bg_toggle.toggle_and_fire(True)
        checker.start.assert_called_once()
        wx = sys.modules["wx"]
        dlg.handlers[wx.EVT_BUTTON, wx.ID_OK](None)
        checker.stop.assert_called_once()
        self.assertTrue(dlg.destroyed)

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
        self.assertTrue(dlg.shown)
        self.assertFalse(dlg.modal or dlg.destroyed)
        self.assertEqual(dlg.listbox.choices, ["[error] clearance: 0.150 mm < 0.200 mm"])
        # Out-of-range selection does nothing; valid selection selects and focuses items.
        dlg.listbox.select_and_fire(-1)
        pcbnew = sys.modules["pcbnew"]
        self.assertEqual(pcbnew._focused, [])
        dlg.listbox.select_and_fire(0)
        self.assertTrue(t1.selected and t2.selected)
        self.assertEqual(pcbnew._focused, [(t1, 0)])
        self.assertEqual(len(pcbnew._refreshes), 1)
        p.Run()
        self.assertTrue(dlg.destroyed)
        wx = sys.modules["wx"]
        dialogs[-1].handlers[wx.EVT_CLOSE, None](None)
        self.assertTrue(dialogs[-1].destroyed)
        p.Run()
        pcbnew.GetBoard = lambda: None
        dialogs[-1].listbox.select_and_fire(0)
        self.assertIn("open board changed", dialogs[-1].header.label)
        dialogs[-1].bg_toggle.toggle_and_fire(True)
        self.assertFalse(dialogs[-1].bg_toggle.GetValue())
        self.assertIn("open board changed", dialogs[-1].header.label)
        dialogs[-1].handlers[wx.EVT_BUTTON, wx.ID_CANCEL](None)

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
                with open(base + ".kicad_pro", "w") as f:     # the tracks' ends and outline are not the subject here
                    f.write('{"board": {"design_settings": {"rule_severities": {"track_dangling": "ignore", "invalid_outline": "ignore"}}}}')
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
    def test_unsaved_path_edit_and_saved_rule_change_on_one_server(self):
        binary = os.environ["HD_BIN"]
        os.environ["HYPERDRC"] = binary
        fixture = ROOT / "tests" / "kicad" / "from_to.kicad_pcb"
        board = Path(self.board)
        project = board.with_suffix(".kicad_pro")
        rules = board.with_suffix(".kicad_dru")
        for dest in (board, project, rules):
            shutil.copyfile(fixture.with_suffix(dest.suffix), dest)
        original = board.read_text(encoding="utf-8")
        broken = original.replace("(end 20 10)", "(end 18 10)")
        self.assertNotEqual(original, broken)
        baseline = rules.read_bytes()
        route = b'''\n(rule via_route (condition "A.fromTo('V1','V2')")
 (constraint length (max 9mm)) (constraint via_count (max 0)))\n'''
        rules.write_bytes(baseline + route)
        messages, dialogs = [], []

        def save(path, _board):
            Path(path).write_text(editor_text, encoding="utf-8")

        def verbose_server(cmd, **kwargs):
            return subprocess.Popen([*cmd, "--threads", "1", "-v"], **kwargs)

        def stable(report):
            return {k: v for k, v in report.items() if k not in ("seconds", "threads", "timing")}

        action, plugin = self.plugin(messages, dialogs=dialogs, save=save)
        action.SERVE_POOL = action.ServePool(popen=verbose_server)
        self.addCleanup(action.SERVE_POOL.close_all)
        # Retain diagnostics from all eight checks until the server exits.
        stderr_limit = mock.patch("hyperdrc.serve_client.STDERR_MAX_LINES", 512)
        stderr_limit.start()
        self.addCleanup(stderr_limit.stop)
        key = action.canonical_board_key(self.board)
        client = None
        # Break the last segment, then restore it. The via and first
        # segment stay in place. Only the editor copy changes.
        for editor_text, saved_rules in ((original, baseline + route), (broken, baseline + route),
                                         (original, baseline + route), (original, baseline)):
            rules.write_bytes(saved_rules)
            before = [p.read_bytes() for p in (board, project, rules)]
            for _ in range(2):
                plugin.Run()
                self.assertEqual(messages, [])
                entry = action.SERVE_POOL._entries[key]
                if client is None:
                    client = entry.client
                self.assertIs(entry.client, client)
                copy = Path(entry.work_dir) / board.name
                self.assertEqual(copy.read_text(encoding="utf-8"), editor_text)
                report = dialogs[-1].report
                fresh = action.run_check(binary, str(copy), None)
                self.assertEqual(stable(report), stable(fresh))
                if HAS_JSONSCHEMA:
                    self.assertEqual(check_schema.validate_instance(report, check_schema.REPORT_SCHEMA), [])
                self.assertEqual("via_diameter" in report["counts"], editor_text == original)
                for kind in ("length_out_of_range", "too_many_vias"):
                    self.assertEqual(kind in report["counts"], editor_text == original and saved_rules != baseline)
                self.assertEqual([p.read_bytes() for p in (board, project, rules)], before)
        action.SERVE_POOL.close_all()
        checks = [line for line in client.stderr_text().splitlines() if line.startswith(("local check,", "full check,"))]
        self.assertTrue(checks[0].startswith("full check,"))
        self.assertEqual(checks[1:], [
            f"{scope} check, {parsed} elements parsed"
            for scope, parsed in (("local", 0), ("local", 1), ("local", 0), ("local", 1),
                                  ("local", 0), ("full", 0), ("local", 0))
        ])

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
        for dialog in dialogs:
            self.assertEqual(len(dialog.listbox.choices), 3)
            self.assertIn("3 violations (clearance: 1, track_dangling: 2)", dialog.header.label)
            self.assertIn("Not checked yet: 1 zones (not filled)", dialog.header.label)
            self.assertTrue(dialog.header.label.startswith("The check is incomplete."))
            self.assertIn("temporary copy", dialog.header.label)
        self.assertTrue(dialogs[0].destroyed)
        dialogs[1].listbox.select_and_fire(0)
        self.assertTrue(t1.selected or t2.selected)
        action.SERVE_POOL.close_all()
        self.assertEqual(len(action.SERVE_POOL._entries), 0)

    def test_exclusions_in_serve_client_summary_and_findings_dialog(self):
        sc = importlib.import_module("hyperdrc.serve_client")
        findings = importlib.import_module("hyperdrc.findings")

        excluded_project = {"type": "clearance", "severity": "error", "excluded": True, "comment": "waived",
                            "description": "clearance: waived", "items": [{"uuid": "u1", "line": 10}]}
        excluded_rule = {"type": "clearance", "severity": "exclusion",
                         "description": "clearance: rule exclusion", "items": [{"uuid": "u2", "line": 11}]}
        active_err = {"type": "clearance", "severity": "error",
                      "description": "clearance: active", "items": [{"uuid": "u3", "line": 12}]}
        unconfirmed = {"type": "items_not_allowed", "severity": "error",
                       "exclusion_unconfirmed": True, "exclusion_rule_index": 0,
                       "description": "items_not_allowed: unconfirmed", "items": [{"uuid": "u4", "line": 13}]}

        # ServeClient._report accepts exit 3 with excluded-only findings (both Batch 3 and Batch 6 forms).
        for excl in (excluded_project, excluded_rule):
            rep_inc = {"complete": False, "counts": {}, "violations": [excl],
                       "exclusions": {"in_project": 1, "excluded": 1, "unconfirmed": 0}}
            got = sc.ServeClient._report({"ok": True, "op": "check", "exit_code": 3, "report": rep_inc}, "check")
            self.assertIs(got, rep_inc)
            # Older report omitting complete gets complete=False added.
            rep_old = {"counts": {}, "violations": [excl]}
            got_old = sc.ServeClient._report({"ok": True, "op": "check", "exit_code": 3, "report": rep_old}, "check")
            self.assertIs(got_old["complete"], False)

        # ServeClient._report still rejects exit 3 when an active or unconfirmed-exclusion finding exists.
        for active in (active_err, unconfirmed):
            with self.assertRaises(sc.ProtocolError):
                sc.ServeClient._report(
                    {"ok": True, "op": "check", "exit_code": 3,
                     "report": {"complete": False, "violations": [excluded_project, active]}},
                    "check",
                )

        # Helper edge cases and fail-closed ServeClient._report contradiction checks.
        self.assertFalse(findings.is_excluded_violation("not-a-dict"))
        self.assertEqual(findings.active_violations({"violations": None}), [])
        for bad_reply in (
            {"ok": True, "op": "check", "exit_code": 3, "report": {"complete": False, "violations": "bad"}},
            {"ok": True, "op": "check", "exit_code": 0, "report": {"complete": False, "violations": ["not-a-dict"]}},
            {"ok": True, "op": "check", "exit_code": 0, "report": {"complete": "false", "counts": {}, "violations": []}},
            {"ok": True, "op": "check", "exit_code": 0, "report": {"complete": True, "counts": None, "violations": []}},
            {"ok": True, "op": "check", "exit_code": 0, "report": {"complete": True, "counts": {}}},
            {"ok": True, "op": "check", "exit_code": 0, "report": {
                "complete": True, "counts": {"clearance": 1},
                "included_severities": ["error", "exclusion"],
                "violations": [{"type": "via_dangling", "excluded": True}],
            }},
            {"ok": True, "op": "check", "exit_code": 0, "report": {"complete": True, "counts": {}, "included_severities": "bad", "violations": []}},
            {"ok": True, "op": "check", "exit_code": 0, "report": {"complete": True, "counts": {}, "removed": "bad", "violations": []}},
            {"ok": True, "op": "check", "exit_code": 0, "report": {"complete": True, "counts": {"clearance": 1}, "removed": {"clearance": 1}, "violations": []}},
            {"ok": True, "op": "check", "exit_code": 2, "report": {"complete": True, "counts": {"clearance": 1}, "violations": [{"severity": "error"}]}},
            {"ok": True, "op": "check", "exit_code": 2, "report": {"complete": True, "counts": {"clearance": 5}, "removed": {"clearance": 1}, "violations": [active_err]}},
            {"ok": True, "op": "check", "exit_code": 2, "report": {"complete": True, "counts": {"clearance": 1}, "violations": None}},
            {"ok": True, "op": "check", "exit_code": 2, "report": {"complete": True, "counts": {"clearance": 1}, "violations": []}},
            {"ok": True, "op": "check", "exit_code": 2, "report": {"complete": True, "counts": {}, "violations": []}},
            {"ok": True, "op": "check", "exit_code": 2, "report": {"complete": True}},
            {"ok": True, "op": "check", "exit_code": 2, "report": {"complete": True, "counts": {"clearance": 1}, "violations": [excluded_rule]}},
            {"ok": True, "op": "check", "exit_code": 0, "report": {"complete": True, "counts": {"clearance": 1}, "included_severities": ["exclusion"], "violations": [excluded_rule]}},
            {"ok": True, "op": "check", "exit_code": 0, "report": {"complete": True, "counts": "bad", "violations": []}},
            {"ok": True, "op": "check", "exit_code": 0, "report": {"complete": True, "counts": {"clearance": -1}, "violations": []}},
            {"ok": True, "op": "check", "exit_code": 0, "report": {"complete": True, "counts": {"clearance": True}, "violations": []}},
            {"ok": True, "op": "check", "exit_code": 0, "report": {"complete": True, "counts": {"clearance": 1}, "violations": []}},
            {"ok": True, "op": "check", "exit_code": 0, "report": {"complete": True, "counts": {"clearance": 1}, "violations": [active_err]}},
            {"ok": True, "op": "check", "exit_code": 0, "report": {"complete": False, "counts": {}, "violations": []}},
            {"ok": True, "op": "check", "exit_code": 9, "report": {"complete": True, "counts": {}, "violations": []}},
        ):
            with self.assertRaises(sc.ProtocolError, msg=repr(bad_reply)):
                sc.ServeClient._report(bad_reply, "check")
        # Valid Batch 3 report with included_severities including "exclusion" and counts={clearance:1}
        # on exit 2 (or 5 with --exit-code-violations), and a valid capped report with removed.
        b3_excl_counted = {
            "complete": True, "counts": {"clearance": 1},
            "included_severities": ["error", "warning", "exclusion"],
            "violations": [excluded_project],
        }
        for valid_code in (2, 5):
            self.assertIs(
                sc.ServeClient._report({"ok": True, "op": "check", "exit_code": valid_code, "report": b3_excl_counted}, "check"),
                b3_excl_counted,
            )
        capped_rep = {
            "complete": True, "counts": {"clearance": 3},
            "removed": {"clearance": 2},
            "violations": [active_err],
        }
        self.assertIs(
            sc.ServeClient._report({"ok": True, "op": "check", "exit_code": 2, "report": capped_rep}, "check"),
            capped_rep,
        )

        # Summary and FindingsDialog: excluded-only clean, excluded-only incomplete, mixed, and unconfirmed.
        clean_excl = {
            "seconds": 0.01, "complete": True, "counts": {},
            "exclusions": {"in_project": 1, "excluded": 1, "unconfirmed": 0},
            "violations": [excluded_project], "notes": [],
        }
        text_clean = findings.summary(clean_excl)
        self.assertIn("0 violations, 1 excluded in 0.010 s.", text_clean)
        self.assertNotIn("waived", text_clean)
        self.assertNotIn("Board line numbers", text_clean)

        inc_excl = dict(clean_excl, complete=False, violations=[excluded_rule])
        text_inc = findings.summary(inc_excl)
        self.assertTrue(text_inc.startswith("The check is incomplete.\n0 violations, 1 excluded in 0.010 s."))

        mixed = {
            "seconds": 0.02, "complete": True, "counts": {"clearance": 1},
            "exclusions": {"in_project": 1, "excluded": 1, "unconfirmed": 0},
            "violations": [excluded_project, active_err], "notes": [],
        }
        text_mixed = findings.summary(mixed)
        self.assertIn("1 violation (clearance: 1), 1 excluded in 0.020 s.", text_mixed)
        self.assertIn("clearance: active", text_mixed)
        self.assertNotIn("clearance: waived", text_mixed)

        unconf_rep = {
            "seconds": 0.03, "complete": True, "counts": {"items_not_allowed": 1},
            "exclusions": {"in_project": 1, "excluded": 0, "unconfirmed": 1},
            "violations": [unconfirmed],
            "notes": ["1 finding(s) named by a DRC exclusion are still counted. HyperDRC cannot confirm which rule or marker KiCad uses."],
        }
        text_unconf = findings.summary(unconf_rep)
        self.assertIn("1 violation (items_not_allowed: 1) in 0.030 s.", text_unconf)
        self.assertIn("DRC exclusion are still counted", text_unconf)

        # Capped reports (--max-per-type) show total counted violations and an omission note,
        # never "0 violations" when findings were removed.
        capped_zero = {
            "seconds": 0.004, "complete": True, "max_per_type": 0,
            "counts": {"clearance": 11, "track_width": 3},
            "removed": {"clearance": 11, "track_width": 3},
            "exclusions": {"in_project": 0, "excluded": 0, "unconfirmed": 0},
            "violations": [],
        }
        self.assertEqual(findings.violation_count(capped_zero), 14)
        self.assertEqual(findings.removed_violation_count(capped_zero), 14)
        cap_text = findings.summary(capped_zero)
        self.assertTrue(cap_text.startswith("14 violations (clearance: 11, track_width: 3) in 0.004 s."))
        self.assertIn("14 findings omitted by --max-per-type 0.", cap_text)

        capped_excl_only = {
            "seconds": 0.004, "complete": True, "max_per_type": 0,
            "counts": {}, "removed": {"clearance": 1},
            "exclusions": {"in_project": 1, "excluded": 1, "unconfirmed": 0},
            "violations": [],
        }
        self.assertEqual(findings.violation_count(capped_excl_only), 0)
        excl_cap_text = findings.summary(capped_excl_only)
        self.assertTrue(excl_cap_text.startswith("0 violations, 1 excluded in 0.004 s."))
        self.assertIn("1 finding omitted by --max-per-type 0.", excl_cap_text)

        capped_no_limit = {
            "seconds": 0.002, "complete": True,
            "removed": {"clearance": 2},
            "violations": [active_err],
        }
        self.assertEqual(findings.violation_count(capped_no_limit), 3)
        self.assertIn("2 findings omitted by --max-per-type.", findings.summary(capped_no_limit))

        # --severity-exclusions uncapped (removed == 0) still counts excluded findings.
        sev_excl_uncapped = {
            "seconds": 0.001, "complete": True, "max_per_type": 1, "removed": {},
            "counts": {"clearance": 1}, "included_severities": ["exclusion"],
            "exclusions": {"in_project": 0, "excluded": 1, "unconfirmed": 0},
            "violations": [excluded_rule],
        }
        self.assertEqual(findings.violation_count(sev_excl_uncapped), 1)
        self.assertEqual(findings.counted_violations(sev_excl_uncapped), [excluded_rule])
        self.assertTrue(findings.summary(sev_excl_uncapped).startswith("1 violation (clearance: 1), 1 excluded in 0.001 s."))

        # --baseline reports show new vs known counts accurately (both 0 new and partial new).
        base_clean = {
            "seconds": 0.001, "complete": True,
            "counts": {"clearance": 2},
            "baseline": {"file": "b.json", "new": 0, "known": 2},
            "violations": [dict(active_err, known=True), dict(active_err, known=True)],
        }
        self.assertEqual(findings.violation_count(base_clean), 0)
        self.assertTrue(findings.summary(base_clean).startswith("0 new violations, 2 known in 0.001 s."))

        base_partial = {
            "seconds": 0.001, "complete": True, "max_per_type": 0,
            "counts": {"clearance": 5}, "removed": {"clearance": 5},
            "baseline": {"file": "b.json", "new": 3, "known": 2},
            "violations": [],
        }
        self.assertEqual(findings.violation_count(base_partial), 3)
        self.assertTrue(findings.summary(base_partial).startswith("3 new violations, 2 known in 0.001 s."))

        base_all_new = {
            "seconds": 0.001, "complete": True,
            "counts": {"clearance": 1},
            "baseline": {"file": "b.json", "new": 1, "known": 0},
            "violations": [dict(active_err, known=False)],
        }
        self.assertTrue(findings.summary(base_all_new).startswith("1 new violation (clearance: 1) in 0.001 s."))
        self.assertEqual(findings.counted_violations({"violations": None}), [])

        messages, dialogs = [], []
        action = load_action(with_kicad=True, messages=messages, dialogs=dialogs, board_file=self.board)
        dlg = action.make_swig_findings_dialog(None, action.pcbnew.GetBoard(), clean_excl)
        self.assertEqual(dlg.violations, [])
        self.assertEqual(dlg.listbox.choices, [])
        self.assertIn("0 violations, 1 excluded", dlg.header.label)
        dlg.update_report(mixed)
        self.assertEqual(dlg.violations, [active_err])
        self.assertEqual(dlg.listbox.choices, ["[error] clearance: active"])
        dlg.update_report(unconf_rep)
        self.assertEqual(dlg.violations, [unconfirmed])
        self.assertEqual(dlg.listbox.choices, ["[error] items_not_allowed: unconfirmed"])
        dlg.Destroy()


class HostBinaryLookupTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.mkdtemp()
        from hyperdrc import findings
        self.findings = findings

    def tearDown(self):
        shutil.rmtree(self.tmp)

    def _write(self, rel, data):
        p = os.path.join(self.tmp, *rel.split("/"))
        os.makedirs(os.path.dirname(p), exist_ok=True)
        with open(p, "wb") as f:
            f.write(data)
        os.chmod(p, 0o755)
        return os.path.abspath(p)

    def test_universal_binary_lookup(self):
        f = self.findings
        for wide in (False, True):
            for endian in ("<", ">"):
                image = universal(endian=endian, wide=wide)
                path = self._write("bin/hyperdrc", image)
                for machine in ("arm64", "x86_64"):
                    self.assertEqual(f.find_checker({}, here=self.tmp, which=lambda _: None,
                                                    sys_platform="darwin", machine=machine), path)
                self.assertFalse(f.binary_matches_host(path, "linux", "x86_64"))
                self.assertFalse(f.binary_matches_host(path, "darwin", "ppc"))
                for prefix in (image[:7], image[:27], image[:-1]):
                    self.assertFalse(f.binary_matches_host(self._write("short", prefix), "darwin", "x86_64"))
        intel = self._write("intel", universal((X64,)))
        self.assertTrue(f.binary_matches_host(intel, "darwin", "x86_64"))
        self.assertFalse(f.binary_matches_host(intel, "darwin", "arm64"))
        self.assertEqual(f.find_checker({}, here=os.path.join(self.tmp, "empty"), which=lambda _: intel,
                                        sys_platform="darwin", machine="x86_64"), intel)
        for label, image in invalid_images():
            self.assertFalse(f.binary_matches_host(self._write("bad", image), "darwin", "arm64"), label)

    def test_macho_stream_short_reads(self):
        platforms = self.findings.macho_platforms
        image = universal()
        for limit in (8, 4096, 4128, 4168, 4208, 8192):
            def read(offset, length):
                return image[offset:min(limit, offset + length)]

            self.assertFalse(platforms(image[:8], read, len(image)), limit)
        self.assertFalse(platforms(image[:8], file_size=len(image)))
        self.assertFalse(platforms(image[:8], mock.Mock(side_effect=OSError), len(image)))
        self.assertEqual(platforms(universal((0x01000012, ARM))), {"macos-arm64"})

    def test_host_platform_dir_and_pcm_lookup(self):
        import struct
        f = self.findings
        self.assertEqual(f.host_platform_dir("win32", "AMD64"), "windows-x86_64")
        self.assertEqual(f.host_platform_dir("linux", "x86_64"), "linux-x86_64")
        self.assertEqual(f.host_platform_dir("darwin", "arm64"), "macos-arm64")
        self.assertEqual(f.host_platform_dir("darwin", "x86_64"), "macos-x86_64")
        self.assertIsNone(f.host_platform_dir("linux", "aarch64"))
        self.assertIsNone(f.host_platform_dir("freebsd14", "amd64"))

        pe_off = 0x80
        pe = bytearray(pe_off + 32)
        pe[0:2] = b"MZ"
        struct.pack_into("<I", pe, 0x3C, pe_off)
        pe[pe_off:pe_off + 4] = b"PE\0\0"
        struct.pack_into("<H", pe, pe_off + 4, 0x8664)
        struct.pack_into("<H", pe, pe_off + 22, 0x0022)
        struct.pack_into("<H", pe, pe_off + 24, 0x020B)
        # Invalid native headers must not fall through as wrappers on other hosts.
        for invalid in (pe[:pe_off], pe[:pe_off + 4] + bytes(32)):
            path = self._write("invalid.exe", invalid)
            self.assertFalse(f.binary_matches_host(path, "win32", "AMD64"))
            self.assertFalse(f.binary_matches_host(path, "darwin", "arm64"))

        def make_elf(e_type=3, has_interp=True, has_soname=False, has_pie_flag=False,
                     dyn_offset=None, has_exec_load=True, load_filesz=64,
                     interp=b"/lib64/ld-linux-x86-64.so.2\0"):
            phdrs = []
            dyn_entries = []
            if has_soname:
                dyn_entries.append((14, 1))
            if has_pie_flag:
                dyn_entries.append((0x6FFFFFFB, 0x08000000))
            if dyn_entries:
                dyn_entries.append((0, 0))
            dyn_bytes = b"".join(struct.pack("<QQ", t, v) for t, v in dyn_entries)
            n_ph = (1 if has_exec_load else 0) + (1 if has_interp else 0) + (1 if dyn_bytes else 0)
            cursor = 64 + n_ph * 56
            if has_exec_load:
                phdrs.append(struct.pack("<IIQQQQQQ", 1, 5, 0, 0, 0, load_filesz, load_filesz, 4096))
            if has_interp:
                phdrs.append(struct.pack("<IIQQQQQQ", 3, 4, cursor, cursor, cursor, len(interp), len(interp), 1))
                cursor += len(interp)
            d_off = cursor if dyn_offset is None else dyn_offset
            if dyn_bytes:
                phdrs.append(struct.pack("<IIQQQQQQ", 2, 6, d_off, d_off, d_off, len(dyn_bytes), len(dyn_bytes), 8))
            ehdr = bytearray(64)
            ehdr[0:4] = b"\x7fELF"
            ehdr[4], ehdr[5], ehdr[6] = 2, 1, 1
            struct.pack_into("<HH", ehdr, 16, e_type, 62)
            struct.pack_into("<Q", ehdr, 32, 64 if n_ph else 0)
            struct.pack_into("<HH", ehdr, 54, 56, n_ph)
            buf = bytearray(ehdr)
            for ph in phdrs:
                buf.extend(ph)
            if has_interp:
                buf.extend(interp)
            if dyn_bytes:
                if len(buf) < d_off:
                    buf.extend(b"\0" * (d_off - len(buf)))
                buf.extend(dyn_bytes)
            return bytes(buf)

        elf = make_elf(e_type=3, has_interp=True)
        arm = fake_macho(ARM)
        x64 = fake_macho(X64)
        p_win = self._write("bin/windows-x86_64/hyperdrc.exe", bytes(pe))
        p_lin = self._write("bin/linux-x86_64/hyperdrc", elf)
        p_arm = self._write("bin/macos-arm64/hyperdrc", arm)
        p_x64 = self._write("bin/macos-x86_64/hyperdrc", x64)

        self.assertEqual(f.find_checker({}, here=self.tmp, which=lambda _: None, sys_platform="win32", machine="AMD64"), p_win)
        self.assertEqual(f.find_checker({}, here=self.tmp, which=lambda _: None, sys_platform="linux", machine="x86_64"), p_lin)
        self.assertEqual(f.find_checker({}, here=self.tmp, which=lambda _: None, sys_platform="darwin", machine="arm64"), p_arm)
        self.assertEqual(f.find_checker({}, here=self.tmp, which=lambda _: None, sys_platform="darwin", machine="x86_64"), p_x64)
        # ET_EXEC, static PIE (DF_1_PIE past 4 KiB), extended section numbering, and 1170 phdrs accepted;
        # 1171 phdrs, e_phentsize != 56, and PN_XNUM (0xFFFF) rejected per Linux fs/binfmt_elf.c.
        p_exec = self._write("elf_exec", make_elf(e_type=2, has_interp=False))
        p_spie = self._write("elf_spie", make_elf(e_type=3, has_interp=False, has_pie_flag=True, dyn_offset=8192))
        self.assertTrue(f.binary_matches_host(p_exec, sys_platform="linux", machine="x86_64"))
        self.assertTrue(f.binary_matches_host(p_spie, sys_platform="linux", machine="x86_64"))
        ext_buf = bytearray(elf)
        struct.pack_into("<Q", ext_buf, 40, len(ext_buf))
        struct.pack_into("<HH", ext_buf, 58, 64, 0)
        sh0 = bytearray(64)
        struct.pack_into("<Q", sh0, 32, 3)
        ext_buf.extend(sh0 + b"\0" * 128)
        self.assertTrue(f.binary_matches_host(self._write("elf_ext_ok", bytes(ext_buf)), sys_platform="linux", machine="x86_64"))
        self.assertFalse(f.binary_matches_host(self._write("elf_ext_short", bytes(ext_buf[:-1])), sys_platform="linux", machine="x86_64"))

        def make_ph_exec(count, phentsize=56):
            ehdr = bytearray(64)
            ehdr[0:4] = b"\x7fELF"
            ehdr[4], ehdr[5], ehdr[6] = 2, 1, 1
            struct.pack_into("<HH", ehdr, 16, 2, 62)
            struct.pack_into("<Q", ehdr, 32, 64)
            struct.pack_into("<HH", ehdr, 54, phentsize, count)
            ph0 = struct.pack("<IIQQQQQQ", 1, 5, 0, 0, 0, 64, 64, 4096) + b"\0" * max(0, phentsize - 56)
            return bytes(ehdr) + ph0 + b"\0" * (phentsize * (count - 1))

        self.assertTrue(f.binary_matches_host(self._write("elf_ph1170", make_ph_exec(1170)), sys_platform="linux", machine="x86_64"))
        self.assertFalse(f.binary_matches_host(self._write("elf_ph1171", make_ph_exec(1171)), sys_platform="linux", machine="x86_64"))
        self.assertFalse(f.binary_matches_host(self._write("elf_ph64", make_ph_exec(2, phentsize=64)), sys_platform="linux", machine="x86_64"))
        pn_buf = bytearray(elf)
        struct.pack_into("<Q", pn_buf, 40, len(pn_buf))
        struct.pack_into("<H", pn_buf, 56, 0xFFFF)
        struct.pack_into("<HH", pn_buf, 58, 64, 1)
        sh0_pn = bytearray(64)
        struct.pack_into("<I", sh0_pn, 44, 2)
        pn_buf.extend(sh0_pn)
        self.assertFalse(f.binary_matches_host(self._write("elf_pn_xnum", bytes(pn_buf)), sys_platform="linux", machine="x86_64"))
        # ELF shared libraries (libz.so.1, stripped .so, libc.so.6), truncated/unterminated
        # PT_DYNAMIC, non-NUL/truncated PT_INTERP, missing exec PT_LOAD, and truncated ET_EXEC are rejected!
        libc_full = make_elf(e_type=3, has_interp=True, has_soname=True, dyn_offset=8192)
        no_dt_null = make_elf(e_type=3, has_interp=True, has_pie_flag=True)[:-16] + struct.pack("<QQ", 5, 0)
        for name, data in (
            ("libz.so.1", make_elf(e_type=3, has_interp=False, has_soname=True, dyn_offset=8192)),
            ("stripped.so", make_elf(e_type=3, has_interp=False, has_soname=False, has_pie_flag=False)),
            ("libc.so.6", libc_full),
            ("libc_short", libc_full[:4096]),
            ("no_dt_null", no_dt_null),
            ("no_interp_nul", elf[:-1] + b"X"),
            ("short_interp", elf[:-1]),
            ("no_exec_load", make_elf(e_type=2, has_interp=False, has_exec_load=False)),
            ("short_exec", make_elf(e_type=2, has_interp=False, load_filesz=8192)),
        ):
            so_path = self._write(name, data)
            self.assertFalse(f.binary_matches_host(so_path, sys_platform="linux", machine="x86_64"), name)
            self.assertIsNone(f.find_checker({"HYPERDRC": so_path}, here=os.path.join(self.tmp, "empty"),
                                             which=lambda _: None, sys_platform="linux", machine="x86_64"), name)
        # Unsupported host must not pick any bundled platform binary.
        self.assertIsNone(f.find_checker({}, here=self.tmp, which=lambda _: None, sys_platform="linux", machine="aarch64"))
        self.assertIsNone(f.find_checker({}, here=self.tmp, which=lambda _: None, sys_platform="freebsd14", machine="amd64"))

        # Wrong-arch binary in bin/ or HYPERDRC or PATH is rejected!
        wrong = self._write("wrong/bin/hyperdrc", x64)
        self.assertFalse(f.binary_matches_host(wrong, sys_platform="darwin", machine="arm64"))
        self.assertIsNone(f.find_checker({}, here=os.path.join(self.tmp, "wrong"), which=lambda _: None,
                                         sys_platform="darwin", machine="arm64"))
        self.assertIsNone(f.find_checker({"HYPERDRC": wrong}, here=os.path.join(self.tmp, "empty"), which=lambda _: None,
                                         sys_platform="darwin", machine="arm64"))
        self.assertIsNone(f.find_checker({}, here=os.path.join(self.tmp, "empty"), which=lambda _: wrong,
                                         sys_platform="darwin", machine="arm64"))
        # Non-executable native formats (corrupt PE, 32-bit ELF, Mach-O object/fat) are rejected.
        bad_pe = self._write("bad_pe.exe", b"MZ\0\0")
        bad_elf = self._write("bad_elf", b"\x7fELF\x01\x01\x01" + b"\0" * 20)
        bad_macho = self._write("bad_macho", b"\xca\xfe\xba\xbe" + b"\0" * 20)
        self.assertFalse(f.binary_matches_host(bad_pe, sys_platform="win32", machine="AMD64"))
        self.assertFalse(f.binary_matches_host(bad_elf, sys_platform="linux", machine="x86_64"))
        self.assertFalse(f.binary_matches_host(bad_macho, sys_platform="darwin", machine="arm64"))
        # Empty or missing files fail binary_matches_host safely.
        empty_bin = self._write("empty_bin", b"")
        self.assertFalse(f.binary_matches_host(empty_bin, sys_platform="darwin", machine="arm64"))
        self.assertFalse(f.binary_matches_host(os.path.join(self.tmp, "nope"), sys_platform="darwin", machine="arm64"))


if __name__ == "__main__":
    unittest.main()
