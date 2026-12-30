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
from unittest import mock

from macho_fixtures import ARM, X64, fake_macho, invalid_images, universal

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
PLUGIN = os.path.join(ROOT, "kicad_plugin")
sys.path.insert(0, PLUGIN)

BOARD = """(kicad_pcb (version 20241229) (layers (0 "F.Cu" signal) (2 "B.Cu" signal))
 (net 0 "") (net 1 "GND") (net 2 "+5V")
 (segment (start 0 0) (end 10 0) (width 0.25) (layer "F.Cu") (net 1) (uuid "t1"))
 (segment (start 0 0.4) (end 10 0.4) (width 0.25) (layer "F.Cu") (net 2) (uuid "t2"))
 (footprint "R" (layer "F.Cu") (at 50 50) (pad "1" smd rect (at 0 0) (size 1 1) (layers "F.Cu")))
 (zone (net 1) (layer "B.Cu") (uuid "z1") (polygon (pts (xy 0 0) (xy 5 0) (xy 5 5))))
 (gr_rect (start -10 -10) (end 60 60) (fill no) (layer "Edge.Cuts")))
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

    def test_incomplete_path_without_violations(self):
        note = "fromTo() selected different items in another search order."
        report = {"violations": [], "complete": False, "notes": [note]}
        text = self.action.summary(report)
        self.assertIn("The check is incomplete.", text)
        self.assertIn(note, text)
        self.assertNotIn("incomplete", self.action.summary({"complete": True}))

    def test_summary(self):
        report = {"seconds": 0.0123, "counts": {"clearance": 2, "track_width": 1},
                  "violations": [{"description": "clearance: one"}, {"type": "clearance"}, {"description": "w"}],
                  "stats": {"footprints_not_checked": 3, "zones_not_checked": 1},
                  "notes": ["custom rules in b.kicad_dru are not applied yet", "irrelevant",
                            "custom rule 'r' (line 2) not fully checked: why"]}
        s = self.action.summary(report, limit=2)
        self.assertIn("3 violations (clearance: 2, track_width: 1) in 0.012 s.", s)
        self.assertIn("  clearance: one", s)
        self.assertIn("  clearance\n", s)
        self.assertIn("... and 1 more", s)
        self.assertIn("Not checked yet: 3 footprints (pads), 1 zones (not filled).", s)
        self.assertIn("custom rules", s)
        self.assertIn("custom rule 'r' (line 2) not fully checked: why", s)
        self.assertNotIn("irrelevant", s)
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

    def test_excluded_findings_are_not_violations(self):
        report = {"seconds": 1, "counts": {"clearance": 1}, "violations": [
            {"description": "hidden", "excluded": True, "comment": "why"}, {"description": "shown", "exclusion_unconfirmed": True}]}
        s = self.action.summary(report)
        self.assertIn("1 violation (clearance: 1), 1 excluded in 1.000 s.\n  shown", s)
        self.assertNotIn("hidden", s)

    def test_unchecked_tracks(self):
        stats = {"track_joints_unchecked": 2, "track_lengths_unchecked": 1, "net_lengths_unchecked": 3}
        self.assertIn("Not checked yet: 2 track joint(s), 1 track length(s), 3 net length(s).",
                      self.action.summary({"stats": stats}))
        self.assertNotIn("Not checked", self.action.summary({"stats": dict.fromkeys(stats, 0)}))

    def test_incomplete_check(self):
        self.assertTrue(self.action.summary({"complete": False}).startswith("The check is incomplete."))
        for report in ({}, {"complete": True, "stats": {"annular_widths_unchecked": 0}}):
            self.assertEqual(self.action.summary(report), "0 violations in 0.000 s.")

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
        # Each track touches nothing, so it is dangling too.
        self.assertEqual(report["counts"], {"clearance": 1, "track_dangling": 2})
        self.assertIn("3 violations (clearance: 1, track_dangling: 2)", self.action.summary(report))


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

    def test_registration_failure_reports_the_error(self):
        action = load_action(with_kicad=True)
        with mock.patch.object(action.HyperDrcAction, "register", side_effect=RuntimeError("editor busy")), \
                mock.patch("sys.stderr") as stderr:
            importlib.reload(sys.modules["hyperdrc"])
        self.assertIn("plugin not loaded: editor busy", str(stderr.write.call_args_list))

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
        action.run_check = mock.Mock()
        p.Run()
        action.run_check.assert_not_called()
        self.assertIn("HyperDRC failed", messages[-1][0])
        self.assertEqual(messages[-1][1], 1 | 2)

    def test_unnamed_board(self):
        messages = []

        def save(path, board):
            return shutil.copyfile(self.board, path)

        action = load_action(with_kicad=True, messages=messages, save=save)
        action.find_checker = lambda: "hd"
        calls = []

        def check(binary, path, project):
            calls.append((os.path.basename(path), project))
            return {}

        action.run_check = check
        action.HyperDrcAction().Run()
        self.assertEqual(calls, [("board.kicad_pcb", None)])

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
                    f.write('(gr_rect (start 50 0) (end 60 10) (fill no) (layer "Edge.Cuts"))')
                    for track in tracks:
                        f.write('(segment (start %g %g) (end %g %g) (width %g) (layer "F.Cu") (net 1))' % track)
                    f.write(")")
                with open(base + ".kicad_pro", "w") as f:     # the tracks' ends are not the subject here
                    f.write('{"board": {"design_settings": {"rule_severities": {"track_dangling": "ignore"}}}}')
                with open(base + ".kicad_dru", "w") as f:
                    f.write("(version 1)\n" + rules)
                messages = []
                _, plugin = self.plugin(messages)
                plugin.Run()
                text, style = messages[-1]
                self.assertEqual(style, 1 | 4, text)
                for part in expected:
                    self.assertIn(part, text)
                with open(base + ".kicad_dru") as f:
                    self.assertEqual(f.read(), "(version 1)\n" + rules)

    @unittest.skipUnless(os.environ.get("HD_BIN"), "HD_BIN not set")
    def test_unchecked_annular_width(self):
        os.environ["HYPERDRC"] = os.environ["HD_BIN"]
        with open(self.board, "w") as board:
            board.write("""(kicad_pcb (version 20241229) (layers (0 "F.Cu" signal) (2 "B.Cu" signal))
 (footprint "L:J" (layer "F.Cu") (at 0 0)
  (pad "1" thru_hole custom (at 0 0) (size 1.6 1.6) (drill 0.8) (layers "*.Cu") (net "GND") (options (anchor circle)))
  (pad "1" thru_hole circle (at 1.2 0) (size 1.6 1.6) (drill 0.8) (layers "*.Cu") (net "GND")))
 (gr_rect (start -10 -10) (end 10 10) (fill no) (layer "Edge.Cuts")))""")
        with open(os.path.splitext(self.board)[0] + ".kicad_dru", "w") as rules:
            rules.write("(version 1) (rule ring (constraint annular_width (max 2mm)))")
        messages = []
        _, plugin = self.plugin(messages)
        plugin.Run()
        text = messages[-1][0]
        self.assertTrue(text.startswith("The check is incomplete."), text)
        self.assertIn("0 violations", text)
        self.assertIn("annular width on 2 pad layer(s)", text)

    @unittest.skipUnless(os.environ.get("HD_BIN"), "HD_BIN not set")
    def test_run_end_to_end(self):
        os.environ["HYPERDRC"] = os.environ["HD_BIN"]
        messages = []
        action, p = self.plugin(messages)
        p.Run()
        text, style = messages[-1]
        self.assertIn("3 violations (clearance: 1, track_dangling: 2)", text)
        self.assertIn("Not checked yet: 1 zones (not filled)", text)
        self.assertEqual(style, 1 | 4)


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

    def test_universal_binary_rejects_duplicate_cpus(self):
        for cpus in ((ARM, ARM), (X64, ARM, X64), (0x01000012, ARM, 0x01000012)):
            with self.subTest(cpus=cpus):
                image = universal(cpus)
                self.assertEqual(self.findings.macho_platforms(image), set())
                self.assertFalse(self.findings.binary_matches_host(self._write("duplicate", image),
                                                                  "darwin", "arm64"))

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
        # A DOS stub can put the PE header beyond the first 4 KiB.
        late = pe[:pe_off] + bytes(8192 - pe_off) + pe[pe_off:pe_off + 26]
        struct.pack_into("<I", late, 0x3C, 8192)
        self.assertTrue(f.binary_matches_host(self._write("late.exe", late), "win32", "AMD64"))
        self.assertFalse(f.binary_matches_host(self._write("short.exe", late[:-1]), "win32", "AMD64"))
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
