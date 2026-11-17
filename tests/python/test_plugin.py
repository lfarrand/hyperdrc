#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 Lee Farrand
"""Tests for the KiCad action plugin's helpers (no KiCad needed). With HD_BIN set to the
hyperdrc binary, run_check is also exercised for real; with fake pcbnew and wx modules the
plugin's Run() is exercised end to end."""
import importlib
import json
import os
import shutil
import sys
import tempfile
import types
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
PLUGIN = os.path.join(ROOT, "kicad_plugin")
sys.path.insert(0, PLUGIN)

BOARD = """(kicad_pcb (version 20241229) (layers (0 "F.Cu" signal) (2 "B.Cu" signal))
 (net 0 "") (net 1 "GND") (net 2 "+5V")
 (segment (start 0 0) (end 10 0) (width 0.25) (layer "F.Cu") (net 1) (uuid "t1"))
 (segment (start 0 0.4) (end 10 0.4) (width 0.25) (layer "F.Cu") (net 2) (uuid "t2"))
 (footprint "R" (layer "F.Cu") (at 50 50) (pad "1" smd rect (at 0 0) (size 1 1) (layers "F.Cu")))
 (zone (net 1) (layer "B.Cu") (uuid "z1") (polygon (pts (xy 0 0) (xy 5 0) (xy 5 5)))))
"""


def load_action(with_kicad=False, messages=None, board_file="", save=None):
    """Import (or re-import) the plugin, optionally with fake pcbnew/wx modules."""
    for m in ("hyperdrc", "hyperdrc.action", "pcbnew", "wx"):
        sys.modules.pop(m, None)
    if not with_kicad:
        # Outside KiCad, even on a machine with KiCad's own modules installed: None makes the
        # plugin's imports fail as they would there.
        sys.modules["pcbnew"] = None
        sys.modules["wx"] = None
    if with_kicad:
        pcbnew = types.ModuleType("pcbnew")

        class ActionPlugin:
            def register(self):
                self.defaults()
                self.registered = True

        class Board:
            def GetFileName(self):
                return board_file

        pcbnew.ActionPlugin = ActionPlugin
        pcbnew.GetBoard = lambda: Board()
        pcbnew.SaveBoard = save or (lambda path, board: shutil.copy(board_file, path))
        wx = types.ModuleType("wx")
        wx.OK, wx.ICON_ERROR, wx.ICON_INFORMATION = 1, 2, 4
        wx.MessageBox = lambda text, title, style: messages.append((text, style))
        sys.modules["pcbnew"] = pcbnew
        sys.modules["wx"] = wx
    return importlib.import_module("hyperdrc.action")


class Proc:
    def __init__(self, rc, err=""):
        self.returncode, self.stderr, self.stdout = rc, err, ""


class HelperTests(unittest.TestCase):
    def setUp(self):
        self.action = load_action()
        self.tmp = tempfile.mkdtemp()

    def tearDown(self):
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
        self.assertEqual(self.action.find_checker({}, here=self.tmp, which=lambda n: None), exe)
        self.assertEqual(self.action.find_checker({"HYPERDRC": exe}, here="/nowhere", which=lambda n: None), exe)
        self.assertEqual(self.action.find_checker({}, here="/nowhere", which=lambda n: "/usr/bin/" + n), "/usr/bin/hyperdrc")
        self.assertIsNone(self.action.find_checker({}, here="/nowhere", which=lambda n: None))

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
        self.assertIn("Not checked yet: 3 footprints (pads), 1 zones (rule areas, or not filled).", s)
        self.assertIn("custom rules", s)
        self.assertNotIn("irrelevant", s)
        s = self.action.summary({"violations": [], "seconds": 0, "stats": {"pads_not_checked": 7, "zones_not_checked": 0}})
        self.assertIn("Not checked yet: 7 pads. Run", s)
        s = self.action.summary({"violations": [], "seconds": 0, "stats": {"zones": 4, "zones_not_checked": 2}})
        self.assertIn("Not checked yet: 2 zones (rule areas, or not filled). Run", s)
        self.assertNotIn("Not checked", self.action.summary({"violations": [], "stats": {"zones": 3, "zones_not_checked": 0}}))
        self.assertNotIn("Not checked", self.action.summary({"violations": [], "stats": {"pads_not_checked": 0}}))
        self.assertEqual(self.action.summary({"violations": [{"description": "x"}], "seconds": 1}), "1 violation in 1.000 s.\n  x")

    def test_run_check_failures(self):
        with self.assertRaises(RuntimeError) as e:
            self.action.run_check("hd", "b", None, run=lambda *a, **k: Proc(1, "boom"))
        self.assertIn("boom", str(e.exception))
        with self.assertRaises(RuntimeError):  # exit 0 but no report
            self.action.run_check("hd", "b", None, run=lambda *a, **k: Proc(0))

    @unittest.skipUnless(os.environ.get("HD_BIN"), "HD_BIN not set")
    def test_run_check_with_real_hyperdrc(self):
        board = os.path.join(self.tmp, "b.kicad_pcb")
        with open(board, "w") as f:
            f.write(BOARD)
        report = self.action.run_check(os.environ["HD_BIN"], board, None)
        self.assertEqual(report["counts"], {"clearance": 1})
        self.assertIn("1 violation (clearance: 1)", self.action.summary(report))


class PluginTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.mkdtemp()
        self.board = os.path.join(self.tmp, "b.kicad_pcb")
        with open(self.board, "w") as f:
            f.write(BOARD)
        self.old = os.environ.get("HYPERDRC")

    def tearDown(self):
        shutil.rmtree(self.tmp)
        if self.old is None:
            os.environ.pop("HYPERDRC", None)
        else:
            os.environ["HYPERDRC"] = self.old
        load_action()  # leave the plain module behind for other tests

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

    @unittest.skipUnless(os.environ.get("HD_BIN"), "HD_BIN not set")
    def test_run_end_to_end(self):
        os.environ["HYPERDRC"] = os.environ["HD_BIN"]
        messages = []
        action, p = self.plugin(messages)
        p.Run()
        text, style = messages[-1]
        self.assertIn("1 violation (clearance: 1)", text)
        self.assertIn("Not checked yet: 1 zones (rule areas, or not filled)", text)
        self.assertEqual(style, 1 | 4)


if __name__ == "__main__":
    unittest.main()
