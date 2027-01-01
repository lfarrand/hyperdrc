#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 Lee Farrand
"""Tests for tools/bench.py. Set HD_BIN to include the end-to-end cases.
The short-limit test also needs KiCad. Other tests use a fake KiCad runner."""
from collections import Counter
import hashlib
import io
import itertools
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import time
import unittest
from unittest import mock
from contextlib import redirect_stderr, redirect_stdout

from fake_drc import kicad_report

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, os.path.join(ROOT, "tools"))
import bench  # noqa: E402
import creepage_summary  # noqa: E402
import private_summary  # noqa: E402

BOARD = """(kicad_pcb (version 20241229) (generator "pcbnew")
 (layers (0 "F.Cu" signal) (2 "B.Cu" signal) (25 "Edge.Cuts" user))
 (net 0 "") (net 1 "GND") (net 2 "+5V")
 (segment (start 0 0) (end 10 0) (width 0.25) (layer "F.Cu") (net 1) (uuid "t1"))
 (segment (start 0 0.4) (end 10 0.4) (width 0.25) (layer "F.Cu") (net 2) (uuid "t2"))
 (arc (start 0 5) (mid 1 6) (end 2 5) (width 0.2) (layer "F.Cu") (net 1) (uuid "a1"))
 (via (at 20 20) (size 0.6) (drill 0.3) (layers "F.Cu" "B.Cu") (net 1) (uuid "v1"))
 (gr_rect (start -1 -1) (end 30 30) (layer "Edge.Cuts") (uuid "e1"))
 (gr_line (start 0 0) (end 1 0) (layer "F.SilkS") (uuid "silk"))
 (footprint "R" (layer "F.Cu") (uuid "fp") (pad "1" smd rect (uuid "pad")))
 (gr_text "q\\"uote" (layer "F.SilkS") (tstamp "old"))
)
"""


class Proc:
    def __init__(self, rc=0, out="", err=""):
        self.returncode, self.stdout, self.stderr = rc, out, err


class ScanTests(unittest.TestCase):
    def test_glyph_angles(self):
        sys.path.insert(0, os.path.join(ROOT, "tests", "kicad"))
        import make_boards
        board = make_boards.glyph_angles()
        with open(os.path.join(make_boards.HERE, "glyph_angles.kicad_pcb"), encoding="utf-8") as f:
            self.assertEqual(board.pcb(), f.read())
        scope = bench.checked_uuids(board.pcb())
        self.assertEqual(len(scope.text), 9)
        self.assertEqual(len(scope.outline_fonts), 7)  # Two literal boxes have matching angles.

    def test_compare_resolved_outline_fonts(self):
        with tempfile.TemporaryDirectory() as tmp:
            uid = "00000000-0000-4000-8000-000000000001"
            pcb = os.path.join(tmp, "outline.kicad_pcb")
            with open(pcb, "w", encoding="utf-8") as f:
                f.write('(kicad_pcb (gr_text "X" (uuid "%s") (effects (font (face "Arial")))))' % uid)
            krep = os.path.join(tmp, "outline.kicad.json")
            with open(krep, "w", encoding="utf-8") as f:
                json.dump(kicad_report(pcb, violations=[
                    {"type": "text_thickness", "severity": "warning", "items": [{"uuid": uid}]}]), f)

            def fake_run(cmd, **_kw):
                out_path = cmd[cmd.index("--report") + 1]
                unchecked = 0 if "--fontconfig" in cmd else 1
                viols = [{"type": "text_thickness", "severity": "warning", "items": [{"uuid": uid}]}] if unchecked == 0 else []
                with open(out_path, "w", encoding="utf-8") as f:
                    json.dump({"seconds": 0.01, "stats": {"text_thickness_unchecked": unchecked}, "violations": viols}, f)
                return subprocess.CompletedProcess(cmd, 2 if viols else 3, "", "")

            row_fc = bench.bench_board(pcb, "hd", tmp, extra=("--fontconfig",), runner=fake_run, kicad_reports=tmp)
            self.assertEqual(row_fc["compare"]["both"], 1)
            self.assertEqual(row_fc["compare"]["missed"], 0)
            self.assertEqual(row_fc["compare"]["extra"], 0)
            for flags in ((), ("--font-file", "other.ttf")):
                row = bench.bench_board(pcb, "hd", tmp, extra=flags, runner=fake_run, kicad_reports=tmp)
                self.assertEqual(row["compare"]["both"], 0)
                self.assertEqual(row["ledger"]["by_type"], {"text_thickness": {"warning": 1}})

    def test_compare_partially_resolved_outline_fonts(self):
        with tempfile.TemporaryDirectory() as tmp:
            resolved = "00000000-0000-4000-8000-00000000000a"
            missing = "00000000-0000-4000-8000-00000000000b"
            pcb = os.path.join(tmp, "partial.kicad_pcb")
            with open(pcb, "w", encoding="utf-8") as f:
                f.write('(kicad_pcb (gr_text "I" (uuid "%s") (effects (font (face "Known"))))'
                        ' (gr_text "I" (uuid "%s") (effects (font (face "Missing")))))' % (resolved, missing))
            warnings = [{"type": "text_thickness", "severity": "warning", "items": [{"uuid": uid}]}
                        for uid in (resolved, missing)]
            with open(os.path.join(tmp, "partial.kicad.json"), "w", encoding="utf-8") as f:
                json.dump(kicad_report(pcb, violations=warnings), f)

            stats = {"text_thickness_unchecked": 1, "text_thickness_unchecked_uuids": [missing.upper()]}
            ours = {"seconds": 0.01, "stats": stats, "violations": warnings[:1]}

            def fake_run(cmd, **_kw):
                with open(cmd[cmd.index("--report") + 1], "w", encoding="utf-8") as f:
                    json.dump(ours, f)
                return Proc(2 if ours["violations"] else 3)

            def compare():
                row = bench.bench_board(pcb, "hd", tmp, extra=("--font-file", "known.ttf"),
                                        runner=fake_run, kicad_reports=tmp)
                self.assertEqual(row["ledger"]["by_type"], {"text_thickness": {"warning": 1}})
                return tuple(row["compare"][key] for key in ("both", "missed", "extra", "severity_diff"))

            self.assertEqual(compare(), (1, 0, 0, 0))
            # Scope must still catch a missed finding on the resolved item.
            ours["violations"] = []
            self.assertEqual(compare(), (0, 1, 0, 0))
            stats["text_thickness_unchecked_uuids"] = []
            with self.assertRaisesRegex(ValueError, "text_thickness_unchecked_uuids"):
                compare()
            # Earlier reports only had the count. A finding still proves the item was checked.
            del stats["text_thickness_unchecked_uuids"]
            ours["violations"] = warnings[:1]
            self.assertEqual(compare(), (1, 0, 0, 0))

    def test_stroke_font_source(self):
        # Raw entries from KiCad 10.0.9 common/newstroke_font.cpp, lines 156 to 65737.
        with open(os.path.join(ROOT, "src", "newstroke.inc"), "rb") as f:
            self.assertEqual(hashlib.sha256(f.read()).hexdigest(),
                             "aceba88002f8ebef6b27bf6cb80194da79e15f2066989894351e4c2a476ee9b4")

    def test_saved_glyphs_only_establish_thickness(self):
        for layer in ("F.SilkS", "F.Mask", "F.Cu"):
            box = (f'(gr_text_box "I" (layer "{layer}") (uuid b) (effects (font (face "FreeMono")))'
                   ' (render_cache "I" 0 (polygon (pts (xy 0 0) (xy 1 0) (xy 0 1)))))')
            stroke = f'(gr_text "I" (layer "{layer}") (uuid s))'
            scope = bench.checked_uuids(f"(kicad_pcb {box} {stroke})")
            for kind in ("text_height", "text_thickness"):
                self.assertTrue(bench.items_in_scope(scope, kind, ["b"]))
            self.assertTrue(bench.items_in_scope(scope, "items_not_allowed", ["b"]))
            for kind in ("clearance", "silk_overlap", "silk_over_copper", "solder_mask_bridge"):
                self.assertFalse(bench.items_in_scope(scope, kind, ["s", "b"]))
            self.assertTrue(bench.items_in_scope(scope, "silk_overlap", ["s"]))
            self.assertEqual(bench.items_in_scope(scope, "solder_mask_bridge", ["s"]), layer != "F.SilkS")

    def test_cached_box_thickness(self):
        box = ('(gr_text_box "A" (angle 90) (uuid b) (effects (font (face "FreeMono")))'
               ' (render_cache "A" 90.0 (polygon (pts (xy 0 0) (xy 1 0) (xy 0 1)))))')

        def checked(item):
            scope = bench.checked_uuids("(kicad_pcb " + item + ")")
            return bench.items_in_scope(scope, "text_thickness", ["b"])

        self.assertTrue(checked(box))
        self.assertTrue(checked(box.replace("(angle 90)", "").replace("90.0", "0")))
        self.assertFalse(checked(box.replace("90.0", "0")))
        self.assertFalse(checked(box.replace('cache "A"', 'cache "B"')))
        self.assertFalse(checked(box.replace('"A"', '"A B"')))
        self.assertFalse(checked(box.replace('"A"', '"<<<ESC_DOLLAR:"')))
        with self.assertRaisesRegex(ValueError, "text box angle"):
            checked(box.replace("(angle 90)", "(angle)"))
        self.assertFalse(checked(box.replace('"A"', '"${VALUE}"')))
        self.assertFalse(checked(box.replace("gr_text_box", "gr_text")))
        self.assertFalse(checked(box.replace("render_cache", "other")))
        self.assertFalse(checked(box[:-1] + " (angle 90))"))
        scope = bench.checked_uuids("(kicad_pcb " + box + ")")
        v = {"type": "text_thickness", "severity": "warning", "items": [{"uuid": "b"}]}
        report = {"violations": [v]}
        self.assertEqual(bench.compare_reports(report, {}, scope)["missed"], 1)
        self.assertEqual(bench.compare_reports(report, report, scope)["both"], 1)

    def test_tokens_and_parse(self):
        self.assertEqual(list(bench.tokens('(a "b \\" c" d)')), ["(", "a", ("str", 'b " c'), "d", ")"])
        self.assertEqual(bench.parse_sexpr('(a (b "c") d)'), ["a", ["b", "c"], "d"])
        self.assertEqual(bench.parse_sexpr(r'(g "\x32\062" "\xC3\251" "\x" "\\x32\q\8" "\a\b\f\v")'),
                         ["g", "22", "é", "x", "\\x32\\q\\8", "\a\b\f\v"])
        with self.assertRaises(ValueError):
            bench.parse_sexpr("(a))")
        with self.assertRaises(UnicodeDecodeError):
            bench.parse_sexpr(r'(net 1 "\xff")')
        with self.assertRaises(ValueError):
            bench.parse_sexpr("(a) (b)")
        with self.assertRaises(ValueError):
            bench.parse_sexpr("(a")

    def test_legacy_text_uses_kicad_id(self):
        scope = bench.checked_uuids('(kicad_pcb (gr_text "A" (layer F.Cu) (tstamp 4ABCD)))')
        self.assertEqual(scope.text, {"00000000-0000-0000-0000-00000004abcd"})

    def test_mask_witnesses(self):
        scope = bench.checked_uuids('(kicad_pcb (gr_line (layer F.Mask) (uuid g)) (via (uuid v))'
                                    ' (segment (uuid t)) (gr_text "A" (layer B.Mask) (uuid m))'
                                    ' (footprint "P" (fp_rect (layer B.Mask) (uuid f))))')
        self.assertEqual(scope, set("gvtmf"))
        for opening in ("g", "m", "f"):
            self.assertEqual(bench.items_in_scope(scope, "clearance", [opening, "v"]), opening != "m")
            self.assertTrue(bench.items_in_scope(scope, "items_not_allowed", [opening]))
            self.assertTrue(bench.items_in_scope(scope, "solder_mask_bridge", [opening, "v"]))

        def report(*rows):
            return {"violations": [{"type": "solder_mask_bridge", "severity": "error",
                                    "items": [{"uuid": u} for u in row]} for row in rows]}

        ours = report("gvt", "gvf")
        for pairs in (("gv", "gt"), ("gv", "gv"), ("gt", "gf")):
            self.assertEqual(bench.compare_reports(report(*pairs), ours, scope)["both"], 2)
        self.assertEqual(bench.compare_reports(report("gt"), ours, scope)["extra"], 1)
        self.assertEqual(bench.compare_reports(report("gv", "gv", "gv", "gv"), ours, scope)["missed"], 2)
        self.assertEqual(bench.compare_reports(report("gm"), ours, scope)["missed"], 1)
        warning = report("gv", "gt")
        warning["violations"][0]["severity"] = "warning"
        self.assertEqual(bench.compare_reports(warning, ours, scope)["severity_diff"], 1)

        # The first pair must move to gvf so that gt can claim gvt.
        kicad = report("gv", "gt")
        kicad["violations"][0].update(excluded=True, comment="intentional bridge")
        for exclusion, expected in (({}, 1), ({"excluded": True, "comment": "intentional bridge"}, 0),
                                    ({"excluded": True, "comment": "different reason"}, 1)):
            with self.subTest(exclusion=exclusion):
                ours = report("gvt", "gvf")
                ours["violations"][1].update(exclusion)
                result = bench.compare_reports(kicad, ours, scope)
                self.assertEqual((result["both"], result["severity_diff"]), (2, expected))

        # Two distinct bridges can have the same visible pair. Neither report's
        # order determines which bridge carries an exclusion or a warning.
        coated = dict(excluded=True, comment="coated")
        for left, right, expected in ((coated, {}, 0), (coated, dict(excluded=True, comment="other"), 0),
                                      (dict(severity="warning"), {}, 0), (coated, None, 1)):
            kicad, ours = report("gv", "gv"), report("gvt", "gvf")
            for data in (kicad, ours):
                data["violations"][0].update(left)
                data["violations"][1].update(right or {})
            if right is None:
                ours["violations"][0]["comment"] = "different"
            for a, b in itertools.product((1, -1), repeat=2):
                with self.subTest(left=left, right=right, orders=(a, b)):
                    result = bench.compare_reports({"violations": kicad["violations"][::a]},
                                                   {"violations": ours["violations"][::b]}, scope)
                    self.assertEqual((result["both"], result["severity_diff"]), (2, expected))

    def test_board_comments(self):
        text = ('# unmatched ( "\n(kicad_pcb (net 1 "A#1")\n'
                '\t # (segment (uuid hidden))\r\n(via (uuid real)))\n# end')
        self.assertEqual(bench.checked_uuids(text), {"real"})
        self.assertEqual(bench.parse_sexpr(text), ["kicad_pcb", ["net", "1", "A#1"], ["via", ["uuid", "real"]]])
        self.assertEqual(bench.parse_sexpr('(net 1 #A)'), ["net", "1", "#A"])

    def test_checked_uuids(self):
        self.assertEqual(bench.checked_uuids(BOARD), {"t1", "t2", "a1", "v1", "e1", "pad", "fp", "old", "silk"})
        self.assertEqual(bench.checked_uuids('(kicad_pcb x (segment (start 0 0)) (gr_line (layer)))'), set())
        self.assertEqual(bench.checked_uuids('(kicad_pcb (via (tstamp "old")))'), {"old"})
        curves = ('(kicad_pcb (gr_curve (layer "Edge.Cuts") (uuid "g")) (gr_curve (layer "F.Cu") (uuid "cu"))'
                  ' (gr_curve (layer "F.SilkS") (uuid "silk"))'
                  ' (footprint "C" (fp_curve (layer "Edge.Cuts") (uuid "f"))))')
        self.assertEqual(bench.checked_uuids(curves), {"g", "f", "cu", "silk"})
        # empty lists, stray atoms, nested lists inside skipped and kept items, odd strings
        text = '(kicad_pcb () stray (zone (a (b "c)"))) (via blind (at 1 2) (net "x\\"y") (uuid "v2")) (gr_rect (uuid "r")))'
        self.assertEqual(bench.checked_uuids(text), {"v2", "r"})
        # Footprints include pads, copper and outline graphics. stray ")" is ignored
        fp = ('(kicad_pcb (footprint "R" (uuid "f") (property "Reference" "R1" (uuid "p0"))'
              ' (pad "1" smd rect (uuid "p1")) (fp_line (layer "Edge.Cuts") (uuid "e2"))'
              ' (fp_line (layer "F.SilkS") (uuid "s")) (fp_arc (uuid "nolayer")) (pad "2" (tstamp "p2")))) )')
        self.assertEqual(bench.checked_uuids(fp), {"f", "p0", "p1", "e2", "p2", "nolayer", "s"})
        # graphics on all layers (copper, mask and silk), also with a solder mask opening, and text boxes
        cu = ('(kicad_pcb (gr_curve (layer "B.Cu") (uuid "c")) (gr_rect (layers "F.Cu" "F.Mask") (uuid "m"))'
              ' (gr_poly (layers "F.Mask") (uuid "x")) (gr_text_box "t" (layer "F.Cu") (uuid "y"))'
              ' (footprint "R" (fp_poly (layers "*.Cu") (uuid "q")) (fp_curve (layer "In1.Cu") (uuid "i"))'
              ' (fp_text_box "t" (layer "F.Cu") (uuid "z"))))')
        scope = bench.checked_uuids(cu)
        self.assertEqual(scope, {"c", "m", "q", "i", "x", "y", "z"})
        self.assertTrue(bench.items_in_scope(scope, "text_height", ["z"]))
        self.assertTrue(bench.items_in_scope(scope, "clearance", ["c", "z"]))
        self.assertFalse(bench.items_in_scope(scope, "creepage", ["c", "z"]))
        labels = bench.checked_uuids('(kicad_pcb (gr_text "t" (layer F.Cu knockout) (uuid x))'
                                     ' (gr_text "b" (uuid y)) (gr_text_box "k" (knockout yes) (uuid z)))')
        self.assertTrue(bench.items_in_scope(labels, "clearance", ["y"]))
        disabled = bench.checked_uuids('(kicad_pcb (layers (4 In1.Cu signal))'
                                       ' (gr_text I (at 0 0 90) (layer In5.Cu knockout) (uuid k))'
                                       ' (gr_text I (at 0 0 45) (layer In5.Cu knockout) (uuid r))'
                                       ' (gr_text I (at 0 0 unlocked 30) (layer In5.Cu knockout) (uuid u))'
                                       ' (gr_text I (at 0 0) (layer In1.Cu knockout) (uuid e)))')
        self.assertTrue(bench.items_in_scope(disabled, "copper_edge_clearance", ["k"]))
        self.assertFalse(bench.items_in_scope(disabled, "clearance", ["k"]))
        for uid in ("r", "e", "u"):
            self.assertFalse(bench.items_in_scope(disabled, "copper_edge_clearance", [uid]))
        for uid in ("x", "z"):
            self.assertFalse(bench.items_in_scope(labels, "clearance", [uid]))
            self.assertTrue(bench.items_in_scope(labels, "text_height", [uid]))
            self.assertTrue(bench.items_in_scope(labels, "items_not_allowed", [uid]))
        silk = bench.checked_uuids('(kicad_pcb (gr_text "s" (layer F.SilkS) (uuid s)))')
        self.assertTrue(bench.items_in_scope(silk, "items_not_allowed", ["s"]))
        cells = ('(kicad_pcb (table (cells (table_cell "a" (uuid c))))'
                 ' (dimension (uuid old) (gr_text "1" (uuid new))) (dimension (uuid d)))')
        self.assertEqual(bench.checked_uuids(cells), {"c", "new", "d"})
        scope = bench.checked_uuids('(kicad_pcb (gr_text "X" (uuid x) (effects (font (face "Arial")))))')
        self.assertTrue(bench.items_in_scope(scope, "text_height", ["x"]))
        self.assertTrue(bench.items_in_scope(scope, "nonmirrored_text_on_back_layer", ["x"]))
        self.assertFalse(bench.items_in_scope(scope, "text_thickness", ["x"]))
        report = {"violations": [{"type": "text_thickness", "severity": "warning", "items": [{"uuid": "x"}]}]}
        self.assertFalse(bench.kicad_findings(report, scope))
        self.assertEqual(bench.ledger(report, scope)["by_type"], {"text_thickness": {"warning": 1}})
        self.assertEqual(bench.compare_reports(report, {}, scope)["missed"], 0)
        single = {"violations": [{"type": "text_height", "severity": "warning", "items": [{"uuid": "x"}]}]}
        both = {"violations": single["violations"] * 2}
        self.assertEqual(bench.compare_reports(both, single, scope)["missed"], 1)
        self.assertEqual(bench.compare_reports(single, both, scope)["extra"], 1)
        self.assertEqual(bench.compare_reports(both, both, scope)["both"], 2)
        defaults = ('(kicad_pcb (gr_line (uuid "a")) (footprint "R" (fp_line (uuid "b")))'
                    ' (gr_line (layers "B.Cu") (layer "F.SilkS") (uuid "c"))'
                    ' (gr_line (layer F.SilkS) (layers F.Mask) (uuid "d"))'
                    ' (gr_line (layer F.SilkS) (layers F.Cu) (uuid "e")))')
        scope = bench.checked_uuids(defaults)
        self.assertEqual(scope, {"a", "b", "c", "d", "e"})
        self.assertTrue(bench.items_in_scope(scope, "silk_edge_clearance", ["a", "c"]))
        self.assertTrue(bench.items_in_scope(scope, "clearance", ["c", "e"]))
        self.assertFalse(bench.items_in_scope(scope, "creepage", ["d", "e"]))
        self.assertEqual(list(bench.tokens('"open')), [("str", "open")])
        # KiCad 9 wrote some teardrop values without their "(". A text that says the same is a text.
        broken = '(kicad_pcb (footprint "R" (pad "1" smd rect (teardrops (curved_edges no)filter_ratio 0.9) (enabled yes)) (uuid "p1"))) (via (uuid "v")))'
        self.assertEqual(bench.checked_uuids(broken), {"p1", "v"})
        self.assertEqual(bench.parse_sexpr('(a (b)"filter_ratio" (c)max_width 1))'), ["a", ["b"], "filter_ratio", ["c"], ["max_width", "1"]])

    def test_margin_and_outline_are_independent_searches_for_one_via(self):
        board = ('(kicad_pcb (via (uuid "v")) (gr_line (layer "Edge.Cuts") (uuid "e")) '
                 '(gr_line (layer "Margin") (uuid "m1")) '
                 '(footprint "F" (fp_line (layer "Margin") (uuid "m2"))))')
        scope = bench.checked_uuids(board)

        def hit(a, b):
            return dict(type="copper_edge_clearance", severity="error", items=[dict(uuid=a), dict(uuid=b)])

        kicad = dict(violations=[hit("m1", "v"), hit("e", "v")])
        ours = dict(violations=[hit("v", "e"), hit("v", "m2")])
        result = bench.compare_reports(kicad, ours, scope, creepage=False, board_text=board)
        self.assertEqual((result["both"], result["missed"], result["extra"]), (2, 0, 0))
        ours["violations"].pop()
        result = bench.compare_reports(kicad, ours, scope, creepage=False, board_text=board)
        self.assertEqual((result["both"], result["missed"], result["extra"]), (1, 1, 0))

    def test_edge_clearance_roles_and_non_track_matching(self):
        board = (
            '(kicad_pcb '
            '(segment (uuid "t1")) '
            '(arc (uuid "a1")) '
            '(via (uuid "v1")) '
            '(gr_line (layer "Edge.Cuts") (uuid "e1")) '
            '(gr_line (layer "Edge.Cuts") (uuid "e2")) '
            '(gr_line (layer "F.SilkS") (uuid "s1")) '
            '(footprint "F" (uuid "fp1") '
            '  (pad "1" thru_hole circle (drill 0.6) (uuid "p1")) '
            '  (pad "" np_thru_hole oval (drill oval 1.0 2.0) (uuid "slot1")) '
            '  (pad "" np_thru_hole circle (drill 1.0) (uuid "round1")) '
            '  (pad "" np_thru_hole oval (drill oval bad 2.0) (uuid "bad1")) '
            '  (pad "" np_thru_hole oval (uuid "nodrill")) '
            '  (fp_line (layer "Edge.Cuts") (uuid "fe1"))) '
            '(zone (uuid "z1")))'
        )
        tracks, edges = bench.edge_clearance_roles(board)
        self.assertEqual(tracks, {"t1", "a1"})
        self.assertEqual(edges, dict.fromkeys(("e1", "e2", "fe1", "slot1"), "Edge.Cuts"))
        scope = bench.checked_uuids(board)

        # Pad matched by copper item UUID even when KiCad and HyperDRC pick different Edge.Cuts segments.
        # Track still requires exact (edge, track) pair match.
        kicad = {"violations": [
            {"type": "copper_edge_clearance", "severity": "error", "items": [{"uuid": "e1"}, {"uuid": "p1"}]},
            {"type": "copper_edge_clearance", "severity": "warning", "items": [{"uuid": "e1"}, {"uuid": "z1"}]},
            {"type": "copper_edge_clearance", "severity": "error", "items": [{"uuid": "e1"}, {"uuid": "t1"}]},
            {"type": "copper_edge_clearance", "severity": "error", "items": [{"uuid": "slot1"}, {"uuid": "slot1"}]},
        ]}
        ours = {"violations": [
            {"type": "copper_edge_clearance", "severity": "error", "items": [{"uuid": "e2", "kind": "edge"}, {"uuid": "p1", "kind": "pad"}]},
            {"type": "copper_edge_clearance", "severity": "warning", "items": [{"uuid": "e2", "kind": "edge"}, {"uuid": "z1", "kind": "zone"}]},
            {"type": "copper_edge_clearance", "severity": "error", "items": [{"uuid": "e2", "kind": "edge"}, {"uuid": "t1", "kind": "track"}]},
            {"type": "copper_edge_clearance", "severity": "error", "items": [{"uuid": "slot1", "kind": "edge"}, {"uuid": "slot1", "kind": "pad"}]},
        ]}
        cmp = bench.compare_reports(kicad, ours, scope, creepage=False, board_text=board)
        self.assertEqual((cmp["both"], cmp["missed"], cmp["extra"], cmp["severity_diff"]), (3, 1, 1, 0))
        self.assertEqual(cmp["missed_items"], [("copper_edge_clearance", ("e1", "t1"))])
        self.assertEqual(cmp["extra_items"], [("copper_edge_clearance", ("e2", "t1"))])


DRU = """(version 1)
# keep this comment
(rule "plain clearance"
    (constraint clearance (min 0.2mm))
    (condition "A.NetName == '(x)'"))
(rule "creepage only"
    (layer outer)
    (constraint creepage (min 11mm))
    (condition "A.NetName == 'say \\"(hi)\\"'"))
(rule "both"
    (constraint clearance (min 8mm))
    (constraint creepage (min 11mm)))
"""


class CreepageStripTests(unittest.TestCase):
    def test_strip_creepage(self):
        out = bench.strip_creepage(DRU)
        self.assertNotIn("creepage (min", out)
        self.assertNotIn('"creepage only"', out)                 # left with no constraint: removed
        self.assertIn('(rule "plain clearance"', out)
        self.assertIn("(condition \"A.NetName == '(x)'\")", out)  # parentheses in strings survive
        self.assertIn('(rule "both"\n    (constraint clearance (min 8mm))', out)
        self.assertIn("# keep this comment", out)
        self.assertEqual(bench.strip_creepage("(version 1)\n"), "(version 1)\n")
        # comments with parentheses, strings at the top level, a constraint's string argument
        tricky = ('# (rule "fake" (constraint creepage\n'
                  '(rule "c" # mid-line: not a comment, but no parentheses\n'
                  '    # a comment line ( with ( parens\n'
                  '    (constraint creepage (min 1mm))\n'
                  '    (condition "A.NetName == \\"x)\\""))\n'
                  '"stray (rule string"\n'
                  '(rule "d" (constraint clearance (min 1mm)) (constraint creepage (min 2mm)))\n')
        out = bench.strip_creepage(tricky)
        self.assertTrue(out.startswith('# (rule "fake" (constraint creepage\n'))
        self.assertNotIn('(rule "c"', out)
        self.assertIn('"stray (rule string"', out)
        self.assertIn('(rule "d" (constraint clearance (min 1mm)) )', out)
        with self.assertRaises(ValueError):
            bench.strip_creepage('(rule "x" (condition "open))')
        # comment lines between tokens (as KiCad's lexer allows): the creepage constraint must
        # still go, and the clearance constraint must still count, so the rule stays
        commented = ('(rule\n# why\n "e"\n'
                     '    (constraint\n    # explanation\n    creepage (min 11mm))\n'
                     '    (\n# x\nconstraint clearance (min 8mm)))\n')
        out = bench.strip_creepage(commented)
        self.assertNotIn("creepage (min", out)
        self.assertIn("constraint clearance (min 8mm)", out)
        self.assertIn('"e"', out)
        only = '(rule "f"\n  (constraint\n  # c\n  creepage (min 1mm)))\n'
        self.assertEqual(bench.strip_creepage(only), "\n")
        self.assertEqual(bench._head('(a b (c) d)', 0, 5), ["a", "b"])
        self.assertEqual(bench._head('(a "s" b)', 0), ["a"])
        self.assertEqual(bench._head('(a', 0), ["a"])
        with self.assertRaises(ValueError):
            bench.strip_creepage('"unterminated')
        self.assertEqual(bench.strip_creepage('"a \\" (rule" # last line'), '"a \\" (rule" # last line')
        self.assertEqual(bench.strip_creepage('(version 1)\n# (rule no newline'), '(version 1)\n# (rule no newline')
        with self.assertRaises(ValueError):
            bench.strip_creepage('(rule "x" (constraint creepage (min 1mm))')

    def test_balanced_end(self):
        self.assertEqual(bench.balanced_end('(a "b)" (c))x', 0), 12)
        with self.assertRaises(ValueError):
            bench.balanced_end("(a (b)", 0)


class CompareTests(unittest.TestCase):
    def test_net_lengths(self):
        scope = bench.checked_uuids(BOARD)
        self.assertEqual(scope.length_items, {"t1", "t2", "v1", "a1", "pad"})
        items = [{"uuid": u, "description": "Track [D[0]] on top"} for u in ("t1", "a1")]
        k = {"type": "length_out_of_range", "severity": "error", "items": items,
             "description": "Track length out of range (rule 'bus' min length 4.000001 mm; actual 4 mm)"}
        ours = dict(k, rule="bus", required=4.000001, actual=4, items=[{"uuid": u, "net": "D[0]"} for u in ("v1", "pad")])

        def compare(left, right):
            return bench.compare_reports({"violations": left}, {"violations": right}, scope)

        self.assertEqual(compare([k], [ours])["both"], 1)
        self.assertEqual(compare([k, k], [ours])["missed"], 1)
        self.assertEqual(compare([k], [ours, ours])["extra"], 1)
        self.assertEqual(compare([k], [dict(ours, severity="warning")])["severity_diff"], 1)
        path = {"rules": [{"name": "bus", "from_to": True, "status": "applied"}]}
        tied = dict(k, description=k["description"].replace("4.000001", "5.0000"))
        result = bench.compare_reports({"violations": [tied]}, {
            "custom_rules": path, "violations": [dict(ours, required=5, actual=4.2)]}, scope)
        self.assertEqual(result["both"], 1)
        for wrong in (dict(ours, actual=3), dict(ours, required=4.000002), dict(ours, rule="other"), dict(ours, required=5), dict(ours, actual=5),
                      dict(ours, items=ours["items"][:1]), dict(ours, items=[dict(i, net="D") for i in ours["items"]])):
            self.assertEqual(compare([k], [wrong])["missed"], 1)
        for wrong in (dict(k, description="unknown"), dict(k, items=[{"uuid": "e1"}]),
                      dict(k, items=[{"uuid": "t1"}]), dict(k, items=[items[0]] * 2),
                      dict(k, items=[items[0], dict(items[1], description="Track [E]")]),
                      dict(k, description=k["description"].replace("min", "max"))):
            with self.assertRaises(ValueError):
                compare([wrong], [ours])

    def test_via_count(self):
        scope = bench.checked_uuids("""(kicad_pcb (segment (uuid s)) (arc (uuid a)) (via (uuid v))
                                     (footprint U (uuid f) (pad 1 smd rect (uuid p))) (zone (uuid z)))""")
        self.assertEqual(scope.count_items, set("savp"))

        def report(*findings):
            return {"violations": list(findings)}

        def items(ids):
            return [{"uuid": uid} for uid in ids]

        kind = "too_many_vias"
        over = dict(type=kind, items=items("v"), severity="error",
                    description="Too many vias on a connection (rule 'test' max count 0; actual 1)")
        under = dict(type=kind, items=items("p"), severity="warning",
                     description="Too few vias on a connection (rule 'test' min count 1; actual 0)")
        a = dict(type=kind, items=items("vs"), severity="error", actual=1, required=0, rule="test")
        b = dict(type=kind, items=items("pa"), severity="warning", actual=0, required=1, rule="test")
        for uid in "vs":
            cmp = bench.compare_reports(report(under, dict(over, items=items(uid))), report(a, b), scope)
            self.assertEqual((cmp["both"], cmp["missed"], cmp["extra"], cmp["severity_diff"]), (2, 0, 0, 0))
        for wrong in [dict(a, items=items("a")), dict(a, rule="wrong"), dict(a, actual=2)]:
            cmp = bench.compare_reports(report(over), report(wrong), scope)
            self.assertEqual((cmp["missed"], cmp["extra"]), (1, 1))
        self.assertEqual(bench.compare_reports(report(over, over), report(a), scope)["missed"], 1)
        self.assertEqual(bench.compare_reports(report(over), report(a, a), scope)["extra"], 1)
        self.assertEqual(bench.compare_reports(report(under), report(dict(b, severity="error")), scope)["severity_diff"], 1)
        for bad in [dict(over, items=items("f")), dict(over, items=items("vs")), dict(over, description="bad"),
                    dict(over, description=over["description"].replace("many", "few"))]:
            with self.assertRaises(ValueError):
                bench.compare_reports(report(bad), report(a), scope)
        for bad in [dict(a, actual=0), dict(a, actual=0.1), dict(a, items=items("vv")), dict(a, items=items("z"))]:
            with self.assertRaises(ValueError):
                bench.compare_reports(report(over), report(bad), scope)

    def test_tuning_profiles(self):
        scope = bench.checked_uuids("(kicad_pcb)")
        label = "Missing tuning profile (Net Class: Ghost, Tuning Profile: X)"
        k = dict(type="missing_tuning_profile", severity="warning", description=label, items=[])
        h = dict(k, rule=label)
        ref = {"violations": [k, k]}

        def compare(*ours):
            return bench.compare_reports(ref, {"violations": list(ours)}, scope)

        self.assertEqual(bench.ledger(ref, scope)["total"], 0)
        self.assertEqual(compare(h, h)["both"], 2)
        self.assertEqual(compare(h)["missed"], 1)
        self.assertEqual(compare(h, dict(h, severity="error"))["severity_diff"], 1)
        wrong = compare(h, dict(h, rule=label.replace("Ghost", "Other")))
        self.assertEqual((wrong["missed"], wrong["extra"]), (1, 1))
        for bad in (dict(h, rule="unknown"), dict(h, items=[{"uuid": "p"}])):
            with self.assertRaises(ValueError):
                compare(bad)

    def test_net_skews(self):
        scope = bench.checked_uuids(BOARD)
        k = {"type": "skew_out_of_range", "severity": "error",
             "items": [{"uuid": "t1", "description": "Track [D[0]] on top"}],
             "description": "Skew between tracks out of range (rule 'bus' max skew 0.5000 mm; "
                            "actual -1.0000 mm; target net length 5.0000 mm (from A); actual 4.0000 mm)"}
        ours = {"type": "skew_out_of_range", "severity": "error", "rule": "bus",
                "required": 0.5, "actual": -1.0, "items": [{"uuid": "v1", "net": "D[0]"}]}

        def compare(left, right):
            return bench.compare_reports({"violations": left}, {"violations": right}, scope)

        self.assertEqual(compare([k], [ours])["both"], 1)
        self.assertEqual(compare([k], [dict(ours, severity="warning")])["severity_diff"], 1)
        # Exponent form for 1 nm skew.
        tiny_k = dict(k, description="Skew between tracks out of range (rule 'bus' max skew 0.0000 mm; "
                                     "actual -1.000e-06 mm; target net length 5.0000 mm (from A); actual 5.0000 mm)")
        tiny_o = dict(ours, required=0.0, actual=-1e-6)
        self.assertEqual(compare([tiny_k], [tiny_o])["both"], 1)
        # 1 nm violation that KiCad's MessageTextFromValue rounds to equal 4-decimal strings.
        tie_k = dict(k, description="Skew between tracks out of range (rule 'bus' max skew 4.5000 mm; "
                                    "actual -4.5000 mm; target net length 4.5000 mm (from A); actual 0.0000 mm)")
        tie_o = dict(ours, required=4.499999, actual=-4.5)
        self.assertEqual(compare([tie_k], [tie_o])["both"], 1)
        # Min skew at 0 (tied with reference) and NPTH pad with no net.
        min_k = dict(k, items=[{"uuid": "pad", "description": "NPTH pad 1 of J1"}],
                     description="Skew between tracks out of range (rule 'bus' min skew 0.5000 mm; "
                                 "actual 0.0000 mm; target net length 5.0000 mm (from ); actual 5.0000 mm)")
        min_o = dict(ours, required=0.5, actual=0.0, items=[{"uuid": "pad", "net": ""}])
        self.assertEqual(compare([min_k], [min_o])["both"], 1)
        # from_to rule ignores exact skew value on path ties.
        path_r = bench.compare_reports(
            {"violations": [k]},
            {"custom_rules": {"rules": [{"name": "bus", "from_to": True, "status": "applied"}]},
             "violations": [dict(ours, actual=-2.0)]},
            scope,
        )
        self.assertEqual(path_r["both"], 1)
        for wrong in (dict(ours, actual=-2.0), dict(ours, required=0.4), dict(ours, rule="other"),
                      dict(ours, items=[{"uuid": "v1", "net": "E"}])):
            self.assertEqual(compare([k], [wrong])["missed"], 1)
        for wrong in (dict(k, description="unknown"), dict(k, items=[{"uuid": "e1"}]),
                      dict(k, items=[{"uuid": "t1"}, {"uuid": "t2"}]),
                      dict(k, items=[{"uuid": "t1", "description": "Track on top"}]),
                      dict(k, description=k["description"].replace("max skew 0.5000", "min skew 0.5000")),
                      dict(k, description=k["description"].replace("actual -1.0000", "actual 1.0000"))):
            with self.assertRaises(ValueError):
                compare([wrong], [ours])

    def test_diff_pair_gaps(self):
        scope = bench.checked_uuids('(kicad_pcb (segment (uuid p)) (arc (uuid n)) (via (uuid v)))')
        self.assertEqual(scope.tracks, {"p", "n"})

        def report(*pairs):
            return {"violations": [{"type": "diff_pair_gap_out_of_range", "severity": severity,
                                    "items": [{"uuid": uid} for uid in ids]} for ids, severity in pairs]}

        both = report(("pn", "error"), ("pn", "warning"))
        self.assertEqual(bench.compare_reports(both, both, scope)["both"], 2)
        one = bench.compare_reports(both, report(("pn", "warning")), scope)
        self.assertEqual((one["missed"], one["severity_diff"]), (1, 0))
        other = bench.compare_reports(both, report(("np", "warning"), ("pn", "error"), ("pn", "error")), scope)
        self.assertEqual((other["extra"], other["severity_diff"]), (1, 1))
        for ids in ("p", "pv"):
            with self.assertRaises(ValueError):
                bench.compare_reports(report((ids, "error")), both, scope)

    def test_uncoupled_lengths(self):
        scope = bench.checked_uuids(BOARD)
        self.assertEqual(scope.vias, {"v1"})
        ref = {"type": bench.UNCOUPLED, "severity": "warning",
               "description": "Differential uncoupled length too long (r maximum uncoupled length 5.0000 mm; actual 5.1574 mm)",
               "items": [{"uuid": "v1", "description": "Via [D[1]+] on F.Cu - B.Cu"},
                         {"uuid": "t1", "description": "Track [D[1]-] on F.Cu, length 1 mm"}]}
        ours = {"type": bench.UNCOUPLED, "severity": "warning", "rule": "r", "required": 5, "actual": 5.157419,
                "items": [{"uuid": "a1", "net": "D[1]+"}, {"uuid": "t1", "net": "D[1]-"}]}

        def compare(k, o):
            return bench.compare_reports({"violations": k}, {"violations": o}, scope)

        self.assertEqual(compare([ref], [ours])["both"], 1)
        escaped = dict(ours, items=[{"uuid": "t2", "net": "D{slash}1+"}])
        shown = dict(ref, items=[{"uuid": "v1", "description": "Via [D/1+] on F.Cu - B.Cu"}])
        self.assertEqual(compare([shown], [escaped])["both"], 1)
        self.assertEqual(compare([ref, ref], [ours])["missed"], 1)
        self.assertEqual(compare([ref], [dict(ours, severity="error")])["severity_diff"], 1)
        for wrong in (dict(ours, rule="other"), dict(ours, required=4), dict(ours, actual=5.1575),
                      dict(ours, items=ours["items"][::-1])):
            result = compare([ref], [wrong])
            self.assertEqual((result["missed"], result["extra"]), (1, 1))
        for limit, actual in [("0.999999", "1"), ("0", "1.000e-06")]:
            desc = "(r maximum uncoupled length %s mm; actual %s mm)" % (limit, actual)
            left = dict(ref, items=ref["items"][:1], description=desc)
            right = dict(ours, items=ours["items"][:1], required=float(limit), actual=float(actual))
            self.assertEqual(compare([left], [right])["both"], 1)
        for bad in (dict(ref, description="unknown"), dict(ref, items=[]), dict(ref, items=[{"uuid": "pad"}]),
                    dict(ref, items=[{"uuid": "a1"}]), dict(ref, description="(r maximum uncoupled length 5 mm; actual 2 mm)")):
            with self.assertRaises(ValueError):
                compare([bad], [ours])
    def test_slivers(self):
        scope = bench.checked_uuids('(kicad_pcb (layers (0 "F.Cu" signal "Top (RF)") (2 "B.Cu" signal))'
                                    ' (gr_poly (layer "F.Cu") (uuid "drawing")))')
        self.assertIn("drawing", scope)
        k = {"type": "copper_sliver", "severity": "warning", "description": "Copper sliver (Top (RF))", "items": []}
        o = {"type": "copper_sliver", "severity": "warning", "layer": "F.Cu", "items": []}

        def compare(left, right):
            return bench.compare_reports({"violations": left}, {"violations": right}, scope)

        self.assertEqual(bench.ledger({"violations": [k]}, scope)["total"], 0)
        self.assertEqual(compare([k, k], [o])["missed"], 1)
        self.assertEqual(compare([k], [o, o])["extra"], 1)
        self.assertEqual(compare([k], [dict(o, severity="error")])["severity_diff"], 1)
        self.assertEqual(compare([k, k], [o, o])["both"], 2)
        self.assertEqual(compare([k] * 199, [o] * 200)["capped"], 1)
        wrong = compare([k], [dict(o, layer="B.Cu")])
        self.assertEqual((wrong["missed"], wrong["extra"]), (1, 1))
        for left, right in (([dict(k, description="Copper sliver")], []), ([], [dict(o, layer=None)]),
                            ([], [dict(o, items=[{"uuid": "a"}])])):
            with self.assertRaises(ValueError):
                compare(left, right)

    def test_necks(self):
        board = '(kicad_pcb (layers (0 "F.Cu" signal "Top")) (via (uuid a)) (via (uuid b)) (segment (uuid c)))'
        scope = bench.checked_uuids(board)
        self.assertEqual(scope, {"a", "b", "c"})
        k = {"type": "connection_width", "severity": "warning", "items": [{"uuid": "b"}, {"uuid": "a"}],
             "description": "Copper connection too narrow (rule 'r' minimum connection width 0.2000 mm; actual 0.1235 mm) (Top)"}
        h = dict(k, layer="F.Cu", rule="r", required=0.2, actual=0.123456, items=k["items"] + [{"uuid": "c"}])

        def compare(expected, actual):
            return bench.compare_reports({"violations": expected}, {"violations": actual}, scope, board_text=board)

        self.assertEqual(compare([k, k], [h, h])["both"], 2)
        self.assertEqual(compare([k, k], [h])["missed"], 1)
        self.assertEqual(compare([k], [h, h])["extra"], 1)
        self.assertEqual(compare([k], [dict(h, severity="error")])["severity_diff"], 1)
        for change in (dict(required=0.25), dict(actual=0.12344), dict(layer="B.Cu"), dict(rule="other"),
                       dict(items=[{"uuid": "c"}, {"uuid": "a"}])):
            self.assertEqual(compare([k], [dict(h, **change)])["both"], 0)
        with self.assertRaises(ValueError):
            compare([dict(k, description="bad")], [h])
        with self.assertRaises(ValueError):
            compare([k], [dict(h, items=[])])
        # Both have a and b, but only the first one has c as well.
        ac = dict(k, items=[{"uuid": "a"}, {"uuid": "c"}])
        ab = dict(h, items=k["items"])
        self.assertEqual(compare([k, ac], [h, ab])["both"], 2)
        self.assertEqual(compare([ac, k], [h, ab])["both"], 2)
        single = dict(k, items=[{"uuid": "a"}])
        self.assertEqual(compare([single], [dict(h, items=single["items"])])["both"], 1)
        # KiCad omits footprint zones from the report. Keep all other IDs.
        board = '(kicad_pcb (layers (0 "F.Cu" signal "Top")) (via (uuid a)) (footprint "F" (zone (uuid b))))'
        hidden = dict(k, items=[])
        self.assertEqual(compare([single], [ab])["both"], 1)
        self.assertEqual(compare([hidden], [dict(h, items=[{"uuid": "b"}])])["both"], 1)
        self.assertEqual(compare([hidden], [ab])["both"], 0)
        self.assertEqual(compare([hidden], [])["missed"], 1)
        with tempfile.TemporaryDirectory() as d:
            p = os.path.join(d, "k.json")
            with open(p, "w", encoding="utf-8") as f:
                json.dump(dict(kicad_report("b.kicad_pcb"), violations=[
                    hidden, dict(k, items=[{"uuid": "11111111-1111-1111-1111-111111111111"},
                                   {"uuid": "22222222-2222-2222-2222-222222222222"}])
                ]), f)
            self.assertEqual(len(bench.read_report(p, kicad_board="b.kicad_pcb")["violations"]), 2)

    def test_connection_selects_two_before_omitting_footprint_zones(self):
        board = """(kicad_pcb (layers (0 F.Cu signal)) (via (uuid v)) (segment (uuid t))
                   (zone (uuid a)) (zone (uuid b)) (footprint X (zone (uuid x)) (zone (uuid y))))"""
        scope = bench.checked_uuids(board)
        desc = "Copper connection too narrow (board setup constraints minimum connection width 0.2000 mm; actual 0.1500 mm) (F.Cu)"

        def neck(ids):
            return dict(type="connection_width", severity="warning", items=[dict(uuid=u) for u in ids],
                        layer="F.Cu", description=desc, rule="board setup constraints", required=0.2, actual=0.15)

        for contributors, valid, invalid in (
                ("abx", ["a", "b", "ab"], ["", "x", "ax", "v"]),
                ("axy", ["", "a"], ["x", "ab"]),
                ("vax", ["v", "va"], ["", "a", "vx"]),
                ("vtax", ["vt", "tv"], ["", "v", "va", "ta"])):
            for shown in valid + invalid:
                with self.subTest(contributors=contributors, shown=shown):
                    c = bench.compare_reports(dict(violations=[neck(shown)]), dict(violations=[neck(contributors)]),
                                              scope, board_text=board)
                    self.assertEqual((c["both"], c["missed"], c["extra"]),
                                     (1, 0, 0) if shown in valid else (0, 1, 1))

    def test_only_repeated_zone_witnesses_are_ambiguous(self):
        board = """(kicad_pcb (layers (0 F.Cu signal) (4 In1.Cu power GND1) (2 B.Cu signal))
                    (zone (uuid a) (layer In1.Cu)) (zone (uuid b) (layer In1.Cu))
                    (zone (uuid x) (layer In1.Cu)) (footprint X (zone (uuid x) (keepout))))"""
        scope = bench.checked_uuids(board)
        zone = dict(type="zones_intersect", severity="error", layer="In1.Cu", items=[dict(uuid="a"), dict(uuid="b")])
        name = "a (quoted 'rule')"
        text = "Copper connection too narrow (rule '%s' minimum connection width 0.2100 mm; actual 0.1500 mm) (GND1)"
        neck = dict(type="connection_width", severity="warning", layer="In1.Cu", items=[dict(uuid="a")],
                    description=text % name, rule=name, required=0.21, actual=0.15)
        sliver = dict(type="copper_sliver", severity="warning", layer="In1.Cu", items=[], description="Copper sliver (GND1)")
        for f in (zone, neck, sliver):
            for excluded in (False, True):
                report = dict(violations=[dict(f, excluded=excluded)])
                comparison = bench.compare_reports(report, report, scope, board_text=board)
                self.assertEqual((comparison["both"], comparison["severity_diff"]), (1, 0))
        for f in (zone, neck):
            with self.assertRaisesRegex(ValueError, "duplicate zone identifier"):
                bench.compare_reports({}, dict(violations=[f]), scope, board_text=board.replace("uuid x", "uuid a"))
        old = "(kicad_pcb (zone (tstamp FAB) (layer F.Cu)))"
        self.assertEqual(bench.zone_layers(old)[0], {"00000000-0000-0000-0000-000000000fab": {"F.Cu"}})

    def test_variable_messages_and_anonymous_fields(self):
        scope = bench.checked_uuids('(kicad_pcb (gr_text "A" (uuid a)) (footprint "lib:X" '
                                    '(property "Value" "V" (uuid v)) (property "Part" "P" (uuid p))) '
                                    '(table (cells (table_cell "T" (uuid c)))))')
        self.assertEqual(scope.anonymous_text, {"p", "c"})
        self.assertTrue(bench.items_in_scope(scope, "generic_error", ["p", "a"]))
        self.assertFalse(bench.items_in_scope(scope, "clearance", ["p"]))
        marker = {"type": "generic_warning", "severity": "warning", "items": [{"uuid": "a"}],
                  "description": "stop", "message": "stop"}
        field = dict(marker, items=[{"uuid": "p"}])
        cell = {"type": "unresolved_variable", "severity": "error", "items": [{"uuid": "c"}]}
        ref = {"violations": [marker, marker, dict(field, items=[]), dict(cell, items=[]),
                              dict(marker, items=[{"uuid": "outside"}])]}
        ours = {"violations": [marker, marker, field, cell]}
        self.assertEqual(bench.compare_reports(ref, ours, scope)["both"], 4)
        cell["excluded"] = True
        self.assertEqual(bench.compare_reports(ref, ours, scope)["severity_diff"], 1)
        del cell["excluded"]
        self.assertEqual(bench.ledger(ref, scope)["total"], 1)
        ours["violations"].pop(0)
        self.assertEqual(bench.compare_reports(ref, ours, scope)["missed"], 1)
        ours["violations"].append(dict(marker, severity="error"))
        self.assertEqual(bench.compare_reports(ref, ours, scope)["severity_diff"], 1)
        ours["violations"][-1]["message"] = "wrong"
        result = bench.compare_reports(ref, ours, scope)
        self.assertEqual((result["missed"], result["extra"]), (1, 1))

    def test_directed_angles(self):
        def angle(a, b, value, severity="error"):
            return {"type": "track_angle", "items": [{"uuid": a}, {"uuid": b}], "severity": severity,
                    "description": "Track angle (rule 'r' min angle 120.000°; actual %.3f°)" % value,
                    "actual": value, "required": 120}

        def compare(k, o):
            return bench.compare_reports({"violations": k}, {"violations": o}, {"a", "b"})

        x, y = angle("a", "b", 26.565051), angle("b", "a", 63.434949)
        warn = dict(x, severity="warning")
        for actual, limit, display in ((6.003500169845692, 120, "6.004"), (6.427499853790959, 120, "6.427"),
                                       (0.0000081891, 120, "8.189e-06"), (44.999748, 45, "44.9997"),
                                       (45.000252, 45, "45.0003")):
            ref = dict(x, description="Track angle (rule 'r' min angle %s°; actual %s°)" % (limit, display))
            self.assertEqual(compare([ref], [dict(x, actual=actual, required=limit)])["both"], 1)
            self.assertEqual(compare([ref], [dict(x, actual=actual + 0.001, required=limit)])["missed"], 1)
        right = dict(angle("a", "b", 89.99998), required=90)
        self.assertEqual(compare([dict(right, description="Track angle (min angle 90°; actual 90°)")], [right])["both"], 1)
        self.assertEqual(compare([x, y], [y, x])["both"], 2)
        self.assertEqual(compare([x, y], [x])["missed"], 1)
        self.assertEqual(compare([x], [x, x])["extra"], 1)
        self.assertEqual(compare([x], [warn])["severity_diff"], 1)
        self.assertEqual(compare([x, warn], [warn, x])["severity_diff"], 0)
        self.assertEqual(compare([x, warn], [warn])["severity_diff"], 0)
        self.assertEqual(compare([x] * 199, [x] * 200)["capped"], 1)
        self.assertEqual(compare([angle("a", "c", 30)], [])["missed"], 0)
        for wrong in ([x, x], [x, dict(y, actual=63.434)], [x, dict(y, items=x["items"])]):
            result = compare([x, y], wrong)
            self.assertEqual((result["missed"], result["extra"]), (1, 1))
        for k, o in (([dict(x, description="unreadable")], []), ([], [dict(x, actual=True)]),
                     ([dict(x, description="Track angle (a; actual 1e-999°)")], []),
                     ([], [dict(x, items=[])]), ([], [dict(x, actual=float("nan"))])):
            with self.assertRaises(ValueError):
                compare(k, o)

    def test_findings_and_compare(self):
        scope = {"t1", "t2", "v1", "e1"}
        kicad = {"violations": [
            {"type": "clearance", "items": [{"uuid": "t2"}, {"uuid": "t1"}]},
            {"type": "clearance", "items": [{"uuid": "t1"}, {"uuid": "pad"}]},      # a pad: out of scope
            {"type": "zones_intersect", "items": [{"uuid": "t1"}]},                # not a hyperdrc type
            {"type": "hole_to_hole", "items": [{"uuid": "v1"}, {"uuid": "t1"}]},
            {"type": "clearance", "items": []},
        ]}
        k = bench.kicad_findings(kicad, scope)
        self.assertEqual(k, {("clearance", ("t1", "t2")), ("hole_to_hole", ("t1", "v1"))})
        ours = bench.hyperdrc_findings({"violations": [
            {"type": "clearance", "items": [{"uuid": "t1"}, {"uuid": "t2"}]},
            {"type": "copper_edge_clearance", "items": [{"uuid": "t1"}, {"uuid": "e1"}]}]})
        c = bench.compare(k, ours)
        self.assertEqual((c["both"], c["missed"], c["extra"], c["capped"]), (1, 1, 1, 0))
        self.assertEqual(c["by_type"]["clearance"], {"both": 1, "missed": 0, "extra": 0, "capped": 0, "overlap": 0})
        self.assertEqual(c["by_type"]["hole_to_hole"]["missed"], 1)
        self.assertEqual(c["by_type"]["copper_edge_clearance"]["extra"], 1)
        self.assertEqual(c["severity_diff"], 0)
        self.assertEqual(bench.hyperdrc_findings({}), set())
        # extras of a type KiCad stopped reporting are "capped", not extra
        c = bench.compare(k, ours, capped={"copper_edge_clearance"})
        self.assertEqual((c["extra"], c["capped"]), (0, 1))
        self.assertEqual(c["by_type"]["copper_edge_clearance"]["capped"], 1)
        self.assertEqual(c["capped_types"], ["copper_edge_clearance"])
        # matched findings with different severities are counted
        ksev = {("clearance", ("t1", "t2")): "warning"}
        hsev = {("clearance", ("t1", "t2")): "error"}
        c = bench.compare(k, ours, frozenset(), ksev, hsev)
        self.assertEqual(c["severity_diff"], 1)
        self.assertEqual(c["severity_diff_items"], [["clearance", ["t1", "t2"], "warning", "error"]])
        self.assertEqual(bench.compare(k, ours, frozenset(), ksev, ksev)["severity_diff"], 0)

    def test_types_are_the_table_of_checks(self):
        # docs/ARCHITECTURE.md, "Add a check": a type that HyperDRC reports is compared with KiCad.
        root = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..")
        with open(os.path.join(root, "include", "hd", "drc.hpp"), encoding="utf-8") as f:
            names = dict(re.findall(r'constexpr const char\* (k\w+) = "(\w+)";', f.read()))
        with open(os.path.join(root, "src", "checks.cpp"), encoding="utf-8") as f:
            rows = re.findall(r"^ *\{vt::(k\w+),", f.read(), re.M)
        self.assertGreater(len(rows), 1)
        self.assertEqual(sorted(names[r] for r in rows), sorted(bench.TYPES))
        self.assertEqual(sorted(names), sorted(rows))  # each type has its row

    def test_pad_findings_are_matched_by_message(self):
        def kicad(t, text):
            return {"type": t, "severity": "warning", "description": text, "items": [{"uuid": "p", "description": "Pad 1"}]}

        def ours(t, message=None):
            v = {"type": t, "severity": "warning", "items": [{"kind": "pad", "uuid": "p"}],
                 "description": t + ": words at (1.000, 2.000) mm: pad"}
            return dict(v, message=message) if message else v
        k = {"violations": [kicad("padstack", "Padstack is questionable (a)"), kicad("padstack", "Padstack is questionable (a)"),
                            kicad("padstack", "Padstack is questionable (b)"), kicad("padstack_invalid", "Padstack is not valid (a)"),
                            kicad("through_hole_pad_without_hole", "Through hole pad has no hole")]}
        h = {"violations": [ours("padstack", "(a)"), ours("padstack", "(b)"), ours("padstack_invalid", "(a)"),
                            ours("through_hole_pad_without_hole")]}
        want = {("padstack", ("p", "(a)")), ("padstack", ("p", "(b)")), ("padstack_invalid", ("p", "(a)")),
                ("through_hole_pad_without_hole", ("p", ""))}
        self.assertEqual(bench.hyperdrc_findings(h), want)
        # KiCad gives the first message for two layers: the second one is missed, not merged
        self.assertEqual(bench.kicad_findings(k, {"p"}), want | {("padstack", ("p", "(a)", "#2"))})
        self.assertEqual(bench.kicad_findings(k, {"other"}), set())
        self.assertEqual(set(bench.severities(k)), bench.kicad_findings(k, {"p"}))
        self.assertEqual(bench.definition_message({"type": "padstack"}), "")

    def test_footprint_faults_use_the_parent_id_and_each_message(self):
        board = ('(kicad_pcb (module "A" (tstamp old)) (footprint "B" (uuid f) '
                 '(property "Reference" "B" (uuid text)) (pad "1" smd rect (uuid p))))')
        scope = bench.checked_uuids(board)
        self.assertEqual(scope, {"old", "f", "p", "text"})
        k = {"violations": [{"type": "footprint", "items": [{"uuid": "f"}],
                             "description": "Footprint is not valid (unknown %s)" % n} for n in ("X", "Y")]}
        k["violations"].append({"type": "footprint_type_mismatch", "items": [{"uuid": "old"}],
                                "description": "Footprint component type doesn't match footprint pads (detail)"})
        self.assertEqual(bench.kicad_findings(k, scope), {("footprint", ("f", "(unknown X)")),
                                                        ("footprint", ("f", "(unknown Y)")),
                                                        ("footprint_type_mismatch", ("old", "(detail)"))})
        self.assertFalse(bench.kicad_findings(k, {"p"}))

    def test_net_tie_shorts(self):
        def kicad(first, *pads):
            return {"type": "shorting_items", "description": bench.NET_TIE_SHORT,
                    "items": [first] + [{"uuid": p, "description": "Pad"} for p in pads]}

        def ours(*uuids):
            return {"type": "shorting_items", "message": "net-tie copper joins pads", "description": "x",
                    "items": [{"uuid": u} for u in uuids]}
        bar = {"uuid": "bar", "description": "Segment of T1 on F.Cu"}
        # KiCad's JSON has the first two items only, so two shorts can look the same
        k = bench.kicad_findings({"violations": [kicad(bar, "p1"), kicad(bar, "p1")]}, {"p1", "p2", "p3"})
        self.assertEqual(k, {("shorting_items", ("net tie", "bar", "p1")), ("shorting_items", ("net tie", "bar", "p1", "#2"))})
        self.assertEqual(bench.hyperdrc_findings({"violations": [ours("bar", "p1", "p2"), ours("bar", "p1", "p3")]}), k)
        # text is not read, and a pad outside the scope is not compared
        for item in ("Footprint text 'A' of T1", "Text 'A' of T1", "PCB text 'A'"):
            self.assertEqual(bench.kicad_findings({"violations": [kicad({"uuid": "t", "description": item}, "p1")]}, {"p1"}), set())
        self.assertEqual(bench.kicad_findings({"violations": [kicad(bar, "p9")]}, {"p1"}), set())
        # a short between two nets is matched by its items, as before
        nets = {"type": "shorting_items", "description": "Items shorting two nets (nets A and B)", "items": [{"uuid": "b"}, {"uuid": "a"}]}
        self.assertFalse(bench.net_tie_short(nets))
        self.assertEqual(bench.kicad_findings({"violations": [nets]}, {"a", "b"}), {("shorting_items", ("a", "b"))})

    def test_repeated_courtyard_findings_each_count(self):
        def report(*found):
            return {"violations": [{"type": t, "severity": s, "items": [{"uuid": u} for u in uu]} for t, s, *uu in found]}

        def compared(kicad, ours):
            c = bench.compare_reports(kicad, ours, {"f1", "f2"})
            return c["both"], c["missed"], c["extra"], c["severity_diff"]
        bad = ("malformed_courtyard", "error", "f1")
        self.assertEqual(compared(report(bad, bad, bad), report(bad)), (1, 2, 0, 0))
        self.assertEqual(compared(report(bad), report(bad, bad, bad)), (1, 0, 2, 0))
        self.assertEqual(compared(report(bad, bad), report(bad, bad)), (2, 0, 0, 0))
        front, back = ("courtyards_overlap", "error", "f1", "f2"), ("courtyards_overlap", "warning", "f2", "f1")
        self.assertEqual(compared(report(front, back), report(back, front)), (2, 0, 0, 0))
        self.assertEqual(compared(report(front, back), report(front)), (1, 1, 0, 0))
        self.assertEqual(compared(report(front, back), report(front, front)), (2, 0, 0, 1))
        self.assertEqual(compared(report(bad + ("gone",), bad + ("gone",)), report()), (0, 0, 0, 0))  # out of scope
        # KiCad repeats other findings for each layer of the same two items: one of ours for all.
        short = ("shorting_items", "error", "f1", "f2")
        self.assertEqual(compared(report(short, short), report(short)), (1, 0, 0, 0))

    def test_exclusions(self):
        def finding(a, b, excluded=None, kind="clearance", severity="error", **more):
            v = {"type": kind, "severity": severity, "items": [{"uuid": a}, {"uuid": b}], **more}
            return v if excluded is None else dict(v, excluded=True, comment=excluded)

        def compare(k, o):
            c = bench.compare_reports({"violations": k}, {"violations": o}, {"a", "b"})
            self.assertEqual((c["missed"], c["extra"]), (0, 0))
            return c["severity_diff"], c["excluded"], c["exclusion_unconfirmed"]

        plain, one, two = finding("a", "b"), finding("b", "a", "one"), finding("a", "b", "two")
        unsure = dict(plain, exclusion_unconfirmed=True)
        self.assertEqual(bench.severity_label(plain), "error")
        self.assertEqual(bench.severity_label(one), "error (excluded): one")
        self.assertEqual(bench.severity_label(finding("a", "b", "", severity="warning")), "warning (excluded)")
        self.assertEqual(compare([plain], [plain]), (0, 0, 0))
        self.assertEqual(compare([one], [one]), (0, 1, 0))
        self.assertEqual(compare([one], [two]), (1, 1, 0))      # another comment
        self.assertEqual(compare([one], [plain]), (1, 1, 0))    # hyperdrc reports it as new
        self.assertEqual(compare([plain], [one]), (1, 0, 0))    # hyperdrc hides a finding
        self.assertEqual(compare([one], [unsure]), (0, 0, 1))   # a known limit, still visible
        self.assertEqual(compare([plain], [unsure]), (0, 0, 0))
        self.assertEqual(compare([one], [dict(unsure, severity="warning")]), (1, 1, 0))
        # KiCad reports the pair twice: excluded only if both are, with either comment.
        self.assertEqual(compare([one, two], [one]), (0, 1, 0))
        self.assertEqual(compare([one, two], [two]), (0, 1, 0))
        for pair in ([one, plain], [plain, one]):
            self.assertEqual(compare(pair, [plain]), (0, 0, 0))
            self.assertEqual(compare(pair, [one]), (1, 0, 0))

        warning = dict(plain, severity="warning")
        for layers in itertools.permutations([one, plain, warning]):
            self.assertEqual(compare(layers, [plain]), (0, 0, 0))
            self.assertEqual(compare(layers, [warning]), (1, 0, 0))
        for layers in ([one, warning], [warning, one]):
            self.assertEqual(compare(layers, [warning]), (0, 0, 0))

        # The confirmation flag stays with its path when the distances are sorted.
        creep = {"type": "creepage", "severity": "error", "items": [{"uuid": "a", "description": "Track [HV]"}, {"uuid": "b", "description": "Track [LV]"}],
                 "description": "Creepage violation (rule 'hv' creepage 6.0000 mm; actual 4.8000 mm)", "excluded": True, "comment": "c"}
        ours = {"type": "creepage", "rule": "hv", "actual": 4.8, "severity": "error", "items": [{"uuid": "a", "net": "HV"}, {"uuid": "b", "net": "LV"}]}
        self.assertEqual(compare([creep], [ours]), (1, 1, 0))
        self.assertEqual(compare([creep], [dict(ours, excluded=True, comment="c")]), (0, 1, 0))
        self.assertEqual(compare([creep], [dict(ours, excluded=True, comment="d")]), (1, 1, 0))
        uncertain = dict(ours, exclusion_unconfirmed=True)
        self.assertEqual(compare([creep], [uncertain]), (0, 0, 1))
        other = dict(creep, description=creep["description"].replace("4.8000", "3.0000"))
        self.assertEqual(compare([creep, other], [uncertain, dict(ours, actual=3.0)]), (1, 1, 1))
        self.assertEqual(compare([dict(creep, excluded=False)], [dict(ours, excluded=True, comment="c")]), (1, 0, 0))

        row = {"board": "a", "hyperdrc_s": 1, "compare": {"both": 5, "missed": 0, "extra": 0, "excluded": 3, "exclusion_unconfirmed": 2}}
        self.assertIn("a: 3 matched findings are excluded in the project. KiCad excludes 2 more", bench.table([row]))
        row["compare"]["exclusion_unconfirmed"] = 0
        self.assertNotIn("KiCad excludes", bench.table([row]))

    def test_exclusions_fixture(self):
        """The fixture has each state, and the generator writes the project that is in the folder."""
        with open(os.path.join(ROOT, "tests", "kicad", "exclusions.kicad_pro"), encoding="utf-8") as f:
            entries = json.load(f)["board"]["design_settings"]["drc_exclusions"]
        self.assertEqual({type(e) for e in entries}, {str, list})
        sys.path.insert(0, os.path.join(ROOT, "tests", "kicad"))
        import make_boards
        self.assertEqual(make_boards.exclusions().project()["board"]["design_settings"]["drc_exclusions"], entries)
        tie = make_boards.exclusion_creepage_tie()
        with open(os.path.join(ROOT, "tests", "kicad", tie.name + ".kicad_pro"), encoding="utf-8") as f:
            self.assertEqual(tie.project(), json.load(f))
        mixed = make_boards.class_exclusions()
        for suffix, data in (("pcb", mixed.pcb()), ("pro", json.dumps(mixed.project(), indent=2) + "\n"), ("dru", mixed.dru)):
            with open(os.path.join(ROOT, "tests", "kicad", mixed.name + ".kicad_" + suffix), encoding="utf-8") as f:
                self.assertEqual(data, f.read())

    def test_overlaps_kicad_does_not_report(self):
        rep = {"violations": [
            {"type": "shorting_items", "gap": -0.1, "items": [{"kind": "via", "uuid": "v"}, {"kind": "track", "uuid": "t"}]},
            {"type": "hole_clearance", "gap": -0.05, "items": [{"kind": "arc", "uuid": "a"}, {"kind": "via", "uuid": "v"}]},
            {"type": "shorting_items", "gap": -0.1, "items": [{"kind": "pad", "uuid": "p"}, {"kind": "track", "uuid": "t"}]},
            {"type": "shorting_items", "gap": 0, "items": [{"kind": "track", "uuid": "x"}, {"kind": "track", "uuid": "y"}]},
            {"type": "clearance", "gap": 0.05, "items": [{"kind": "track", "uuid": "t"}, {"kind": "track", "uuid": "u"}]},
            {"type": "tracks_crossing", "gap": -0.2, "items": [{"kind": "track", "uuid": "u"}]}]}
        # exact touching (gap 0) is something KiCad reports: not an overlap
        self.assertEqual(bench.overlaps(rep), {("shorting_items", ("t", "v")), ("hole_clearance", ("a", "v"))})
        ours = bench.hyperdrc_findings(rep)
        c = bench.compare(set(), ours, overlap=bench.overlaps(rep))
        self.assertEqual((c["extra"], c["overlap"]), (4, 2))
        # one KiCad does report is "both", not an overlap
        c = bench.compare({("shorting_items", ("t", "v"))}, ours, overlap=bench.overlaps(rep))
        self.assertEqual((c["both"], c["overlap"]), (1, 1))

    @staticmethod
    def on_disabled(uuids, layer="In5.Cu", kind="gr_text", severity="error", **more):
        """One item_on_disabled_layer finding, with the fields of both checkers' reports."""
        return dict({"type": bench.DISABLED, "severity": severity, "layer": layer,
                     "description": "Item on a disabled copper layer (layer %s)" % layer,
                     "items": [{"uuid": u, "kind": kind, "kicad_unnamed": u in ("f1", "f2", "f3", "d")} for u in uuids]}, **more)

    def test_items_on_disabled_layers(self):
        # Compared whatever item they name: nothing here is in the scope.
        f = self.on_disabled
        kicad = {"violations": [f(["a"]), f(["b"]), f([]), f([]), f([], "In6.Cu")]}
        ours = {"violations": [f(["a"]), f(["c"]), f(["f1"], kind="property"), f(["f2"], kind="table_cell", severity="warning"),
                               f(["f3"], kind="fp_text", layer="In7.Cu")]}
        c = bench.compare_reports(kicad, ours, set())
        self.assertEqual((c["both"], c["missed"], c["extra"], c["severity_diff"]), (3, 2, 2, 1))
        self.assertEqual(c["by_type"][bench.DISABLED]["both"], 3)
        self.assertEqual(sorted(u for _, u in c["extra_items"]), [("c",), ("f3",)])
        self.assertEqual(sorted(u for _, u in c["missed_items"]), [("b",), ("not named by KiCad, on In6.Cu #1",)])
        for kind, name in (("property", "Reference"), ("property", "Value"), ("fp_text", "visible")):
            named = f([name], kind=kind)
            c = bench.compare_reports({"violations": [f([])]}, {"violations": [named]}, set())
            self.assertEqual((c["both"], c["missed"], c["extra"]), (0, 1, 1))
        # Only a kind that KiCad leaves without a name takes such a place, and each place once.
        c = bench.compare_reports({"violations": [f([])]}, {"violations": [f(["a"]), f(["f1"], kind="property"), f(["f2"], kind="property")]}, set())
        self.assertEqual((c["both"], c["missed"], c["extra"]), (1, 0, 2))
        # One that KiCad names is matched by name, also for those kinds.
        c = bench.compare_reports({"violations": [f([]), f(["v"])]}, {"violations": [f(["v"], kind="property"), f(["d"], kind="property")]}, set())
        self.assertEqual((c["both"], c["missed"], c["extra"]), (2, 0, 0))
        with self.assertRaisesRegex(RuntimeError, "not understood"):
            bench.disabled_keys({"violations": [f([], description="?")]}, {})
        self.assertEqual(bench.disabled_keys({}, {}), (set(), set(), {}, {}))
        self.assertEqual(bench.ledger(kicad, set())["total"], 0)

    def test_severities_and_limits(self):
        rep = {"violations": [{"type": "clearance", "severity": "warning", "items": [{"uuid": "b"}, {"uuid": "a"}]},
                              {"type": "x", "items": []}]}
        self.assertEqual(bench.severities(rep), {("clearance", ("a", "b")): "warning", ("x", ()): None})
        self.assertEqual(bench.severities({}), {})
        # KiCad reports a pair on each layer: an error wins over a warning in any order.
        layers = [{"type": "clearance", "severity": s, "items": [{"uuid": a}, {"uuid": b}]}
                  for s, a, b in (("warning", "a", "b"), ("error", "b", "a"), ("warning", "a", "b"))]
        for order in itertools.permutations(layers):
            self.assertEqual(bench.severities({"violations": list(order)}), {("clearance", ("a", "b")): "error"})
        # A different type for the same pair keeps its own severity.
        hole = dict(layers[0], type="hole_clearance")
        self.assertEqual(bench.severities({"violations": [layers[1], hole]}),
                         {("clearance", ("a", "b")): "error", ("hole_clearance", ("a", "b")): "warning"})
        drill = [{"type": "drill_out_of_range"}] * 199
        self.assertEqual(bench.kicad_capped({"violations": drill}), {"drill_out_of_range"})
        self.assertEqual(bench.kicad_capped({"violations": drill[:198]}), set())
        clr = [{"type": "clearance"}] * 499
        self.assertEqual(bench.kicad_capped({"violations": clr[:498]}), set())
        self.assertEqual(bench.kicad_capped({"violations": clr}), {"clearance"})

    def test_graphic_shorts_after_both_clearance_limits(self):
        def short(a, b):
            return {"type": "shorting_items", "severity": "error",
                    "items": [{"kind": a, "uuid": a + "1"}, {"kind": b, "uuid": b + "2"}]}

        graphics = [short("pad", "graphic"), short("graphic", "graphic")]
        others = [short("pad", "pad")] + [short("graphic", k) for k in ("track", "via", "arc")]
        for nc, nh in ((499, 199), (498, 199), (499, 198), (498, 198)):
            with self.subTest(clearance=nc, hole_clearance=nh):
                limits = [{"type": "clearance", "items": [{"uuid": "outside"}]}] * nc
                limits += [{"type": "hole_clearance", "items": [{"uuid": "outside"}]}] * nh
                result = bench.compare_reports({"violations": limits}, {"violations": graphics + others}, set())
                skipped = nc == 499 and nh == 199
                self.assertEqual(result["capped"], 2 if skipped else 0)
                self.assertEqual(result["missed"], 0)
                expected = others if skipped else graphics + others
                self.assertEqual(result["extra_items"], sorted(("shorting_items", bench.finding_uuids(v)) for v in expected))
    def test_box_clearance_requires_exact_contact_after_199_shorts(self):
        # The two items and the contact from box210, KiCad 10.0.9.
        a = "bf7dacf2-9953-598e-94b5-425d6e1f4a91"
        b = "cdad645c-735f-525e-9ad0-c70651c5fb3b"
        board = (f'(kicad_pcb (layers (0 "F.Cu" signal)) (net 1 "probe") '
                 f'(gr_text_box "I" (start 23 103) (end 27 107) (layer "F.Cu") (uuid "{a}") '
                 f'(effects (font (size 1.5 1.5) (thickness 0.2)))) '
                 f'(segment (start 24 105) (end 26 105) (width 0.1) (layer "F.Cu") (net 1) (uuid "{b}")))')
        kt = {"uuid": b, "description": "Track [probe] on F.Cu, length 2.0000 mm", "pos": {"x": 24, "y": 105}}
        kb = {"uuid": a, "description": "PCB text box 'I' on F.Cu", "pos": {"x": 23, "y": 103}}
        clearance = {"type": "clearance", "severity": "error", "items": [kb, kt],
                     "description": "Clearance violation ( clearance 0.2000 mm; actual 0.0000 mm)"}
        track = {"uuid": b, "kind": "track", "layer": "F.Cu", "net": "probe"}
        text = {"uuid": a, "kind": "text", "layer": "F.Cu", "net": ""}
        short = {"type": "shorting_items", "severity": "error", "items": [track, text], "rule": "",
                 "required": 0.2, "actual": 0, "gap": -0.15, "layer": "F.Cu", "pos": [24.999999, 105]}
        base = [{"type": "shorting_items", "severity": "error", "items": [{"uuid": str(i)}, {"uuid": b}]}
                for i in range(199)]
        scope = {a, b} | {str(i) for i in range(199)}

        # KiCad 10.0.9 on the point at the nearest part of this track.
        witness = dict(kt, description="Track [probe] on F.Cu, length 0.0000 mm",
                       pos={"x": 24.999999, "y": 105})
        hit = {"type": "shorting_items", "severity": "error", "items": [witness, kb]}
        box = bench.box_contact_index(board)[0][a]

        def check(k=clearance, h=short, pcb=board, refs=base, contacts=base, rows=(hit,), expected=box):
            def probe(data):
                self.assertEqual([s for s in data.splitlines() if s.lstrip().startswith("#")],
                                 [s for s in pcb.splitlines() if s.lstrip().startswith("#")])
                items, _ = bench.box_contact_index(data)
                # The saved control proves only the unmodified box.
                return rows if items[a] == expected else []

            return bench.compare_reports({"violations": refs + [k]}, {"violations": contacts + [h]},
                                         scope, board_text=pcb, check_boxes=probe if rows is not None else None)

        c = check()
        self.assertEqual((c["both"], c["capped"], c["missed"], c["extra"]), (199, 1, 0, 0))
        self.assertEqual(c["clearances_after_short_limit"], [(a, b)])
        # A JSON gap of -0.000002 mm becomes -2e-06 when Python reads it.
        tiny = dict(short, gap=-2e-6, pos=[24.999999, 105.074999])
        self.assertEqual(check(h=tiny)["clearances_after_short_limit"], [(a, b)])
        self.assertEqual(check(h=tiny, rows=[])["missed"], 1)
        for gap in (-2.1e-6, -1e-7, 2e-6, -1e-5, float("-inf"), -2147.483648):
            self.assertEqual(check(h=dict(tiny, gap=gap))["missed"], 1, gap)
        for comment in ("# harmless", "# )", "# (", '# stray "', "# (segment", '\t# (uuid hidden)'):
            source = comment + "\n" + board.replace("(segment", "\n" + comment + "\n(segment") + "\n# end"
            self.assertEqual(check(pcb=source)["clearances_after_short_limit"], [(a, b)])
            self.assertEqual(bench.checked_uuids(source), {a, b})
        wrapped = dict(kb, description="PCB text box ' I I\nI' on F.Cu")
        text_board = board.replace('"I"', '" I I I "')
        self.assertEqual(check(dict(clearance, items=[kt, wrapped]), pcb=text_board,
                               rows=[dict(hit, items=[wrapped, witness])],
                               expected=bench.box_contact_index(text_board)[0][a])["missed"], 0)
        # A clearance report gives only the origin of the box. Require a
        # second short with the original box and the projected track point.
        for rows in (None, [], [hit, hit], [dict(hit, type="clearance")], [dict(hit, excluded=True)],
                     [dict(hit, severity="warning")], [dict(hit, items=[kt, kb])]):
            self.assertEqual(check(rows=rows)["missed"], 1, rows)
        self.assertEqual(check(h=dict(short, pos=[24.01, 105]))["missed"], 1)
        self.assertEqual(check(k=dict(clearance, excluded=True))["missed"], 1)
        self.assertEqual(check(h=dict(short, excluded=True))["missed"], 1)
        self.assertEqual(check(refs=[dict(base[0], excluded=True)] + base[1:])["missed"], 1)
        self.assertEqual(check(contacts=[dict(base[0], excluded=True)] + base[1:])["missed"], 1)
        self.assertEqual(bench.confirmed_box_contacts(board, {(a, b): (b,), ("other", b): (b,)},
                                                      lambda _: self.fail("ambiguous track")), set())
        moved = board.replace("(start 23 103)", "(start 523 103)").replace("(end 27 107)", "(end 527 107)")
        self.assertEqual(check(pcb=moved, k=dict(clearance, items=[kt, dict(kb, pos={"x": 523, "y": 103})]))["missed"], 1)
        for old, new in [("(end 27 107)", "(end 127 107)"), ("(end 27 107)", "(end 23.1 103.1)"),
                         ("(effects", "(margins 3 0 0 0) (effects"), ("(font", "(justify left) (font")]:
            self.assertEqual(check(pcb=board.replace(old, new))["missed"], 1, new)
        self.assertEqual(check(refs=base[:-1])["missed"], 1)
        self.assertEqual(check(refs=base + base[:1])["missed"], 1)
        self.assertEqual(check(contacts=base[:-1])["missed"], 2)
        self.assertEqual(check(contacts=base + base[:1])["missed"], 1)
        self.assertEqual(check(contacts=base + [short])["missed"], 1)
        self.assertEqual(check(refs=base + [clearance])["missed"], 1)
        changed = [dict(base[0], severity="warning")] + base[1:]
        self.assertEqual(check(refs=changed)["missed"], 1)
        for old, new in [('(net 1 "probe")', '(net 1 "other")'), ('(net 1)', '(net 2)'),
                         ('(net 1)', '(net 1) (net 2)'), ('(net 1)', '(net 1) (layer "B.Cu")'),
                         ('(net 1 "probe")', '(net 1 "probe") (net 2 "probe")'), ('(segment', '(arc'),
                         ('(gr_text_box', '(fp_text_box'), ('(gr_text_box', '(gr_text'),
                         ('"I"', '"X"'), ('(font', '(font (face "FreeMono")'), ('(width 0.1)', '(width 0.2)'),
                         ('(start 24', '(start 23'), ('(end 26 105)', '(end 25 105)'),
                         ('(end 26 105)', '(end 26 104)'), ('(start 23', '(start 27'),
                         ('(start 23', '(angle 90) (start 23'), ('(thickness 0.2)', '(thickness 0.4)'),
                         ('(layer "F.Cu")', '(layer "B.Cu")'), ('signal', 'signal "Top"'),
                         ('(effects', f'(uuid "{a}") (effects'), ('(effects', f'(tstamp "{b}") (effects'),
                         ('(layers', f'(foo (uuid "{a}")) (layers')]:
            self.assertEqual(check(pcb=board.replace(old, new))["missed"], 1, (old, new))
        for old, new in [("0.2000", "0.2001"), ("0.2000", "0.0000"), ("0.0000", "1.000e-06"),
                         ("( clearance", "(rule 'other' clearance"), ("( clearance", "(netclass X clearance")]:
            self.assertEqual(check(dict(clearance, description=clearance["description"].replace(old, new)))["missed"], 1)
        for ka, ktr in [(dict(kb, description="PCB text box 'X' on F.Cu"), kt),
                        (dict(kb, pos={"x": 23.1, "y": 103}), kt), (kb, dict(kt, pos={})),
                        (kb, dict(kt, description=kt["description"].replace("probe", "other"))),
                        (kb, dict(kt, description=kt["description"].replace("F.Cu", "B.Cu")))]:
            self.assertEqual(check(dict(clearance, items=[ka, ktr]))["missed"], 1)
        for change in (dict(items=[text, dict(track, kind="via")]), dict(items=[track, dict(text, net="x")]),
                       dict(items=[track, dict(text, layer="B.Cu")]), dict(items=[text, dict(track, net="x")]),
                       dict(pos=[20, 105]), dict(pos=[25, 105.1]), dict(gap=-0.151), dict(gap=0.000001),
                       dict(actual=0.000001), dict(required=0.21), dict(rule="x"), dict(layer="B.Cu"),
                       dict(severity="warning"), dict(pos=None)):
            self.assertEqual(check(h=dict(short, **change))["missed"], 1, change)

    def test_clearances_after_short_limit(self):
        shorts = [{"type": "shorting_items", "severity": "error", "items": [{"uuid": str(i)}, {"uuid": "b"}]}
                  for i in range(199)]
        scope = {str(i) for i in range(199)} | {"a", "b", "other"}
        pads = [{"uuid": u, "net": net, "kind": "pad", "layer": "F.Cu"} for u, net in (("a", "A"), ("b", "B"))]
        short = {"type": "shorting_items", "severity": "error", "items": pads, "gap": -0.5,
                 "actual": 0.0, "layer": "F.Cu", "required": 0.2}
        gap = {"type": "clearance", "severity": "error",
               "items": [{"uuid": "b", "description": "Pad 1 [B] of B1 on F.Cu"},
                         {"uuid": "a", "description": "Pad 1 [A] of A1 on F.Cu"}],
               "description": "Clearance violation ( clearance 0.2000 mm; actual 0.0000 mm)"}

        board = ('(kicad_pcb (footprint "A" (property "Reference" "A1") (pad "1" smd circle (uuid a)))'
                 ' (module "B" (fp_text reference "B1") (pad "1" smd circle (uuid b))))')

        def check(extra, contacts, base=shorts, text=board):
            return bench.compare_reports({"violations": base + extra}, {"violations": base + contacts},
                                         scope, board_text=text)

        c = check([gap], [short])
        self.assertEqual((c["both"], c["capped"], c["missed"], c["extra"]), (199, 1, 0, 0))
        self.assertEqual(c["clearances_after_short_limit"], [("a", "b")])
        self.assertIn("after its short limit", bench.table([{"board": "b", "hyperdrc_s": 0.1, "compare": c}]))
        self.assertEqual(check([gap], [short], shorts[:198])["missed"], 1)
        self.assertEqual(check([gap], [short], shorts[:198] + shorts[:1])["missed"], 1)
        self.assertEqual(check([gap], [])["missed"], 1)
        self.assertEqual(check([gap, gap], [short])["missed"], 1)
        self.assertEqual(check([gap], [short, dict(short, gap=0)])["missed"], 1)

        def pad_description(text):
            return dict(gap, items=[gap["items"][0], {"uuid": "a", "description": text}])

        for number in ("", "IO[0]", "IO [0]"):
            contact = pad_description(("Pad " + number).rstrip() + " [A] of A1 on F.Cu")
            text = board.replace('"1"', '"' + number + '"', 1)
            self.assertEqual(check([contact], [dict(short, gap=0)], text=text)["missed"], 0)
            self.assertEqual(check([contact], [short])["missed"], 1)
        renamed = board.replace("(kicad_pcb", '(kicad_pcb (layers (0 "F.Cu" signal "TopCopper"))')
        labelled = dict(gap, items=[dict(i, description=i["description"].replace("F.Cu", "TopCopper"))
                                    for i in gap["items"]])
        self.assertEqual(check([labelled], [short], text=renamed)["missed"], 0)
        self.assertEqual(check([gap], [short], text=renamed)["missed"], 1)
        self.assertEqual(check([labelled], [short])["missed"], 1)
        impostor = dict(short, items=[dict(pads[0], net="0]{space}[A"), pads[1]])
        self.assertEqual(check([contact], [impostor], text=board.replace('"1"', '"IO"', 1))["missed"], 1)
        for text in (None, board.replace("A1", "X1"), board.replace('"Reference"', '"Value"'),
                     board.replace("(uuid a)", "(uuid b)"), board.replace("(uuid a)", "(uuid a) (tstamp b)"),
                     board.replace("smd", "np_thru_hole")):
            self.assertEqual(check([gap], [short], text=text)["missed"], 1)
        self.assertEqual(bench.display_net("A{slash}B{unknown}${slash}~{C{space}D}"), "A/B{unknown}${slash}~{C D}")
        escaped = dict(short, items=[dict(pads[0], net="A{slash}B"), pads[1]])
        self.assertEqual(check([pad_description("Pad 1 [A/B] of A1 on F.Cu")], [escaped])["missed"], 0)
        bracket = dict(short, items=[dict(pads[0], net="C{space}[A"), pads[1]])
        unusual = pad_description("Pad 1 [C [A] of A1 on F.Cu")
        self.assertEqual(check([unusual], [bracket])["missed"], 0)
        self.assertEqual(check([unusual], [short])["missed"], 1)
        tiny = dict(gap, description=gap["description"].replace("0.2000", "1.000e-05"))
        self.assertEqual(check([tiny], [dict(short, required=1e-5)])["missed"], 0)
        self.assertEqual(check([tiny], [dict(short, required=4e-5)])["missed"], 1)
        for value, missed in ((0.19995, 0), (0.20005, 0), (0.199949, 1), (0.200051, 1)):
            self.assertEqual(check([gap], [dict(short, required=value)])["missed"], missed)
        pth = dict(short, items=[dict(pads[0], layer="F.Cu-B.Cu"), pads[1]])
        self.assertEqual(check([pad_description("PTH pad 1 [A] of A1")], [pth],
                               text=board.replace("smd", "thru_hole", 1))["missed"], 0)
        for bad in (dict(gap, severity="warning"), dict(gap, description="actual 0.0000 mm)"),
                    dict(gap, description="unknown; actual 0.0000 mm)"),
                    dict(gap, description=gap["description"].replace("0.2000", "0.0000")),
                    dict(gap, description=gap["description"].replace("0.2000", "0.3000")),
                    dict(gap, description=gap["description"].replace("0.2000", "0.2")),
                    dict(gap, description=gap["description"].replace("0.2000", "1.000e+9999999")),
                    pad_description("Pad 1 [A] of X [C] of A1 on F.Cu"),
                    pad_description("Pad 1 [C] of X [A] of A1 on F.Cu"),
                    pad_description("Pad 1 [A] of A1 on B.Cu"), pad_description("PTH pad 1 [A] of A1"),
                    dict(gap, description=gap["description"].replace("0.0000", "1.000e-06")),
                    dict(gap, items=[gap["items"][0], {"uuid": "a", "description": "Track [A] on F.Cu"}]),
                    dict(gap, items=[gap["items"][0], {"uuid": "a", "description": "Pad 1 [C] of [A]"}]),
                    dict(gap, items=[gap["items"][0], {"uuid": "a", "description": "Pad 1 [C]"}])):
            self.assertEqual(check([bad], [short])["missed"], 1)
            self.assertEqual(check([gap, bad], [short])["missed"], 1)
        for bad in (dict(short, gap=0.000001), dict(short, actual=0.1), dict(short, required=0),
                    dict(short, layer="B.Cu"), dict(short, layer=""),
                    dict(short, items=[pads[0], dict(pads[1], kind="track")]),
                    dict(short, items=[pads[0], dict(pads[1], uuid="other")]),
                    dict(short, items=[pads[0], dict(pads[1], net="A")])):
            self.assertEqual(check([gap], [bad])["missed"], 1)

    def test_parity_keys(self):
        one = ("net_conflict", ("p1",), "Pad net", "warning")
        self.assertEqual(bench.parity_keys([one, one, one[:3] + (None,)]), {
            ("net_conflict", ("p1", "Pad net")): None, ("net_conflict", ("p1", "Pad net #2")): "warning",
            ("net_conflict", ("p1", "Pad net #3")): "warning"})
        many = [{"type": "net_conflict", "items": []}] * 199
        self.assertEqual(bench.kicad_capped({"violations": [], "schematic_parity": many}), {"net_conflict"})
        self.assertEqual(bench.kicad_capped({"violations": None, "schematic_parity": many[1:]}), set())

    def test_creepage_board_boxes(self):
        board = """(kicad_pcb (segment (uuid tr))
            (gr_text_box "[V]" (start 17 11) (end 23 15) (stroke (width 0.2)) (layer F.Cu) (uuid box))
            (gr_text "I" (layer F.Cu) (uuid plain))
            (gr_text_box "I" (start 1 2) (end 3 4) (layer F.Cu) (uuid glyph)
              (effects (font (face "FreeMono"))) (render_cache "I" 0 (polygon (pts (xy 1 2) (xy 2 2) (xy 1 3))))))"""
        scope = bench.checked_uuids(board)
        self.assertTrue(bench.items_in_scope(scope, "creepage", ["tr", "glyph"]))
        self.assertFalse(bench.items_in_scope(scope, "creepage", ["tr", "plain"]))
        self.assertTrue(bench.items_in_scope(scope, "clearance", ["tr", "box"]))
        report = {"violations": [{"type": "creepage", "severity": "error",
                  "description": "Creepage violation (rule 'all' creepage 3.0000 mm; actual 0.8000 mm)",
                  "items": [{"uuid": "tr", "description": "Track [BOX] on F.Cu"},
                            {"uuid": "box", "description": "PCB text box '[V]' on F.Cu"}]}]}
        self.assertEqual(bench.kicad_creepage(report, scope), [(("<no net>", "BOX"), "all", 0.8, "error")])

    def test_creepage_records(self):
        kicad = {"violations": [
            {"type": "creepage", "severity": "error",
             "description": "Creepage violation (rule 'hv' creepage 6.0000 mm; actual 4.8000 mm)",
             "items": [{"uuid": "t1", "description": "Track [LV] on F.Cu, length 10.0000 mm"},
                       {"uuid": "p1", "description": "Pad 1 [HV] of P1 on F.Cu"}]},
            {"type": "creepage", "severity": "error",                  # an item out of scope
             "description": "Creepage violation (rule 'hv' creepage 6.0000 mm; actual 1.0000 mm)",
             "items": [{"uuid": "t1", "description": "Track [LV] on F.Cu"}, {"uuid": "x", "description": "Text"}]},
            {"type": "creepage", "severity": "error",                  # a tiny distance, as KiCad writes it
             "description": "Creepage violation (rule 'hv' creepage 6.0000 mm; actual 1.000e-06 mm)",
             "items": [{"uuid": "t1", "description": "Track [LV] on F.Cu"}, {"uuid": "p1", "description": "Pad 1 [HV2] of P1 on F.Cu"}]},
            {"type": "creepage", "severity": "warning",
             "description": "Creepage violation (rule 'w' creepage 6.0000 mm; actual 3.0000 mm)",
             "items": [{"uuid": "t1", "description": "Track [<no net>] on F.Cu"}, {"uuid": "p1", "description": "Pad 1 [DATA[0]/EN] of P[1] on F.Cu"}]},
            {"type": "creepage", "severity": "error",                  # an unplated pad: no net, none named
             "description": "Creepage violation (rule 'hv' creepage 6.0000 mm; actual 0.0006 mm)",
             "items": [{"uuid": "t1", "description": "Track [HV2] on F.Cu"}, {"uuid": "p1", "description": "NPTH pad of P38"}]},
            {"type": "clearance", "items": [{"uuid": "t1"}]}]}
        scope = {"t1", "p1"}
        self.assertEqual(bench.kicad_creepage(kicad, scope), [
            (("HV", "LV"), "hv", 4.8, "error"), (("HV2", "LV"), "hv", 1e-06, "error"), (("<no net>", "DATA[0]/EN"), "w", 3.0, "warning"),
            (("<no net>", "HV2"), "hv", 0.0006, "error")])
        # a creepage finding that can't be read is an error, not a finding left out
        unreadable = {"violations": [{"type": "creepage", "description": "Creepage violation", "items": [{"uuid": "t1"}, {"uuid": "p1"}]}]}
        with self.assertRaises(RuntimeError) as e:
            bench.kicad_creepage(unreadable, scope)
        self.assertIn("not understood", str(e.exception))
        self.assertEqual(bench.kicad_creepage(unreadable, {"other"}), [])    # out of scope: not looked at
        # creepage is never matched by uuid
        self.assertEqual(bench.kicad_findings(kicad, scope), {("clearance", ("t1",))})
        ours = {"violations": [
            {"type": "creepage", "rule": "hv", "actual": 4.8004, "severity": "error",
             "items": [{"uuid": "t9", "net": "HV"}, {"uuid": "t8", "net": "LV"}]},
            {"type": "creepage", "rule": "hv", "actual": 2.0, "severity": "error",
             "items": [{"uuid": "t9", "net": "HV"}, {"uuid": "t7", "net": ""}]}]}
        self.assertEqual(bench.hyperdrc_creepage(ours), [(("HV", "LV"), "hv", 4.8004, "error"),
                                                         (("<no net>", "HV"), "hv", 2.0, "error")])
        self.assertEqual(bench.hyperdrc_findings(ours), set())

    def test_creepage_nets(self):
        self.assertEqual(bench.creepage_net("Track [DATA[0]/EN] on F.Cu [top]"), "DATA[0]/EN")
        self.assertEqual(bench.creepage_net("Track [DATA[0] on bus] on F.Cu"), "DATA[0] on bus")
        self.assertEqual(bench.creepage_net("Zone 'GND [1]' [BUS[2]] on F.Cu, priority 1"), "BUS[2]")
        self.assertEqual(bench.creepage_net("PTH pad [1] [BUS[2]] of U[3]"), "BUS[2]")
        self.assertEqual(bench.creepage_net("NPTH pad of H[1]"), bench.NO_NET)
        with self.assertRaisesRegex(RuntimeError, "net not understood"):
            bench.creepage_net("Pad")
        for items in ([], [{"uuid": "a"}], [{"uuid": "a"}, {}]):
            with self.assertRaisesRegex(RuntimeError, "witnesses"):
                bench.kicad_creepage({"violations": [{"type": "creepage", "items": items}]}, {"a", "b"})

        for items in ([], [{"net": "A"}, {}], [{"net": None}, {"net": "B"}]):
            with self.assertRaisesRegex(ValueError, "HyperDRC creepage nets"):
                bench.hyperdrc_creepage({"violations": [{"type": "creepage", "items": items}]})

    def test_creepage_keys_tie_aware(self):
        k = [(("A", "B"), "r", 4.8, "error"), (("A", "B"), "r", 5.0, "error"), (("A", "C"), "r", 1.0, "warning")]
        o = [(("A", "B"), "r", 5.0004, "error"), (("A", "B"), "r", 4.8, "warning"), (("A", "C"), "r", 1.5, "warning"),
             (("A", "C"), "x", 1.0, "warning")]
        kk, ok, ks, os_ = bench.creepage_keys(k, o)
        both, missed, extra = kk & ok, kk - ok, ok - kk
        self.assertEqual(len(both), 2)            # A-B: 4.8 with 4.8, 5.0 with 5.0004
        self.assertEqual(len(missed), 1)          # A-C 1.0 under rule r: ours is 1.5
        self.assertEqual(len(extra), 2)           # A-C 1.5 (r), and 1.0 under another rule
        sev = {key for key in both if ks[key] != os_[key]}
        self.assertEqual(len(sev), 1)             # 4.8: error against warning
        # nearest first: one KiCad distance between two of ours takes the closer
        kk, ok, _, _ = bench.creepage_keys([(("A", "B"), "r", 1.0, None)], [(("A", "B"), "r", 1.0009, None),
                                                                           (("A", "B"), "r", 1.0002, None)])
        self.assertEqual(len(kk & ok), 1)
        self.assertIn(("creepage", ("A", "B", "r", "hyperdrc 1.0009")), ok - kk)
        self.assertEqual(bench.creepage_keys([], []), (set(), set(), {}, {}))
        # as many as can be paired are: in order, not nearest first (which would pair 1.0010
        # with 1.0015, or 1.0000 with 1.0001, and strand one on each side)
        for k, o in (([1.001, 1.0022], [1.0001, 1.0015]), ([1.0, 1.001], [0.9992, 1.0001])):
            kk, ok, _, _ = bench.creepage_keys([(("A", "B"), "r", d, None) for d in k], [(("A", "B"), "r", d, None) for d in o])
            self.assertEqual((len(kk & ok), len(kk - ok), len(ok - kk)), (2, 0, 0), (k, o))
        # one of ours below every KiCad distance, one of KiCad's above ours
        kk, ok, _, _ = bench.creepage_keys([(("A", "B"), "r", d, None) for d in (2.0, 3.0, 9.0)],
                                           [(("A", "B"), "r", d, None) for d in (1.0, 2.0005, 3.0)])
        self.assertEqual((len(kk & ok), len(kk - ok), len(ok - kk)), (2, 1, 1))
        # equal distances are findings of their own: two missed are two, a pair is one of them
        two = [(("A", "B"), "r", 4.8, "error"), (("A", "B"), "r", 4.8, "warning")]
        kk, ok, ks, _ = bench.creepage_keys(two, [])
        self.assertEqual((len(kk), len(ok)), (2, 0))
        self.assertEqual(sorted(ks.values()), ["error", "warning"])
        kk, ok, _, _ = bench.creepage_keys([], two)
        self.assertEqual((len(kk), len(ok)), (0, 2))
        kk, ok, ks, os_ = bench.creepage_keys(two, [(("A", "B"), "r", 4.8, "error")])
        self.assertEqual((len(kk & ok), len(kk - ok), len(ok - kk)), (1, 1, 0))
        kk, ok, _, _ = bench.creepage_keys(two, two)
        self.assertEqual((len(kk & ok), len(kk - ok), len(ok - kk)), (2, 0, 0))

    def test_creepage_distance_tolerance(self):
        # KiCad's model also reproduces the small, nonzero distances on overlapping pads.
        for ref, actual, matches in [(0.0315, 0, False), (4.8, 0, False), (0, 0.001, True),
                                     (4.8, 4.801, True), (4.8, 4.801001, False)]:
            for a, b in ((ref, actual), (actual, ref)):
                with self.subTest(a=a, b=b):
                    kk, ok, _, _ = bench.creepage_keys([(("A", "B"), "r", a, "error")],
                                                       [(("A", "B"), "r", b, "error")])
                    self.assertEqual((len(kk & ok), len(kk - ok), len(ok - kk)),
                                     (1, 0, 0) if matches else (0, 1, 1))
        for bad in (-1, float("nan"), float("inf")):
            with self.assertRaisesRegex(ValueError, "invalid creepage distance"):
                bench.creepage_keys([], [(("A", "B"), "r", bad, "error")])
        # One zero on each side matches once. The other zero cannot hide the longer path.
        kk, ok, _, _ = bench.creepage_keys([(("A", "B"), "r", 0.0, None), (("A", "B"), "r", 0.3, None)],
                                           [(("A", "B"), "r", 0.0, None), (("A", "B"), "r", 0.0, None)])
        self.assertEqual((len(kk & ok), len(kk - ok), len(ok - kk)), (1, 1, 1))

    def test_compare_reports_creepage(self):
        kicad = {"violations": [{"type": "creepage", "severity": "error",
                                 "description": "Creepage violation (rule 'hv' creepage 6.0000 mm; actual 4.8000 mm)",
                                 "items": [{"uuid": "a", "description": "Track [DATA[0]/EN]"}, {"uuid": "b", "description": "Track [LV]"}]}]}
        ours = {"violations": [{"type": "creepage", "rule": "hv", "actual": 4.8, "severity": "error",
                                "items": [{"uuid": "c", "net": "DATA[0]{slash}EN"}, {"uuid": "b", "net": "LV"}]}]}
        c = bench.compare_reports(kicad, ours, {"a", "b", "c"})
        self.assertEqual((c["both"], c["missed"], c["extra"], c["severity_diff"]), (1, 0, 0, 0))
        self.assertEqual(c["by_type"]["creepage"]["both"], 1)
        # KiCad didn't check creepage (--no-creepage): ours are counted apart, not extra
        c = bench.compare_reports({"violations": []}, ours, {"a", "b", "c"}, creepage=False)
        self.assertEqual((c["both"], c["extra"], c["creepage_unchecked"]), (0, 0, 1))
        self.assertIn("creepage", bench.TYPES)

    def test_assertions_are_matched_by_rule_and_item(self):
        def kicad(rule, *uuids, severity="error"):
            return {"type": "assertion_failure", "severity": severity, "description": "Assertion failure (rule '%s')" % rule,
                    "items": [{"uuid": u} for u in uuids]}

        def ours(rule, uuid, severity="error"):
            return {"type": "assertion_failure", "severity": severity, "rule": rule, "items": [{"uuid": uuid}]}
        self.assertIn("assertion_failure", bench.TYPES)
        scope = {"a", "b"}
        # One item failing two rules, and two rules of one name; text (not in scope) and a hidden
        # field (no items) are for the ledger.
        k = {"violations": [kicad("r1", "a"), kicad("it's (2)", "a", severity="warning"), kicad("r1", "b"), kicad("r1", "b"),
                            kicad("r1", "text"), kicad("r1")]}
        o = {"violations": [ours("r1", "b"), ours("r1", "b"), ours("it's (2)", "a"), ours("r1", "a")]}
        c = bench.compare_reports(k, o, scope)
        self.assertEqual((c["both"], c["missed"], c["extra"], c["severity_diff"]), (4, 0, 0, 1))
        self.assertEqual(c["severity_diff_items"], [["assertion_failure", ["a", "rule it's (2)"], "warning", "error"]])
        self.assertEqual(bench.ledger(k, scope)["by_type"], {"assertion_failure": {"error": 2}})
        # The same item under another rule isn't the same finding, nor is once the same as twice.
        c = bench.compare_reports({"violations": [kicad("r1", "a"), kicad("r2", "b"), kicad("r2", "b")]},
                                  {"violations": [ours("r3", "a"), ours("r2", "b")]}, scope)
        self.assertEqual((c["both"], c["missed"], c["extra"]), (1, 2, 1))
        # A finding that can't be read must not drop out of the comparison; out of scope it may.
        bad = {"violations": [{"type": "assertion_failure", "description": "?", "items": [{"uuid": "a"}]}]}
        with self.assertRaises(RuntimeError):
            bench.compare_reports(bad, {}, scope)
        self.assertEqual(bench.compare_reports(bad, {}, set())["missed"], 0)

    def test_unconfirmed_exclusions_keep_rule_message_and_occurrence(self):
        for kind in ("assertion_failure", "padstack_invalid"):
            def finding(name):
                fields = (dict(rule=name, description="Assertion failure (rule '%s')" % name)
                          if kind == "assertion_failure" else dict(message="(%s)" % name, description="Invalid (%s)" % name))
                return dict(type=kind, severity="error", items=[dict(uuid="a")], **fields)

            first, other = finding("first"), finding("other")
            theirs = {"violations": [first, other, dict(first, excluded=True)]}

            def compare(index):
                ours = [first.copy(), other.copy(), first.copy()]
                ours[index]["exclusion_unconfirmed"] = True
                c = bench.compare_reports(theirs, {"violations": ours}, {"a"})
                self.assertEqual((c["both"], c["missed"], c["extra"]), (3, 0, 0))
                return c["severity_diff"], c["exclusion_unconfirmed"]

            self.assertEqual(compare(2), (0, 1))
            self.assertEqual(compare(0), (1, 0))
            self.assertEqual(compare(1), (1, 0))

    def test_compare_reports_bored_ends(self):
        # A track with several bored ends is one finding: hyperdrc names every via and pad, KiCad
        # one of them, not always the same.
        kind = "track_on_post_machined_layer"

        def report(*items):
            return {"violations": [{"type": kind, "severity": "error", "items": [{"uuid": u} for u in items]}]}
        scope = {"t", "u", "v1", "v2", "v3"}

        def counts(theirs, ours):
            c = bench.compare_reports(theirs, ours, scope)
            return c["both"], c["missed"], c["extra"]
        self.assertEqual(counts(report("t", "v1"), report("t", "v1", "v2")), (1, 0, 0))
        self.assertEqual(counts(report("v2", "t"), report("t", "v1", "v2")), (1, 0, 0))
        self.assertEqual(counts(report("t", "v1"), report("t", "v1")), (1, 0, 0))
        self.assertEqual(counts(report("t", "v3"), report("t", "v1", "v2")), (0, 1, 1))   # an item we don't name
        self.assertEqual(counts(report("u", "v1"), report("t", "v1", "v2")), (0, 1, 1))   # another track
        self.assertEqual(counts({"violations": []}, report("t", "v1", "v2")), (0, 0, 1))
        twice = {"violations": report("t", "v1")["violations"] + report("t", "v2")["violations"]}
        self.assertEqual(counts(twice, report("t", "v1", "v2")), (0, 2, 1))               # KiCad gives one per track
        ours = report("t", "v1", "v2")
        bench.name_kicads_end(report("t", "v1"), ours)
        self.assertEqual(len(ours["violations"][0]["items"]), 3)                          # the report isn't changed
        self.assertIn(kind, bench.TYPES)
        self.assertIn(kind, bench.PAIR_TYPES)

    def test_track_off_the_centre_of_two_vias(self):
        def rep(*found):
            return {"violations": [{"type": "track_not_centered_on_via", "severity": s,
                                    "items": [{"uuid": t}, {"uuid": v}]} for t, v, s in found]}
        scope = {"t1", "t2", "t3", "v1", "v2"}
        # the same track, a different via: one finding, and its severities are still compared
        c = bench.compare_reports(rep(("t1", "v2", "error"), ("t2", "v1", "error")),
                                  rep(("t1", "v1", "warning"), ("t2", "v1", "error")), scope)
        self.assertEqual((c["both"], c["missed"], c["extra"], c["other_via"], c["severity_diff"]), (2, 0, 0, 1, 1))
        # different tracks at the same via are different findings
        c = bench.compare_reports(rep(("t1", "v1", "error")), rep(("t2", "v1", "error")), scope)
        self.assertEqual((c["both"], c["missed"], c["extra"], c["other_via"]), (0, 1, 1, 0))
        # other types keep the exact match
        clr = [{"violations": [{"type": "clearance", "items": [{"uuid": "t1"}, {"uuid": v}]}]} for v in ("v1", "v2")]
        c = bench.compare_reports(clr[0], clr[1], scope)
        self.assertEqual((c["both"], c["missed"], c["extra"], c["other_via"]), (0, 1, 1, 0))
        # A missing/out-of-scope via UUID must not match as an alternate witness
        bogus = "00000000-0000-0000-0000-000000000000"
        c = bench.compare_reports(rep(("t1", "v1", "error")), rep(("t1", bogus, "error")), scope)
        self.assertEqual((c["both"], c["missed"], c["extra"], c["other_via"]), (0, 1, 1, 0))
        # With board geometry from via_centre.kicad_pcb, only eligible off-centre vias can tie-match
        with open(os.path.join(ROOT, "tests", "kicad", "via_centre.kicad_pcb"), encoding="utf-8") as f:
            vc_text = f.read()
        vc_scope = bench.checked_uuids(vc_text)
        # Track at (40.1, 10)-(44.9, 10) is off-centre on two vias at (40, 10) and (45, 10);
        # track at (0.1, 0)-(4, 0) is off-centre on one via at (0, 0); via at (20, 10) is far away.
        two_track = [u for u, ((ax, ay), (bx, by), _, _) in vc_scope.track_geom.items()
                     if (ax, ay) == (40100000, 10000000) and (bx, by) == (44900000, 10000000)][0]
        via_40 = [u for u, (at, _, _, _) in vc_scope.via_geom.items() if at == (40000000, 10000000)][0]
        via_45 = [u for u, (at, _, _, _) in vc_scope.via_geom.items() if at == (45000000, 10000000)][0]
        via_far = [u for u, (at, _, _, _) in vc_scope.via_geom.items() if at == (20000000, 10000000)][0]
        via_blind = [u for u, (at, _, layers, _) in vc_scope.via_geom.items() if layers == ("F.Cu", "In1.Cu")][0]
        # Eligible alternate off-centre via on the same track matches with other_via=1
        c = bench.compare_reports(rep((two_track, via_40, "error")), rep((two_track, via_45, "error")), vc_scope)
        self.assertEqual((c["both"], c["missed"], c["extra"], c["other_via"]), (1, 0, 0, 1))
        # Missing UUID, unrelated far via, wrong-layer via, or a track UUID are all rejected
        for bad_via in (bogus, via_far, via_blind, two_track):
            c = bench.compare_reports(rep((two_track, via_40, "error")), rep((two_track, bad_via, "error")), vc_scope)
            self.assertEqual((c["both"], c["missed"], c["extra"], c["other_via"]), (0, 1, 1, 0), bad_via)
        # Track centered on a via cannot tie-match to that via
        centered_track = [u for u, ((ax, ay), (bx, by), _, _) in vc_scope.track_geom.items()
                          if (ax, ay) == (0, 10000000) and (bx, by) == (0, 14000000)][0]
        via_0_10 = [u for u, (at, _, _, _) in vc_scope.via_geom.items() if at == (0, 10000000)][0]
        c = bench.compare_reports(rep((centered_track, via_40, "error")), rep((centered_track, via_0_10, "error")), vc_scope)
        self.assertEqual((c["both"], c["missed"], c["extra"], c["other_via"]), (0, 1, 1, 0))
        # Another connected track ending at via_45's centre on F.Cu excludes via_45 as an alternate witness
        centered_f = vc_text.rstrip()[:-1] + (
            '\t(segment (start 45 10) (end 45 12) (width 0.2) (layer "F.Cu") (net 1) '
            '(uuid "00000000-0000-0000-0000-000000000071"))\n)\n'
        )
        c = bench.compare_reports(rep((two_track, via_40, "error")), rep((two_track, via_45, "error")),
                                  bench.checked_uuids(centered_f))
        self.assertEqual((c["both"], c["missed"], c["extra"], c["other_via"]), (0, 1, 1, 0))
        # A centered track on another layer (B.Cu) does not exclude via_45 for an F.Cu track
        centered_b = vc_text.rstrip()[:-1] + (
            '\t(segment (start 45 10) (end 45 12) (width 0.2) (layer "B.Cu") (net 1) '
            '(uuid "00000000-0000-0000-0000-000000000072"))\n)\n'
        )
        c = bench.compare_reports(rep((two_track, via_40, "error")), rep((two_track, via_45, "error")),
                                  bench.checked_uuids(centered_b))
        self.assertEqual((c["both"], c["missed"], c["extra"], c["other_via"]), (1, 0, 0, 1))

    def test_check_extras(self):
        rows = [{"board": "a", "compare": {"extra": 3}}, {"board": "b", "compare": {"extra": 1}},
                {"board": "c", "compare": {"extra": 0}}, {"board": "d"}]
        errors, notes = bench.check_extras(rows, {"a": 3, "b": 0, "c": 2})
        self.assertEqual(errors, ["b: 1 extra findings (allowed 0)"])
        self.assertEqual(notes, ["c: 0 extra findings, fewer than the 2 allowed: lower its entry"])

    def test_table(self):
        rows = [{"board": "a", "hyperdrc_s": 0.01, "kicad_s": 2.0, "compare": {"both": 1, "missed": 0, "extra": 2}},
                {"board": "b", "hyperdrc_s": 0.02},
                {"board": "c", "hyperdrc_s": 0.0, "kicad_s": 1.0, "compare": None},
                {"board": "d", "error": "boom"}]
        rows.append({"board": "e", "hyperdrc_s": 0.5, "kicad_s": 1.0, "compare": {"both": 0, "missed": 0, "extra": 0,
                                                                                  "capped": 7}})
        t = bench.table(rows)
        self.assertIn("| a | 0.010 | 2.00 | 200x | 1 | 0 | 2 | 0 | 0 |", t)
        self.assertIn("| b | 0.020 | - | - | - | - | - | - | - |", t)
        self.assertIn("| c | 0.000 | 1.00 | - | - | - | - | - | - |", t)
        self.assertIn("| d | error: boom |", t)
        self.assertIn("| e | 0.500 | 1.00 | 2x | 0 | 0 | 0 | 7 | 0 |", t)


class SeverityTests(unittest.TestCase):
    """HyperDRC's --severity options and --exit-code-violations (PLAN item 108)."""

    def test_comparison_needs_every_severity(self):
        v = {"type": "clearance", "severity": "warning", "items": [{"uuid": "a"}, {"uuid": "b"}]}
        ours = {"violations": [], "counts": {}, "included_severities": ["error"], "severity_counts": {"warning": 1}}
        with self.assertRaisesRegex(ValueError, "needs all HyperDRC findings"):
            bench.compare_reports({"violations": []}, ours, {"a", "b"})
        ours = {"violations": [v], "counts": {"clearance": 1}, "included_severities": ["error", "warning"],
                "severity_counts": {"warning": 1}}
        c = bench.compare_reports({"violations": [v]}, ours, {"a", "b"})
        self.assertEqual((c["both"], c["missed"], c["extra"], c["severity_diff"]), (1, 0, 0, 0))

    def test_only_one_checker_excludes_a_finding(self):
        kicad = {"type": "clearance", "severity": "error", "excluded": True, "items": [{"uuid": "a"}, {"uuid": "b"}]}
        ours = dict(kicad, comment="")
        self.assertEqual(bench.compare_reports({"violations": [kicad]}, {"violations": [ours]}, {"a", "b"})["severity_diff"], 0)
        del ours["excluded"]
        self.assertEqual(bench.compare_reports({"violations": [kicad]}, {"violations": [ours]}, {"a", "b"})["severity_diff"], 1)

    def test_run_hyperdrc_accepts_exit_code_5(self):
        with tempfile.TemporaryDirectory() as tmp:
            report = os.path.join(tmp, "r.json")

            def run(rc):
                def runner(cmd, **kw):
                    with open(report, "w") as f:
                        f.write("{}")
                    return Proc(rc)
                return bench.run_hyperdrc("hd", "b", report, ["--exit-code-violations"], runner)
            self.assertGreaterEqual(run(5), 0)
            with self.assertRaises(RuntimeError):
                run(4)

    def check_severity(self):
        sys.path.insert(0, os.path.join(ROOT, "tests", "kicad"))
        import check_severity
        return check_severity

    def test_check_severity(self):
        cs = self.check_severity()
        finding = {"type": "clearance", "items": [{"uuid": "a"}, {"uuid": "b"}]}
        other = {"type": "lib_footprint_issues", "items": [{"uuid": "a"}]}

        def runner(kicad, ours):
            """A runner that answers with (exit code, severities, findings) for each checker."""
            def run(cmd, **kw):
                rc, included, found = kicad if cmd[0] == "kicad-cli" else ours
                if found is not None:
                    with open(cmd[cmd.index("--output" if cmd[0] == "kicad-cli" else "--report") + 1], "w") as f:
                        json.dump({"included_severities": included, "violations": found}, f)
                return Proc(rc, err="no board")
            return run
        with tempfile.TemporaryDirectory() as tmp:
            def check(options, kicad, ours):
                return cs.check("severities", options, "hd", "kicad-cli", tmp, runner(kicad, ours))
            error = ["--severity-error"]
            same = (5, ["error"], [finding, other])
            self.assertEqual(check(error, same, (5, ["error"], [finding])), [])
            self.assertEqual(len(check(error, same, (2, ["error"], [finding]))), 1)
            self.assertEqual(len(check(error, same, (5, ["error", "warning"], []))), 2)
            # Without a --severity option only the exit codes are compared.
            self.assertEqual(check([], same, (5, None, [])), [])
            self.assertEqual(len(check([], same, (0, None, []))), 1)
            with self.assertRaisesRegex(RuntimeError, "no board"):
                check(error, same, (1, None, None))

    def test_check_severity_main(self):
        cs = self.check_severity()
        with mock.patch.object(cs.bench, "find_kicad_cli", return_value=None), redirect_stderr(io.StringIO()):
            self.assertEqual(cs.main(["--hyperdrc", "hd"]), 1)
        for found, rc in (([], 0), (["x: exit code 2, KiCad 5"], 1)):
            out = io.StringIO()
            with mock.patch.object(cs.bench, "find_kicad_cli", return_value="kicad-cli"), \
                    mock.patch.object(cs, "check", return_value=found), redirect_stdout(out):
                self.assertEqual(cs.main(["--hyperdrc", "hd"]), rc)
            self.assertIn("14 runs compared, %d differences" % (14 * len(found)), out.getvalue())


class MakeBoardsTests(unittest.TestCase):
    def test_schematic_parity_boards_are_what_is_committed(self):
        """The boards that need no KiCad to write: the schematic beside the board too."""
        sys.path.insert(0, os.path.join(ROOT, "tests", "kicad"))
        import make_boards
        with tempfile.TemporaryDirectory() as tmp:
            for make in (make_boards.schematic_parity, make_boards.schematic_parity_old):
                make().write(tmp)
            names = sorted(os.listdir(tmp))
            self.assertEqual(len(names), 6)
            for name in names:
                with open(os.path.join(tmp, name), "rb") as f, open(os.path.join(ROOT, "tests", "kicad", name), "rb") as g:
                    self.assertEqual(f.read(), g.read().replace(b"\r\n", b"\n"), name)


class CheckKicadTests(unittest.TestCase):
    def test_check_kicad(self):
        sys.path.insert(0, os.path.join(ROOT, "tests", "kicad"))
        import check_kicad
        tmp = tempfile.mkdtemp()
        try:
            with open(os.path.join(tmp, "a.kicad.json"), "w") as f:
                json.dump({"violations": [{"type": "clearance", "severity": "error"},
                                          {"type": "lib_footprint_issues", "severity": "warning"}]}, f)
            self.assertEqual(check_kicad.counts({"violations": [{"type": "clearance", "severity": "error"}]}),
                             {"clearance/error": 1})
            self.assertEqual(check_kicad.counts({"violations": [{"type": "clearance", "severity": "error", "excluded": True, "comment": "c"}]}),
                             {"clearance/error (excluded)": 1})
            self.assertEqual(check_kicad.counts({"schematic_parity": [{"type": "net_conflict", "severity": "warning"}]}),
                             {"net_conflict/warning": 1})
            ok = {"a": {"why": "w", "kicad": {"clearance/error": 1}}}
            self.assertEqual(check_kicad.check(tmp, ok), [])
            bad = {"a": {"why": "w", "kicad": {}}, "b": {"why": "x", "kicad": {}}}
            problems = check_kicad.check(tmp, bad)
            self.assertEqual(len(problems), 2)
            self.assertIn("a: KiCad reported", problems[0])
            self.assertIn("b: no KiCad report", problems[1])
            with redirect_stderr(io.StringIO()):
                self.assertEqual(check_kicad.main([]), 2)
                self.assertEqual(check_kicad.main([tmp]), 1)  # the real expectations: no reports here
            # A report for every board, as KiCad gave them: then only the version decides.
            with open(os.path.join(ROOT, "tests", "kicad", "expect.json")) as f:
                expect = json.load(f)
            for board, want in expect["boards"].items():
                vs = []
                for key, n in want["kicad"].items():
                    t, sev = key.split("/")
                    vs += [{"type": t, "severity": sev}] * n
                with open(os.path.join(tmp, board + ".kicad.json"), "w") as f:
                    json.dump({"violations": vs}, f)
            same = expect["kicad_version"] + "\n"
            for installed, rc, said in ((same, 0, ""), ("10.99.1\n", 1, "KiCad 10.99.1 is installed, but"),
                                        (None, 1, "could not run 'kicad-cli version'")):
                err = io.StringIO()
                with mock.patch.object(check_kicad.kicad_version, "installed_text", return_value=installed), \
                        redirect_stderr(err):
                    self.assertEqual(check_kicad.main([tmp]), rc)
                self.assertIn(said, err.getvalue())
                if said:
                    self.assertIn(expect["kicad_version"] + "'s answers" if installed else "kicad-cli", err.getvalue())
            # --no-version-check skips it (for a run without KiCad installed)
            with mock.patch.object(check_kicad.kicad_version, "installed_text", return_value=None):
                self.assertEqual(check_kicad.main(["--no-version-check", tmp]), 0)
        finally:
            shutil.rmtree(tmp)

    def test_cluster_check(self):
        sys.path.insert(0, os.path.join(ROOT, "tests", "kicad"))
        import check_kicad
        pcb = mock.Mock()
        board = pcb.LoadBoard.return_value
        graph = board.GetConnectivity.return_value
        a, b, z = mock.Mock(), mock.Mock(), mock.Mock()
        for item, uid in zip((a, b, z), "abz"):
            item.m_Uuid.AsString.return_value = uid
            item.GetNetname.return_value = "N"
        board.GetTracks.return_value = [a]
        board.GetPads.return_value = [b]
        board.GetDrawings.return_value = []
        graph.GetConnectedItems.side_effect = lambda item: [z, item]
        graph.GetUnconnectedCount.return_value = 1
        with tempfile.TemporaryDirectory() as tmp, mock.patch.dict(sys.modules, {"pcbnew": pcb}):
            summary = os.path.join(tmp, "bench.json")
            with open(summary, "w") as f:
                json.dump({"rows": [{"board": n, "path": n} for n in ("single", "split")]}, f)
            with open(os.path.join(tmp, "single.hyperdrc.json"), "w") as f:
                json.dump({}, f)
            with open(os.path.join(tmp, "split.hyperdrc.json"), "w") as f:
                json.dump({"split_clusters": [{"net": "N", "items": [i, "z"]} for i in "ab"]}, f)
            with mock.patch.object(check_kicad, "check", return_value=[]):
                self.assertEqual(check_kicad.main(["--no-version-check", "--clusters", summary, tmp]), 0)
            graph.GetUnconnectedCount.return_value = 2
            graph.GetConnectedItems.side_effect = lambda item: [a, b]
            self.assertEqual(len(check_kicad.check_clusters(tmp, summary)), 3)

    def test_missing_outline_marker_uses_board_bounds(self):
        sys.path.insert(0, os.path.join(ROOT, "tests", "kicad"))
        import check_kicad
        pcb = mock.Mock()
        centre = pcb.LoadBoard.return_value.GetBoundingBox.return_value.Centre.return_value
        centre.x, centre.y = 20000000, 15361625
        with tempfile.TemporaryDirectory() as tmp, mock.patch.dict(sys.modules, {"pcbnew": pcb}):
            summary = os.path.join(tmp, "bench.json")
            with open(summary, "w") as f:
                json.dump({"rows": [{"board": "example", "path": "example.kicad_pcb"}]}, f)
            marker = {"type": "invalid_outline", "items": [{"kind": "board"}], "pos": [20, 15.361625]}
            with open(os.path.join(tmp, "example.hyperdrc.json"), "w") as f:
                json.dump({"violations": [marker]}, f)
            self.assertEqual(check_kicad.check_clusters(tmp, summary), [])
            centre.y += 1
            self.assertEqual(len(check_kicad.check_clusters(tmp, summary)), 1)

    def test_from_to_fixture(self):
        folder = os.path.join(ROOT, "tests", "kicad")
        with mock.patch.object(sys, "path", [folder] + sys.path):
            import make_boards
        with tempfile.TemporaryDirectory() as tmp:
            for make in (make_boards.custom_rules, make_boards.from_to, make_boards.from_to_missing):
                board = make()
                board.write(tmp)
                for kind in ("pcb", "pro", "dru"):
                    name = board.name + ".kicad_" + kind
                    with open(os.path.join(tmp, name), "rb") as actual, open(os.path.join(folder, name), "rb") as expected:
                        self.assertEqual(actual.read(), expected.read(), name)

    def test_stable_uuids(self):
        sys.path.insert(0, os.path.join(ROOT, "tests", "kicad"))
        import make_boards
        given = '(a (uuid "keep-1")) (b (uuid "keep-2"))'
        saved = ('(a (uuid "keep-1")) (p (uuid "rand-x")) (b (uuid "keep-2")) (p (uuid "rand-y")) '
                 '(q (uuid "rand-x"))')
        out = make_boards.stable_uuids(saved, given, "brd")
        first = str(make_boards.uuid.uuid5(make_boards.NAMESPACE, "brd/kicad/1"))
        second = str(make_boards.uuid.uuid5(make_boards.NAMESPACE, "brd/kicad/2"))
        self.assertEqual(out, '(a (uuid "keep-1")) (p (uuid "%s")) (b (uuid "keep-2")) (p (uuid "%s")) '
                              '(q (uuid "%s"))' % (first, second, first))   # a repeated uuid maps alike
        # the same however KiCad numbered them this time
        self.assertEqual(make_boards.stable_uuids(saved.replace("rand-x", "other"), given, "brd"), out)
        self.assertEqual(make_boards.stable_uuids(given, given, "brd"), given)

    def test_load_allowed(self):
        tmp = tempfile.mkdtemp()
        try:
            for i, data in enumerate([{"boards": {"a": 3, "why": "x"}}, {"a": 3}, {"why": "x", "boards": {"a": 3}}, [1]]):
                path = os.path.join(tmp, "%d.json" % i)
                with open(path, "w") as f:
                    json.dump(data, f)
                self.assertEqual(bench.load_allowed(path), {} if i == 3 else {"a": 3})
        finally:
            shutil.rmtree(tmp)

    def test_no_allowlist(self):
        # Every demo board matches KiCad exactly: CI gates on --max-extra 0, no allowlist.
        self.assertFalse(os.path.exists(os.path.join(ROOT, "tools", "expected_extras.json")))


def edge_finding(t, uuids, pos=(1, 2), text="gr_line (line 3)", excluded=None, description=None):
    """A finding about the outline, in either report's form."""
    v = {"type": t, "severity": "error", "pos": list(pos), "items": [{"uuid": u} for u in uuids],
         "description": description or "%s: at (1.000, 2.000) mm: %s" % (t, text)}
    if excluded is not None:
        v["excluded"] = excluded
    return v


class OutlineTests(unittest.TestCase):
    BOARD = """(kicad_pcb
 (gr_line (start 0 0) (end 1 0) (layer "Edge.Cuts") (uuid "l1"))
 (gr_curve (pts (xy 0 0)) (layer "Edge.Cuts") (uuid "c1"))
 (gr_text "t" (at 0 0) (layer "Edge.Cuts") (uuid "t1"))
 (gr_text "t" (at 0 0) (layer "F.SilkS") (uuid "silk"))
 (dimension (type aligned) (layer "F.Fab") (uuid "d1") (gr_text "1" (layer "Edge.Cuts") (uuid "d2")))
 (dimension (type aligned) (gr_text "1" (layer "F.Fab") (uuid "d3")) (layer "Edge.Cuts") (uuid "d4"))
 (dimension (type aligned) (layer "Edge.Cuts") (uuid "d5") (gr_text "1" (layer "F.Fab") (uuid "d6")))
 (footprint "f" (uuid "fp") (property "Reference" "R" (layer "Edge.Cuts") (uuid "p1"))
  (fp_text user "u" (layer "Edge.Cuts") (uuid "u1"))))"""

    def test_scope_of_curves_and_texts(self):
        # Edge clearance checks curves. Text on any layer has its own size checks.
        s = bench.checked_uuids(self.BOARD)
        self.assertEqual(s - s.text, {"l1", "c1", "fp"})
        self.assertEqual(s.text, {"t1", "silk", "d2", "d4", "d6", "p1", "u1"})
        self.assertEqual(s.edge, {"t1", "d2", "d4", "p1", "u1"})
        self.assertTrue(s.covers("invalid_outline", ("c1", "l1")))
        self.assertTrue(s.covers("copper_edge_clearance", ("c1", "l1")))
        self.assertFalse(s.covers("copper_edge_clearance", ("t1", "l1")))
        self.assertFalse(s.covers("text_on_edge_cuts", ("silk",)))

    def test_findings_with_the_same_items_each_count(self):
        two = [edge_finding("invalid_outline", ["b", "a"]), edge_finding("invalid_outline", ["a", "b"])]
        self.assertEqual([k for k, _ in bench.count_keys(two)],
                         [("invalid_outline", ("a", "b")), ("invalid_outline", ("a", "b", "#2"))])
        s = bench.Scope({"a", "b"})
        c = bench.compare_reports({"violations": two}, {"violations": two[:1]}, s)
        self.assertEqual((c["both"], c["missed"], c["extra"]), (1, 1, 0))

    def test_no_outline_is_about_the_board(self):
        text = "Board has malformed outline (no edges found on Edge.Cuts layer)"
        kicad = {"violations": [edge_finding("invalid_outline", ["random"], description=text)]}
        ours = {"violations": [edge_finding("invalid_outline", [""], description="invalid_outline: (no edges found on Edge.Cuts layer)")]}
        c = bench.compare_reports(kicad, ours, bench.Scope(), given=ours)
        self.assertEqual((c["both"], c["missed"], c["extra"]), (1, 0, 0))
        self.assertEqual(bench.ledger(kicad, bench.Scope())["total"], 0)
        self.assertEqual(bench.exclusions(ours), [])     # no uuid to name

    def test_positions(self):
        # KiCad marks a finding of ours as excluded only when it is at the same place.
        ours = {"violations": [edge_finding("invalid_outline", ["a", "b"])]}
        s = bench.Scope({"a", "b"})
        for excluded, want in ((True, (1, 0, 0)), (None, (0, 1, 1))):
            kicad = {"violations": [edge_finding("invalid_outline", ["a", "b"], excluded=excluded)]}
            c = bench.compare_reports(kicad, ours, s, given=ours)
            self.assertEqual((c["both"], c["missed"], c["extra"]), want)
            c = bench.compare_reports(kicad, ours, s)       # a report made without exclusions
            self.assertEqual((c["both"], c["missed"], c["extra"]), (1, 0, 0))
        self.assertEqual(c["severity_diff"], 0)
        c = bench.compare_reports({"violations": [edge_finding("invalid_outline", ["a", "b"])]}, ours, s, given=ours)
        self.assertEqual(c["missed_items"], [("invalid_outline", ("a", "b", "elsewhere"))])

    def test_texts_kicad_names_no_item_for(self):
        t = "text_on_edge_cuts"
        ours = {"violations": [edge_finding(t, ["ref"], text="property (line 1)"), edge_finding(t, ["mine"], text="property (line 2)"),
                               edge_finding(t, ["old"], text="fp_text (line 3)"), edge_finding(t, ["b"], text="gr_text (line 4)")]}
        s = bench.Scope()
        s.edge |= {"ref", "mine", "old", "b"}
        named = [edge_finding(t, ["ref"], excluded=True), edge_finding(t, ["b"], excluded=True)]
        # A hidden fp_text has a new uuid in each KiCad run, so it can't be excluded; a field can.
        kicad = {"violations": named + [edge_finding(t, []), edge_finding(t, [], excluded=True)]}
        c = bench.compare_reports(kicad, ours, s, given=ours)
        self.assertEqual((c["both"], c["missed"], c["extra"]), (4, 0, 0))
        kicad = {"violations": named + [edge_finding(t, []), edge_finding(t, [])]}
        c = bench.compare_reports(kicad, ours, s, given=ours)
        self.assertEqual(c["missed_items"], [(t, ("mine", "elsewhere"))])
        self.assertEqual(c["extra_items"], [(t, ("mine",))])
        self.assertEqual(bench.ledger(kicad, s)["total"], 0)
        # KiCad saved the board: the hidden text is a field now, with the uuid KiCad gave it.
        saved = {"violations": ours["violations"][:2] + [edge_finding(t, ["new"], text="property (line 3)"), ours["violations"][3]]}
        kicad["violations"][3] = edge_finding(t, [], excluded=True)
        c = bench.compare_reports(kicad, saved, s, given=ours)
        self.assertEqual((c["both"], c["missed"], c["extra"]), (4, 0, 0))
        # One that KiCad doesn't have is extra, and one more of KiCad's is missed.
        c = bench.compare_reports({"violations": kicad["violations"][:3]}, ours, s)
        self.assertEqual((c["both"], c["missed"], c["extra"]), (3, 0, 1))
        c = bench.compare_reports({"violations": kicad["violations"] + [edge_finding(t, [])]}, ours, s)
        self.assertEqual((c["both"], c["missed"], c["extra"]), (4, 1, 0))

    def test_exclusions_go_in_the_project(self):
        ours = {"violations": [edge_finding("invalid_outline", ["a", "b"], (1.5, 2.000001)), edge_finding("text_on_edge_cuts", ["t"]),
                               {"type": "clearance", "pos": [0, 0], "items": [{"uuid": "a"}]}]}
        want = ["invalid_outline|1500000|2000001|a|b", "text_on_edge_cuts|1000000|2000000|t|" + bench.NO_UUID]
        with tempfile.TemporaryDirectory() as tmp:
            p = os.path.join(tmp, "b.kicad_pro")
            self.assertFalse(bench.exclude(p, {"violations": ours["violations"][2:]}))
            self.assertFalse(os.path.exists(p))
            self.assertTrue(bench.exclude(p, ours))      # no project: one is made
            with open(p, encoding="utf-8") as f:
                self.assertEqual(json.load(f)["board"]["design_settings"]["drc_exclusions"], want)
            with open(p, "w", encoding="utf-8") as f:
                json.dump({"board": {"design_settings": {"rules": {"min_clearance": 1}, "drc_exclusions": ["x"]}}}, f)
            bench.exclude(p, ours)
            with open(p, encoding="utf-8") as f:
                self.assertEqual(json.load(f)["board"]["design_settings"], {"rules": {"min_clearance": 1}, "drc_exclusions": ["x"] + want})
            # An outline finding already excluded in the project is never turned into a synthetic exclusion.
            existing = "invalid_outline|1500000|2000001|a|b"
            with open(p, "w", encoding="utf-8") as f:
                json.dump({"board": {"design_settings": {"drc_exclusions": [existing]}}}, f)
            ours_unconfirmed = {"violations": [
                dict(edge_finding("invalid_outline", ["a", "b"], (1.5, 2.000001)), exclusion_unconfirmed=True),
                edge_finding("text_on_edge_cuts", ["t"]),
            ]}
            added = set()
            self.assertTrue(bench.exclude(p, ours_unconfirmed, added=added))
            self.assertEqual(added, {("text_on_edge_cuts", frozenset(("t", bench.NO_UUID)))})
            with open(p, encoding="utf-8") as f:
                self.assertEqual(json.load(f)["board"]["design_settings"]["drc_exclusions"], [existing, want[1]])
            kicad = {"violations": [
                edge_finding("invalid_outline", ["a", "b"], excluded=True),
                edge_finding("text_on_edge_cuts", ["t"], excluded=True),
            ]}
            s = bench.Scope({"a", "b", "t"})
            s.edge.add("t")
            c = bench.compare_reports(kicad, ours_unconfirmed, s, given=ours_unconfirmed, synthetic_exclusions=added)
            self.assertEqual((c["both"], c["missed"], c["extra"], c["severity_diff"]), (2, 0, 0, 0))
            self.assertEqual((c["excluded"], c["exclusion_unconfirmed"]), (0, 1))
            # If HyperDRC failed to mark the existing outline exclusion, bench.py still flags severity_diff.
            with open(p, "w", encoding="utf-8") as f:
                json.dump({"board": {"design_settings": {"drc_exclusions": [existing]}}}, f)
            missed_excl = {"violations": [edge_finding("invalid_outline", ["a", "b"], (1.5, 2.000001)),
                                          edge_finding("text_on_edge_cuts", ["t"])]}
            added2 = set()
            self.assertTrue(bench.exclude(p, missed_excl, added=added2))
            self.assertEqual(added2, {("text_on_edge_cuts", frozenset(("t", bench.NO_UUID)))})
            c2 = bench.compare_reports(kicad, missed_excl, s, given=missed_excl, synthetic_exclusions=added2)
            self.assertEqual(c2["severity_diff"], 1)

    def test_zero_item_invalid_outline(self):
        # KiCad can emit invalid_outline with an empty items list for self-intersecting polygons
        # (seeds 104060753 and 104064263).
        uid = "bbe1d83b-4bcb-50af-bbbf-3e8fa7db0031"
        ours = {"violations": [edge_finding("invalid_outline", [], (0.0, 0.0)),
                               edge_finding("invalid_outline", [uid], (54.5, 5.5))]}
        self.assertEqual(bench.exclusions(ours), [
            "invalid_outline|0|0|%s|%s" % (bench.NO_UUID, bench.NO_UUID),
            "invalid_outline|54500000|5500000|%s|%s" % (uid, bench.NO_UUID),
        ])
        kicad = {"violations": [edge_finding("invalid_outline", [], excluded=True),
                                edge_finding("invalid_outline", [uid], excluded=True)]}
        s = bench.Scope({uid})
        self.assertTrue(bench.in_scope(kicad["violations"][0], s))
        c = bench.compare_reports(kicad, ours, s, given=ours)
        self.assertEqual((c["both"], c["missed"], c["extra"]), (2, 0, 0))
        with tempfile.TemporaryDirectory() as tmp:
            p = os.path.join(tmp, "k.json")
            report = {
                "$schema": "https://schemas.kicad.org/drc.v1.json",
                "kicad_version": bench.kicad_version.recorded(),
                "source": "b.kicad_pcb",
                "coordinate_units": "mm",
                "date": "2026-12-25T00:00:00+0000",
                "ignored_checks": [],
                "included_severities": ["error", "warning", "exclusion"],
                "violations": kicad["violations"],
                "unconnected_items": [],
                "schematic_parity": [],
            }
            with open(p, "w", encoding="utf-8") as f:
                json.dump(report, f)
            loaded = bench.read_report(p, kicad_board="b.kicad_pcb")
            self.assertEqual(len(loaded["violations"]), 2)
            report["violations"] = [edge_finding("invalid_outline", [uid] * 3)]
            with open(p, "w", encoding="utf-8") as f:
                json.dump(report, f)
            with self.assertRaisesRegex(ValueError, "wrong item count"):
                bench.read_report(p, kicad_board="b.kicad_pcb")
        # A report with no item must still match the position and the count.
        kicad["violations"][0] = edge_finding("invalid_outline", [])
        c = bench.compare_reports(kicad, ours, s, given=ours)
        self.assertEqual((c["both"], c["missed"], c["extra"]), (1, 1, 1))


class RatsnestTests(unittest.TestCase):
    @staticmethod
    def edge(a, b, severity="error"):
        return {"type": "unconnected_items", "severity": severity, "items": [{"uuid": a}, {"uuid": b}]}

    def test_rectangles_count_for_connectivity_and_clearance(self):
        text = '(kicad_pcb (via (uuid "v")) (gr_rect (layer "F.Cu") (fill yes) (uuid "r"))' \
               ' (gr_rect (layer "F.Cu") (fill no) (uuid "n")) (gr_rect (layer "B.Cu") (fill yes) (radius 1) (uuid "c")))'
        scope = bench.checked_uuids(text)
        self.assertEqual(scope, {"v", "r", "n", "c"})
        k = {"unconnected_items": [self.edge("r", "v")], "violations": [dict(self.edge("r", "v"), type="clearance")]}
        hd = {"split_clusters": [{"net": "N", "items": [i]} for i in "rv"], "violations": [self.edge("r", "v")]}
        self.assertEqual(bench.compare_reports(k, hd, scope)["both"], 1)
        self.assertEqual(bench.compare_reports(k, hd, scope)["missed"], 1)
        self.assertEqual(bench.ledger(k, scope)["by_type"], {})

    def test_ties_counts_and_severity(self):
        # The first cluster has two possible witnesses. A different tree is valid.
        clusters = [{"net": net, "items": list(ids)} for net, ids in
                    [("A", "ab"), ("A", "c"), ("A", "d"), ("B", "e"), ("B", "f")]]
        hd = {"split_clusters": clusters, "violations": [self.edge("a", "c"), self.edge("c", "d"), self.edge("e", "f")]}
        scope = set("abcdef")
        def compare(*edges):
            return bench.compare_reports({"unconnected_items": list(edges)}, hd, scope)
        result = compare(self.edge("b", "d"), self.edge("b", "c"), self.edge("e", "f", "warning"), self.edge("g", "d"))
        self.assertEqual((result["both"], result["severity_diff"], result["extra"]), (3, 1, 0))
        self.assertEqual(compare(self.edge("c", "d"), self.edge("e", "f"))["extra"], 1)
        for bad in [self.edge("a", "b"), self.edge("e", "c"), self.edge("b", "c")]:
            self.assertGreater(compare(self.edge("a", "c"), bad, self.edge("e", "f"))["missed"], 0)
        hd["violations"].pop()
        with self.assertRaisesRegex(ValueError, "incomplete"):
            compare()
        hd["violations"].append(self.edge("b", "a"))
        with self.assertRaisesRegex(ValueError, "invalid"):
            compare()

    def test_zone_islands_and_display_witnesses(self):
        clusters = [{"net": "A", "items": list(ids), "zone_links": list(links)}
                    for ids, links in [("az", "zx"), ("bz", "z"), ("cy", "y")]]
        hd = {"split_clusters": clusters, "violations": [self.edge("a", "b"), self.edge("b", "c")]}
        # z on the first edge must refer to the second island, since x stands for a.
        k = {"unconnected_items": [self.edge("z", "c"), self.edge("x", "y")]}
        self.assertEqual(bench.compare_reports(k, hd, set("abcxyz"))["both"], 2)
        k["unconnected_items"] = [self.edge("z", "z"), self.edge("y", "z")]
        self.assertEqual(bench.compare_reports(k, hd, set("abcxyz"))["both"], 2)

    def test_zone_choice_can_require_backtracking(self):
        groups = [{"net": "A", "items": list(ids)} for ids in ("axz", "byz", "cx", "d")]
        hd = {"split_clusters": groups, "violations": [self.edge("a", "b"), self.edge("b", "c"), self.edge("c", "d")]}
        # The last two edges join a, b and d. The first edge must use c, the second island of x.
        k = {"unconnected_items": [self.edge("x", "b"), self.edge("z", "d"), self.edge("z", "d")]}
        self.assertEqual(bench.compare_reports(k, hd, set("abcdxyz"))["both"], 3)

    def test_repeated_zone_witness_at_limit(self):
        groups = [{"net": "N", "items": [str(i), "z"], "zone_links": ["z"]} for i in range(501)]
        pairs = [self.edge("z", "z")] * 500
        hd = {"split_clusters": groups, "violations": pairs}
        result = bench.compare_reports({"unconnected_items": pairs[:499]}, hd, {"z"})
        self.assertEqual((result["both"], result["extra"], result["capped"]), (499, 0, 1))
        with self.assertRaisesRegex(ValueError, "invalid"):
            bench.compare_reports({}, dict(hd, violations=pairs + pairs[:1]), {"z"})

    def test_limit_is_499(self):
        ids = [str(i) for i in range(501)]
        edges = [self.edge(a, b) for a, b in zip(ids, ids[1:])]
        hd = {"split_clusters": [{"net": "A", "items": [u]} for u in ids], "violations": edges}
        for n, capped, extra in [(498, 0, 2), (499, 1, 0)]:
            result = bench.compare_reports({"unconnected_items": edges[:n]}, hd, set(ids))
            self.assertEqual((result["both"], result["capped"], result["extra"]), (n, capped, extra))

    def test_uppercase_uuids_canonicalized(self):
        u1 = "00000000-0000-0000-0000-00000000000A"
        u2 = "00000000-0000-0000-0000-00000000000B"
        u3 = "00000000-0000-0000-0000-00000000000C"
        z1 = "00000000-0000-0000-0000-00000000000D"
        text = ('(kicad_pcb (via (uuid "%s")) (via (uuid "%s")) (via (uuid "%s"))'
                ' (zone (uuid "%s")))') % (u1, u2, u3, z1)
        scope = bench.checked_uuids(text)
        clusters = [
            {"net": "A", "items": [u1], "zone_links": [z1]},
            {"net": "A", "items": [u2], "zone_links": [z1]},
            {"net": "A", "items": [u3]},
        ]
        hd = {"split_clusters": clusters, "violations": [self.edge(u1, u2), self.edge(u2, u3)]}
        # KiCad writes lowercase UUIDs while HyperDRC preserves the board's uppercase UUIDs.
        k = {"unconnected_items": [self.edge(z1.lower(), z1.lower()), self.edge(u2.upper(), u3.lower())]}
        result = bench.compare_reports(k, hd, scope)
        self.assertEqual((result["both"], result["missed"], result["extra"], result["severity_diff"]), (2, 0, 0, 0))


class LedgerTests(unittest.TestCase):
    SCOPE = {"t1", "t2", "v1", "pad"}

    def kicad(self):
        return {
            "violations": [
                # in scope: compared, not in the ledger
                {"type": "clearance", "severity": "error", "items": [{"uuid": "t1"}, {"uuid": "t2"}]},
                # a type hyperdrc checks, naming an item it doesn't read
                {"type": "clearance", "severity": "error", "items": [{"uuid": "t1"}, {"uuid": "silk"}]},
                # a checked type with no items
                {"type": "hole_clearance", "severity": "warning", "items": []},
                # types hyperdrc doesn't check
                {"type": "lib_footprint_mismatch", "severity": "warning", "items": [{"uuid": "v1"}]},
                {"type": "lib_footprint_mismatch", "severity": "error", "items": [{"uuid": "v1"}]},
                {"type": "silk_overlap", "severity": "warning", "items": [{"uuid": "s1"}, {"uuid": "s2"}]},
                {"type": "made_up_type", "items": [{"uuid": "x"}]},     # no severity
                {"severity": "error", "items": []},                    # no type
            ],
            "unconnected_items": [
                {"type": "unconnected_items", "severity": "error", "items": [{"uuid": "pad"}, {"uuid": "t1"}]},
                {"severity": "error", "items": []},  # no type: it is in the unconnected list
            ],
            "schematic_parity": None,
        }

    def test_zone_keys_keep_multiplicity_and_counts(self):
        island = {"type": "isolated_copper", "severity": "warning", "items": [{"uuid": "v1"}]}
        scope = bench.checked_uuids('(kicad_pcb (layers (0 "F.Cu" signal "Top")) (zone (uuid "v1"))'
                                    ' (footprint "U" (pad "1" smd circle (uuid "pad"))))')
        thermal = {"type": "starved_thermal", "severity": "error", "layer": "F.Cu", "items": [{"uuid": "v1"}, {"uuid": "pad"}]}
        k = {"violations": [island, island, dict(thermal, description="(layer Top; zone min spoke count 3; actual 1)"),
                            dict(thermal, description="(layer B.Cu; 2 spokes connected to isolated island)")]}
        ours = {"violations": [island, dict(thermal, actual=1, required=3), dict(thermal, layer="B.Cu", ignored_spokes=2)]}
        a, b = bench.zone_keys(k, ours, scope)
        with self.assertRaises(ValueError):
            bench.zone_keys({}, {"violations": [dict(thermal, required=2, actual=1.5)]}, scope)
        self.assertEqual(len(a), 4)
        self.assertEqual(len(b), 3)
        self.assertEqual(len(a.keys() - b.keys()), 1)
        self.assertEqual(bench.zone_keys(k, {}, set()), ({}, {}))
        with self.assertRaises(ValueError):
            bench.zone_keys({"violations": [dict(thermal, description="unknown")]}, {}, self.SCOPE)

    def test_ledger_is_the_complement_of_the_comparison(self):
        k = self.kicad()
        led = bench.ledger(k, self.SCOPE)
        self.assertEqual(led["by_type"], {
            "clearance": {"error": 1}, "hole_clearance": {"warning": 1}, "made_up_type": {"unknown": 1},
            "silk_overlap": {"warning": 1}, "lib_footprint_mismatch": {"warning": 1, "error": 1},
            "unconnected_items": {"error": 1}, "unknown": {"error": 1}})
        self.assertEqual(list(led["by_type"]), sorted(led["by_type"]))   # stable order
        self.assertEqual(led["total"], 8)
        self.assertEqual(led["floor_types"], [])
        compared = len(bench.kicad_findings(k, self.SCOPE)) + 1  # the in-scope ratsnest edge
        self.assertEqual(compared + led["total"], len(k["violations"]) + len(k["unconnected_items"]))
        self.assertEqual(bench.ledger({}, set()), {"total": 0, "by_type": {}, "floor_types": []})

    def test_ledger_marks_counts_at_kicads_limit(self):
        isolated = [{"type": "lib_footprint_mismatch", "severity": "warning", "items": [{"uuid": "v%d" % i}]}
                    for i in range(bench.KICAD_LIMIT)]
        # 498 unconnected items is under the extended limit; clearance counts every finding,
        # in scope or not, toward its limit of 499.
        unconnected = [{"type": "unconnected_items", "severity": "error", "items": []}] * 498
        clearance = [{"type": "clearance", "severity": "error", "items": [{"uuid": "t1"}, {"uuid": "t2"}]}] * 498
        clearance.append({"type": "clearance", "severity": "error", "items": [{"uuid": "t1"}, {"uuid": "out"}]})
        led = bench.ledger({"violations": isolated + clearance, "unconnected_items": unconnected}, self.SCOPE)
        self.assertEqual(led["floor_types"], ["clearance", "lib_footprint_mismatch"])
        self.assertEqual(led["by_type"]["clearance"], {"error": 1})
        self.assertEqual(led["by_type"]["unconnected_items"], {"error": 498})
        led = bench.ledger({"violations": isolated[:-1]}, self.SCOPE)
        self.assertEqual(led["floor_types"], [])

    def test_ledger_table(self):
        rows = [
            {"board": "a", "ledger": bench.ledger(self.kicad(), self.SCOPE)},
            {"board": "b", "ledger": {"total": 1300, "by_type": {"lib_footprint_issues": {"warning": 1100},
                                                                   "lib_footprint_mismatch": {"warning": 200}},
                                      "floor_types": ["lib_footprint_mismatch"]}},
            {"board": "c"},                                 # hyperdrc only: no ledger
            {"board": "d", "error": "failed"},
        ]
        t = bench.ledger_table(rows).splitlines()
        self.assertEqual(t[0], "| Family | KiCad types (count) | Total | Boards |")
        self.assertEqual(t[2], "| Library parity | `lib_footprint_issues` 1,100, `lib_footprint_mismatch` ≥202 | ≥1,302 | 2 |")
        self.assertEqual(t[3], "| Other | `clearance` 1, `hole_clearance` 1, `made_up_type` 1, "
                         "`silk_overlap` 1, `unconnected_items` 1, `unknown` 1 | 6 | 1 |")
        self.assertEqual(len(t), 4)
        self.assertEqual(bench.ledger_table([{"board": "x"}]).splitlines()[-1], "| (none) | | 0 | 0 |")

    def test_every_family_type_is_unique(self):
        listed = [t for ts in bench.FAMILIES.values() for t in ts]
        self.assertEqual(len(listed), len(set(listed)))
        self.assertTrue(not set(listed) & set(bench.TYPES))  # checked types are never in a family


class RunTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.mkdtemp()
        self.board = os.path.join(self.tmp, "b.kicad_pcb")
        # The JSON reader checks the UUID format in KiCad reports.
        board = BOARD
        self.ids = {}
        for i, name in enumerate(("t1", "t2", "v1", "a1", "silk", "absent", "e1"), 1):
            self.ids[name] = "cd43282a-95c4-4790-848c-%012d" % i
            board = board.replace('"%s"' % name, '"%s"' % self.ids[name])
        with open(self.board, "w") as f:
            f.write(board)
        self.out = os.path.join(self.tmp, "out")
        os.makedirs(self.out)

    def tearDown(self):
        shutil.rmtree(self.tmp)

    def items(self, *names):
        return [{"uuid": self.ids[name]} for name in names]

    def fake_runner(self, ours, kicad, hd_rc=2, kicad_writes=True, kicad_parity=True):
        def run(cmd, capture_output=True, text=True):
            if cmd[1:4] == ["sch", "export", "netlist"]:
                with open(cmd[cmd.index("--output") + 1], "w") as f:
                    f.write("(export)")
                return Proc(0)
            self.assertIn("--all-track-errors", cmd)  # both checkers, always
            if cmd[1:3] != ["pcb", "drc"]:
                self.assertIn("--timing", cmd)        # hyperdrc's stage times, always
            if cmd[1:3] == ["pcb", "drc"]:
                if kicad_writes:
                    with open(cmd[cmd.index("--output") + 1], "w") as f:
                        json.dump(kicad_report(cmd[-1], **kicad), f)
                said = ""
                if "--schematic-parity" in cmd and kicad_parity:
                    said = "Found %d schematic parity issues\n" % len(kicad.get("schematic_parity", []))
                return Proc(0 if kicad_writes else 1, out=said, err="kicad said no" if not kicad_writes else "")
            if hd_rc in (0, 2):
                with open(cmd[cmd.index("--report") + 1], "w") as f:
                    json.dump(ours, f)
            return Proc(hd_rc, err="bad board")
        return run

    def test_peak_rss_units_and_table(self):
        self.assertEqual(bench.peak_rss_bytes(1234, "linux"), 1234 * 1024)
        self.assertEqual(bench.peak_rss_bytes(1234, "darwin"), 1234)
        self.assertIsNone(bench.peak_rss_bytes(0, "linux"))
        rows = [{"board": "measured", "hyperdrc_s": 1, "hyperdrc_peak_rss_bytes": 12345678},
                {"board": "unknown", "hyperdrc_s": 1, "hyperdrc_peak_rss_bytes": None},
                {"board": "failed", "error": "no report"}]
        table = bench.table(rows).splitlines()
        self.assertIn("hyperdrc peak RSS (MB)", table[0])
        self.assertTrue(table[2].endswith("| 12.35 |"))
        self.assertTrue(table[3].endswith("| - |"))
        for line in table:
            self.assertEqual(line.count("|"), table[0].count("|"))

    def test_peak_rss_is_for_one_process(self):
        # A later small child must have its own result, even if the earlier one
        # had a larger peak. Use controlled values to avoid assumptions about RSS.
        if not hasattr(os, "wait4") or not hasattr(os, "waitstatus_to_exitcode"):
            self.skipTest("wait4 unavailable")
        with mock.patch.object(bench.sys, "platform", "linux"), mock.patch.object(bench.subprocess, "Popen") as popen, \
                mock.patch.object(bench.os, "wait4") as wait:
            child = popen.return_value.__enter__.return_value
            child.pid = 123
            wait.side_effect = [(123, code << 8, mock.Mock(ru_maxrss=peak)) for code, peak in [(2, 4096), (3, 512)]]
            for code, size in [(2, 4096), (3, 512)]:
                result, rss = bench.run_measured(["hd"], subprocess.run)
                self.assertEqual(result.returncode, code)
                self.assertEqual(rss, size * 1024)
            self.assertEqual(wait.call_args_list, [mock.call(123, 0)] * 2)

    def test_peak_rss_stderr_and_unsupported_platform(self):
        cmd = [sys.executable, "-c", "import sys; sys.stderr.write('x' * 131072); sys.exit(1)"]
        result, rss = bench.run_measured(cmd, subprocess.run)
        self.assertEqual(result.returncode, 1)
        self.assertEqual(result.stderr, "x" * 131072)
        if sys.platform in ("linux", "darwin") and hasattr(os, "wait4") and hasattr(os, "waitstatus_to_exitcode"):
            self.assertGreater(rss, 0)
        with mock.patch.object(bench.sys, "platform", "other"):
            result, rss = bench.run_measured([sys.executable, "-c", "pass"], subprocess.run)
            self.assertEqual(result.returncode, 0)
            self.assertIsNone(rss)

    def test_peak_rss_budget(self):
        path = os.path.join(self.tmp, "results.json")
        args = [self.board, "--hyperdrc", "hd", "--out", self.out, "--no-kicad", "--json", path]
        fake = self.fake_runner({"violations": []}, {})
        with redirect_stdout(io.StringIO()), redirect_stderr(io.StringIO()) as err:
            self.assertEqual(bench.main(args, runner=fake), 0)
            with open(path) as report:
                self.assertIsNone(json.load(report)["rows"][0]["hyperdrc_peak_rss_bytes"])
            with self.assertRaises(SystemExit):
                bench.main(args + ["--max-peak-rss-mb", "-1"], runner=fake)
            limit = args + ["--max-peak-rss-mb", "2"]
            self.assertEqual(bench.main(limit, runner=fake), 1)
            self.assertIn("peak RSS unavailable", err.getvalue())
            for peak, expected in [(2000000, 0), (2000001, 1)]:
                with mock.patch.object(bench, "run_measured", side_effect=lambda cmd, runner: (runner(cmd), peak)):
                    self.assertEqual(bench.main(limit, runner=fake), expected)
                with open(path) as report:
                    self.assertEqual(json.load(report)["rows"][0]["hyperdrc_peak_rss_bytes"], peak)
            self.assertIn("2000001 bytes", err.getvalue())

    def test_bench_board_with_fake_checkers(self):
        ours = {"seconds": 0.001, "counts": {"clearance": 1}, "timing": {"total": 0.002, "parse": 0.001},
                "violations": [{"type": "clearance", "severity": "error", "items": self.items("t1", "t2")}]}
        kicad = {"violations": [{"type": "clearance", "severity": "error", "items": self.items("t1", "t2")},
                                {"type": "hole_clearance", "severity": "error", "items": self.items("v1", "t1")},
                                {"type": "silk_overlap", "severity": "warning", "items": self.items("silk", "t1")}],
                 "unconnected_items": [{"type": "unconnected_items", "severity": "error", "items": self.items("absent", "t1")}]}
        row = bench.bench_board(self.board, "hd", self.out, "kicad-cli", ["-v"], self.fake_runner(ours, kicad))
        self.assertEqual(row["board"], "b")
        self.assertEqual(row["hyperdrc_counts"], {"clearance": 1})
        self.assertEqual(row["hyperdrc_exit_code"], 2)
        self.assertEqual(row["hyperdrc_timing"], {"total": 0.002, "parse": 0.001})
        self.assertEqual((row["compare"]["both"], row["compare"]["missed"], row["compare"]["extra"]), (1, 2, 0))
        self.assertEqual(row["ledger"]["by_type"], {"unconnected_items": {"error": 1}})
        self.assertIn("kicad_s", row)
        # without kicad-cli: hyperdrc only, no ledger
        row = bench.bench_board(self.board, "hd", self.out, None, [], self.fake_runner(ours, kicad))
        self.assertNotIn("compare", row)
        self.assertNotIn("ledger", row)
        # a report from an older hyperdrc without timing
        row = bench.bench_board(self.board, "hd", self.out, None, [], self.fake_runner({"violations": []}, kicad))
        self.assertIsNone(row["hyperdrc_timing"])

    def test_kicad_gets_our_outline_findings_as_exclusions(self):
        ours = {"violations": [edge_finding("invalid_outline", [self.ids["e1"]])]}
        fake, seen = self.fake_runner(ours, {"violations": [edge_finding("invalid_outline", [self.ids["e1"]], excluded=True)]}), {}

        def run(cmd, **kw):
            if cmd[1:3] == ["pcb", "drc"]:
                seen["board"] = cmd[-1]
                with open(os.path.splitext(cmd[-1])[0] + ".kicad_pro", encoding="utf-8") as f:
                    seen["project"] = json.load(f)
            return fake(cmd, **kw)
        row = bench.bench_board(self.board, "hd", self.out, "kicad-cli", [], run)
        self.assertEqual((row["compare"]["both"], row["compare"]["missed"], row["compare"]["extra"]), (1, 0, 0))
        self.assertNotEqual(seen["board"], self.board)    # in a copy: the board's project is left as it is
        self.assertEqual(len(seen["project"]["board"]["design_settings"]["drc_exclusions"]), 1)
        self.assertEqual(sorted(os.listdir(self.tmp)), ["b.kicad_pcb", "out"])
        self.assertFalse(os.path.exists(seen["board"]))

    @unittest.skipUnless(os.environ.get("HD_BIN"), "HD_BIN not set")
    def test_creepage_rule_status(self):
        pcb = os.path.join(ROOT, "tests", "kicad", "creep_slot.kicad_pcb")
        stripped = bench.without_creepage(pcb, self.tmp)
        for board, args, code in [(pcb, [], 2), (pcb, ["--creepage-kicad"], 2),
                                  (pcb, ["--no-creepage"], 3), (stripped, [], 0)]:
            with self.subTest(board=board, args=args):
                proc = subprocess.run([os.environ["HD_BIN"], "--input", board, "--report", "-", "-q", "--timing"] + args,
                                      capture_output=True, text=True)
                self.assertEqual(proc.returncode, code, proc.stderr)
                report = json.loads(proc.stdout)
                self.assertEqual(report["complete"], code != 3)
                self.assertEqual(report["custom_rules"]["complete"], code != 3)
                self.assertEqual(report["counts"], {"creepage": 1} if code == 2 else {})
                rules = report["custom_rules"]["rules"]
                self.assertEqual([(r["name"], r["status"]) for r in rules],
                                 [] if not code else [("hv", "applied" if code == 2 else "not applied")])
                if code == 3:
                    self.assertIn("--no-creepage", rules[0]["why"][0])
                ok, _ = creepage_summary.checked_row("Pinned", "model", code, report, 1, 2, require_search=True)
                self.assertEqual(ok, code == 2)

    def test_no_creepage_runs_both_on_a_stripped_copy(self):
        with open(os.path.join(self.tmp, "b.kicad_dru"), "w") as f:
            f.write(DRU)
        with open(os.path.join(self.tmp, "b.kicad_pro"), "w") as f:
            f.write("{}")
        seen = {}
        base = self.fake_runner({"violations": []}, {"violations": []})

        def run(cmd, capture_output=True, text=True):
            if cmd[0] == "hd":
                seen["hd"] = cmd
            if cmd[1:3] == ["pcb", "drc"]:
                board = cmd[-1]
                stem = os.path.splitext(board)[0]
                seen["board"] = board
                seen["pro"] = os.path.exists(stem + ".kicad_pro")
                with open(stem + ".kicad_dru") as f:
                    seen["dru"] = f.read()
            return base(cmd)
        row = bench.bench_board(self.board, "hd", self.out, "kicad-cli", [], run, no_creepage=True)
        self.assertNotEqual(os.path.dirname(seen["board"]), self.tmp)   # a temporary copy
        self.assertEqual(os.path.basename(seen["board"]), "b.kicad_pcb")
        self.assertTrue(seen["pro"])
        self.assertNotIn("creepage (min", seen["dru"])
        # hyperdrc reads the same copy (the same rules as KiCad), not the board with a flag
        self.assertNotIn("--no-creepage", seen["hd"])
        self.assertEqual(seen["hd"][seen["hd"].index("--input") + 1], seen["board"])
        self.assertFalse(os.path.exists(os.path.dirname(seen["board"])))  # cleaned up
        self.assertEqual(row["kicad_rules"], "custom rules without creepage")
        with open(os.path.join(self.tmp, "b.kicad_dru")) as f:
            self.assertEqual(f.read(), DRU)                              # the original is untouched
        # a board with neither project nor rules still works
        os.remove(os.path.join(self.tmp, "b.kicad_dru"))
        os.remove(os.path.join(self.tmp, "b.kicad_pro"))
        seen.clear()
        base2 = self.fake_runner({"violations": []}, {"violations": []})
        bench.bench_board(self.board, "hd", self.out, "kicad-cli", [], base2, no_creepage=True)
        # hyperdrc alone: still the stripped copy, removed afterwards
        with open(os.path.join(self.tmp, "b.kicad_dru"), "w") as f:
            f.write(DRU)
        seen.clear()

        def alone(cmd, capture_output=True, text=True):
            seen["input"] = cmd[cmd.index("--input") + 1]
            with open(os.path.splitext(seen["input"])[0] + ".kicad_dru") as f:
                seen["dru"] = f.read()
            return base2(cmd)
        row = bench.bench_board(self.board, "hd", self.out, None, [], alone, no_creepage=True)
        self.assertNotIn("creepage (min", seen["dru"])
        self.assertFalse(os.path.exists(os.path.dirname(seen["input"])))
        self.assertNotIn("kicad_rules", row)

    def test_disallow_witnesses(self):
        scope = bench.checked_uuids("""(kicad_pcb
          (gr_line (layer F.Fab) (uuid line)) (barcode (uuid code)) (table (uuid tab))
          (footprint x (uuid f) (property "Reference" "X1" (uuid ref))
            (fp_rect (layer F.SilkS) (uuid rect)) (property "Hidden" "Y" (uuid h))))""")
        for uid in ("line", "rect", "code", "tab", "h", "ref"):
            self.assertTrue(bench.items_in_scope(scope, "items_not_allowed", [uid]))
        for uid in ("line", "rect"):
            self.assertTrue(bench.items_in_scope(scope, "clearance", [uid]))
        for uid in ("code", "tab", "h", "ref"):
            self.assertFalse(bench.items_in_scope(scope, "clearance", [uid]))
        self.assertEqual(scope.unmapped_fields, {"h"})

        def hit(uid="", desc=""):
            return {"type": "items_not_allowed", "severity": "error", "rule": "ban",
                    "description": "Items not allowed (rule 'ban')",
                    "items": [{"uuid": uid, "description": desc}] if uid else []}

        a = {"violations": [hit(), hit(), hit("random", "Value field of X1 (V)"), hit("ref"), hit("line")]}
        b = {"violations": [hit("f/Description"), hit("h"), hit("f/Value"), hit("ref"), hit("line")]}
        self.assertEqual(bench.compare_reports(a, b, scope)["both"], 5)
        b["violations"][1]["excluded"] = True
        self.assertEqual(bench.compare_reports(a, b, scope)["severity_diff"], 1)
        del b["violations"][1]["excluded"]
        self.assertEqual(bench.ledger(a, scope)["total"], 0)
        self.assertEqual(bench.ledger({"violations": [hit("unread")]}, scope)["total"], 1)
        keepout = dict(hit("unread"), description="Items not allowed")
        self.assertIsNone(bench.kicad_field(keepout, scope))
        a["violations"].pop(0)
        self.assertEqual(bench.compare_reports(a, b, scope)["extra"], 1)
        a["violations"][0]["severity"] = "warning"
        self.assertEqual(bench.compare_reports(a, b, scope)["severity_diff"], 1)
        b["violations"][1]["rule"] = "another"
        self.assertEqual(bench.compare_reports(a, b, scope)["extra"], 1)
        self.assertEqual(bench.compare_reports({"violations": [hit()]}, {}, scope)["missed"], 1)

    def test_hidden_fp_text_user_in_unmapped_fields(self):
        scope = bench.checked_uuids("""(kicad_pcb
          (footprint x (uuid f)
            (fp_text user "A" (layer F.SilkS) (hide yes) (uuid h_direct))
            (fp_text user "B" (layer F.SilkS) (uuid h_effects) (effects (font (size 1 1)) (hide yes)))
            (fp_text user "C" (layer F.SilkS) hide (uuid h_bare))
            (fp_text user "D" (layer F.SilkS) (uuid h_eff_bare) (effects (font (size 1 1)) hide))
            (fp_text user "E" (layer F.SilkS) (hide) (uuid h_empty))
            (fp_text user "F" (layer F.SilkS) (hide no) (uuid vis_no))
            (fp_text user "G" (layer F.SilkS) (hide yes) (effects (hide no)) (uuid vis_override))
            (fp_text user "hide" (layer F.SilkS) (uuid vis_word))
            (fp_text reference "R1" (layer F.SilkS) (hide yes) (uuid ref_hid))
            (fp_text value "10k" (layer F.SilkS) (hide yes) (uuid val_hid))))""")
        self.assertEqual(scope.unmapped_fields, {"h_direct", "h_effects", "h_bare", "h_eff_bare", "h_empty"})

        def hit(uid=""):
            return {"type": "items_not_allowed", "severity": "warning", "rule": "silk",
                    "description": "Items not allowed (rule 'silk')",
                    "items": [{"uuid": uid}] if uid else []}

        kicad = {"violations": [hit(), hit(), hit("vis_word"), hit("ref_hid")]}
        ours = {"violations": [hit("h_direct"), hit("h_effects"), hit("vis_word"), hit("ref_hid")]}
        res = bench.compare_reports(kicad, ours, scope)
        self.assertEqual((res["both"], res["missed"], res["extra"], res["severity_diff"]), (4, 0, 0, 0))

    def test_kicad_report_requires_all_lists_and_the_right_board(self):
        path = os.path.join(self.out, "b.kicad.json")

        def read(report):
            with open(path, "w") as f:
                json.dump(report, f)
            return bench.read_report(path, kicad_board=self.board)

        valid = kicad_report(self.board)
        self.assertEqual(read(valid), valid)
        missing = dict(type="missing_tuning_profile", severity="warning", items=[])
        with_profile = dict(valid, violations=[missing])
        self.assertEqual(read(with_profile), with_profile)
        with self.assertRaisesRegex(ValueError, "wrong item count"):
            read(dict(valid, violations=[dict(missing, items=[{"uuid": "p"}])]))
        for n in range(4):
            items = self.items("t1", "v1", "a1")[:n]
            report = dict(valid, violations=[{"type": bench.UNCOUPLED, "severity": "error", "items": items}])
            if n in (1, 2):
                self.assertEqual(read(report), report)
            else:
                with self.assertRaisesRegex(ValueError, "item count"):
                    read(report)
        anonymous = dict(valid, violations=[{"type": "generic_error", "severity": "error",
                                             "description": "stop (in drawing sheet)", "items": []}])
        self.assertEqual(read(anonymous), anonymous)
        single = {"type": "clearance", "severity": "error", "items": [{"uuid": self.ids["t1"]}]}
        with self.assertRaisesRegex(ValueError, "wrong item count"):
            read(dict(valid, violations=[single]))
        single["description"] = "Internal clearance violation (rule 'gap' clearance 0.2000 mm; actual 0.1000 mm)"
        self.assertEqual(read(dict(valid, violations=[single]))["violations"], [single])
        single["description"] = "Clearance violation (rule 'pour' clearance 0.2500 mm; actual 0.2000 mm)"
        single["items"][0]["description"] = "Zone [S] on F.Cu, priority 0"
        self.assertEqual(read(dict(valid, violations=[single]))["violations"], [single])
        missing = {"type": "items_not_allowed", "items": [], "severity": "warning"}
        with self.assertRaisesRegex(ValueError, "wrong item count"):
            read(dict(valid, violations=[missing]))
        missing["description"] = "Items not allowed (rule 'fields')"
        self.assertEqual(read(dict(valid, violations=[missing]))["violations"], [missing])
        for key in valid:
            partial = valid.copy()
            del partial[key]
            with self.subTest(missing=key), self.assertRaises(ValueError):
                read(partial)
        with self.assertRaisesRegex(ValueError, "requires a KiCad"):
            read(dict(valid, kicad_version="10.0.8"))
        for change in ({"source": "other.kicad_pcb"}, {"coordinate_units": "mil"},
                       {"included_severities": ["error", "warning", "warning"]},
                       {"ignored_checks": {}}, {"date": ""}):
            with self.subTest(change=change), self.assertRaises(ValueError):
                read(dict(valid, **change))
        for key in bench.KICAD_LISTS:
            for bad in (None, {}, [None], [{"type": "clearance", "items": []}],
                        [{"type": "clearance", "severity": "error", "items": [{}]}]):
                with self.subTest(key=key, bad=bad), self.assertRaisesRegex(ValueError, key):
                    read(dict(valid, **{key: bad}))
        # The number of items: one for a check of single items. An assertion can have none.
        one, two = [[{"uuid": self.ids[n]} for n in names] for names in (("t1",), ("t1", "t2"))]
        for kind, items, good in (("track_width", one, True), ("track_width", [], False), ("assertion_failure", one, True),
                                  ("assertion_failure", [], True), ("assertion_failure", two, False)):
            report = dict(valid, violations=[{"type": kind, "severity": "error", "items": items}])
            with self.subTest(kind=kind, items=len(items)):
                if good:
                    self.assertEqual(read(report), report)
                else:
                    with self.assertRaisesRegex(ValueError, "wrong item count"):
                        read(report)

    def test_zone_report_item_count(self):
        path = os.path.join(self.out, "b.kicad.json")
        zone = dict(type="zones_intersect", severity="error", items=[])
        for count in range(4):
            zone["items"] = [{"uuid": self.ids["t1"]}] * count
            with open(path, "w") as f:
                json.dump(dict(kicad_report(self.board), violations=[zone]), f)
            if count in (0, 1, 2):
                bench.read_report(path, kicad_board=self.board)
            else:
                with self.assertRaisesRegex(ValueError, "wrong item count"):
                    bench.read_report(path, kicad_board=self.board)

    def test_zone_counts_and_missing_identifiers(self):
        board = """(kicad_pcb (layers (0 F.Cu signal) (4 In1.Cu signal) (2 B.Cu signal))
                    (zone (uuid a) (layers *.Cu)) (zone (uuid b) (layers F&B.Cu))
                    (footprint X (zone (uuid x) (layers F&B.Cu)) (zone (uuid y) (layers *.Cu))))"""
        scope = bench.checked_uuids(board)

        def zone(ids, severity="error"):
            return dict(type="zones_intersect", items=[dict(uuid=i) for i in ids], severity=severity, layer="F.Cu")

        def check(k, h, both, missed=0, extra=0, severity=0, capped=0):
            result = bench.compare_reports(dict(violations=k), dict(violations=h), scope, board_text=board)
            for key, count in (("both", both), ("missed", missed), ("extra", extra),
                               ("severity_diff", severity), ("capped", capped)):
                self.assertEqual(result[key], count, key)

        a, b, blank, warn = zone("ab"), zone("yx"), zone(""), zone("xy", "warning")
        check([a, blank], [b, a], 2)
        check([a, b], [b, a], 2)
        check([a], [a, b], 1, extra=1)
        check([a, blank], [a], 1, missed=1)
        check([blank], [a], 0, missed=1, extra=1)
        check([blank], [zone("ax")], 0, missed=1, extra=1)
        check([blank, b], [b], 1, missed=1)
        back = dict(warn, layer="B.Cu")
        check([blank, b], [back, b], 2, severity=1)
        check([b, warn], [back, b], 2)
        check([a, a], [a], 1, missed=1)
        check([a], [a, dict(a, layer="B.Cu")], 1, extra=1)
        with mock.patch.dict(bench.KICAD_LIMITS, zones_intersect=1):
            check([a], [a, dict(a, layer="B.Cu")], 1, capped=1)
        check([zone("a")], [zone("ax")], 1)
        check([zone("a")], [zone("bx")], 0, missed=1, extra=1)
        check([zone("a")], [b], 0, missed=1, extra=1)
        check([zone("a")], [a], 0, missed=1, extra=1)
        check([a, zone("a"), blank], [a, b, zone("ax")], 3)
        with self.assertRaisesRegex(ValueError, "duplicate zone intersection"):
            check([a, a], [a, zone("ba")], 0)
        for layer in ("In1.Cu", "In2.Cu", ""):
            with self.subTest(layer=layer), self.assertRaisesRegex(ValueError, "shared enabled"):
                check([a], [dict(a, layer=layer)], 0)
        with self.assertRaisesRegex(ValueError, "duplicate zone identifier"):
            bench.zone_layers("(kicad_pcb (zone (uuid a)) (zone (uuid a)))")
        self.assertEqual(bench.zone_layers("(kicad_pcb (zone) (zone (tstamp t) (layer F.Cu)))")[0],
                         {"t": {"F.Cu"}})
        check([b], [warn], 1, severity=1)
        with self.assertRaisesRegex(ValueError, "invalid zone"):
            check([], [blank], 0)
        self.assertEqual(bench.ledger(dict(violations=[blank, a, b]), scope)["total"], 0)

    @unittest.skipUnless(os.environ.get("HD_BIN"), "HD_BIN not set")
    def test_zone_details_are_incomplete(self):
        path = os.path.join(ROOT, "tests", "kicad", "zone_tip.kicad_pcb")
        result = subprocess.run([os.environ["HD_BIN"], "--input", path, "--report", "-", "-q"],
                                capture_output=True, text=True)
        self.assertEqual(result.returncode, 3, result.stderr)
        report = json.loads(result.stdout)
        self.assertFalse(report["complete"])
        self.assertEqual(report["violations"], [])
        self.assertTrue(any(n.startswith("zones_intersect not fully checked: 2 zone pair(s)") for n in report["notes"]))
        self.assertEqual(report["stats"]["zone_pairs_unchecked"], 2)

    def test_uuid_case_in_board_and_reports(self):
        a, b = self.ids["t1"], self.ids["t2"]
        board = '(kicad_pcb (footprint "R" (uuid "%s") (pad "1" smd rect (uuid "%s"))))'
        scope = bench.checked_uuids(board % (a.upper(), b))
        self.assertEqual(scope, {a, b})
        # A time of KiCad 5 is the end of the id in KiCad's report.
        time = "00000000-0000-0000-0000-00005a3bc0d1"
        self.assertEqual(bench.checked_uuids('(kicad_pcb (via (tstamp 5A3BC0D1)) (via (uuid "ABC")))'), {time, "ABC"})
        self.assertEqual(bench.checked_uuids('(kicad_pcb (module M (tstamp 5A3BC0D1)))'), {time})
        for item in ('gr_text "x"', 'gr_line', 'table', 'barcode'):
            old = bench.checked_uuids('(kicad_pcb (%s (tstamp 5A3BC0D1)))' % item)
            self.assertEqual(old.disallow, {time})
            if item.startswith("gr_text"):
                self.assertEqual(old.text, {time})
        self.assertEqual(set(bench.board_pads('(kicad_pcb (module M (fp_text reference R1) (pad 1 smd rect (tstamp 5A3BC0D1))))')[0]), {time})

        def report(first, second, kicad=False):
            v = {"type": "clearance", "severity": "error", "items": [{"uuid": first}, {"uuid": second}]}
            path = os.path.join(self.tmp, "report.json")
            with open(path, "w") as f:
                json.dump(kicad_report(self.board, violations=[v]) if kicad else {"violations": [v]}, f)
            return bench.read_report(path, kicad_board=self.board if kicad else None)

        ours = report(a.upper(), b)
        for ki in (report(a, b, True), report(b.upper(), a.upper(), True)):
            self.assertEqual(bench.ledger(ki, scope)["total"], 0)
            self.assertEqual(bench.compare_reports(ki, ours, scope)["both"], 1)
            self.assertEqual(bench.compare_reports(ki, {"violations": []}, scope)["missed"], 1)
        with self.assertRaisesRegex(ValueError, "invalid UUID"):
            report(a, "G" + b[1:], True)

    def test_schematic_parity_on_both_sides(self):
        mismatch = "footprint_symbol_mismatch"
        kicad = {"violations": [], "schematic_parity": [
            {"type": mismatch, "severity": "warning", "description": "Value", "items": [{"uuid": self.ids["t1"]}]},
            {"type": "missing_footprint", "severity": "warning", "description": "Missing footprint R1 (1k)", "items": []},
            {"type": "missing_footprint", "severity": "warning", "description": "Missing footprint R2 (1k)", "items": []},
            {"type": "later_type", "severity": "error", "description": "", "items": []}]}
        ours = {"violations": [
            {"type": mismatch, "severity": "error", "message": "Value", "items": [{"uuid": self.ids["t1"]}]},
            {"type": "missing_footprint", "severity": "warning", "message": "Missing footprint R1 (1k)", "items": []},
            {"type": "missing_footprint", "severity": "warning", "message": "Missing footprint R2 (2k)", "items": []}]}
        base, calls = self.fake_runner(ours, kicad), []

        def run(cmd, capture_output=True, text=True):
            calls.append(cmd)
            if cmd[1:3] == ["pcb", "drc"]:
                calls.append(sorted(os.listdir(os.path.dirname(cmd[-1]))))
            return base(cmd)
        with open(os.path.join(self.tmp, "b.kicad_sch"), "w") as f:
            f.write("(kicad_sch)")
        row = bench.bench_board(self.board, "hd", self.out, "kicad-cli", [], run)
        netlist = os.path.join(self.out, "b.net")
        self.assertEqual(calls[0], ["kicad-cli", "sch", "export", "netlist", "--output", netlist,
                                    os.path.join(self.tmp, "b.kicad_sch")])
        self.assertEqual(calls[1][calls[1].index("--netlist") + 1], netlist)
        self.assertIn("--schematic-parity", calls[2])
        self.assertTrue(row["schematic_parity"])
        self.assertIn("netlist_s", row)
        c = row["compare"]
        self.assertEqual((c["both"], c["missed"], c["extra"], c["severity_diff"]), (2, 1, 1, 1))
        self.assertEqual(c["missed_items"], [("missing_footprint", ("Missing footprint R2 (1k)",))])
        self.assertEqual(row["ledger"]["by_type"], {"later_type": {"error": 1}})   # the compared ones are not in it

        # A saved report without parity findings still requires the schematic's netlist.
        for name, there in (("b.net", True), (None, False)):
            reports = tempfile.mkdtemp(dir=self.tmp)
            with open(os.path.join(reports, "b.kicad.json"), "w") as f:
                json.dump(kicad_report(self.board), f)
            if name:
                shutil.copyfile(netlist, os.path.join(reports, name))
            del calls[:]
            if not there:
                with self.assertRaisesRegex(RuntimeError, "missing netlist"):
                    bench.bench_board(self.board, "hd", self.out, None, [], run, kicad_reports=reports)
                self.assertEqual(calls, [])
                continue
            row = bench.bench_board(self.board, "hd", self.out, None, [], run, kicad_reports=reports)
            self.assertEqual([("--netlist" in cmd) for cmd in calls], [there])
            self.assertEqual(row["schematic_parity"], there)

        # Only the referenced sheets go into the copy.
        with open(os.path.join(self.tmp, "b.kicad_sch"), "w") as f:
            f.write('(kicad_sch (sheet (property "Sheetfile" "sheets/s.kicad_sch")))')

        for d in ("sheets", "b-backups", ".history"):
            os.makedirs(os.path.join(self.tmp, d))
            with open(os.path.join(self.tmp, d, "s.kicad_sch"), "w") as f:
                f.write("(kicad_sch)")
        del calls[:]
        bench.bench_board(self.board, "hd", self.out, "kicad-cli", [], run, no_creepage=True)
        self.assertEqual(calls[-1], ["b.kicad_pcb", "b.kicad_sch", "sheets"])

        # KiCad says nothing about parity: it could not get the netlist, and no finding is no answer
        with self.assertRaisesRegex(RuntimeError, "did not check the schematic parity"):
            bench.bench_board(self.board, "hd", self.out, "kicad-cli", [], self.fake_runner(ours, kicad, kicad_parity=False))

        self.assertFalse(os.path.exists(os.path.join(self.out, "b.kicad.json")))
        with self.assertRaisesRegex(RuntimeError, "no KiCad report"):
            bench.bench_board(self.board, "hd", self.out, runner=run, kicad_reports=self.out)

        for text in ("Saved DRC Report to schematic parity issues/b.json", "Found 0 schematic parity issues",
                     "Found 4 schematic parity issues extra", "Found 4 schematic parity issues\n" * 2):
            def wrong_count(cmd, **kwargs):
                proc = base(cmd, **kwargs)
                if cmd[1:3] == ["pcb", "drc"]:
                    proc.stdout = text
                return proc
            with self.assertRaisesRegex(RuntimeError, "did not check the schematic parity"):
                bench.bench_board(self.board, "hd", self.out, "kicad-cli", runner=wrong_count)
            with self.assertRaisesRegex(RuntimeError, "no KiCad report"):
                bench.bench_board(self.board, "hd", self.out, runner=run, kicad_reports=self.out)

        # hyperdrc alone, and a schematic kicad-cli can't read
        row = bench.bench_board(self.board, "hd", self.out, None, [], run)
        self.assertFalse(row["schematic_parity"])
        with self.assertRaisesRegex(RuntimeError, "wrote no netlist"):
            bench.export_netlist("kicad-cli", "b.kicad_sch", netlist, lambda *a, **k: Proc(3, err="no"))
        self.assertFalse(os.path.exists(netlist))

    def test_reused_output_cannot_supply_a_stale_netlist(self):
        schematic = os.path.join(self.tmp, "b.kicad_sch")
        netlist = os.path.join(self.out, "b.net")
        base = self.fake_runner({"violations": []}, {"violations": [], "schematic_parity": []})
        with open(schematic, "w") as f:
            f.write("(kicad_sch)")
        bench.bench_board(self.board, "hd", self.out, "kicad-cli", runner=base)
        self.assertTrue(os.path.isfile(netlist))
        os.remove(schematic)
        bench.bench_board(self.board, "hd", self.out, "kicad-cli", runner=base)
        self.assertFalse(os.path.exists(netlist))
        row = bench.bench_board(self.board, "hd", self.out, runner=base, kicad_reports=self.out)
        self.assertFalse(row["schematic_parity"])
        with open(os.path.join(self.out, "b.kicad.json"), "w") as f:
            json.dump(kicad_report(self.board, schematic_parity=[{"type": "missing_footprint", "severity": "error", "items": []}]), f)
        with self.assertRaisesRegex(RuntimeError, "missing netlist"):
            bench.bench_board(self.board, "hd", self.out, runner=base, kicad_reports=self.out)
        source = os.path.join(self.tmp, "b.net")
        with open(source, "w") as f:
            f.write("source netlist")
        with self.assertRaisesRegex(RuntimeError, "separate output directory"):
            bench.bench_board(self.board, "hd", self.tmp, "kicad-cli", runner=base)
        self.assertTrue(os.path.isfile(source))

    def test_missing_child_cannot_pass_live_or_saved_parity(self):
        from pathlib import Path
        root = Path(self.board).with_suffix(".kicad_sch")
        child = root.with_name("child.kicad_sch")
        base = self.fake_runner({"violations": []}, {"violations": []})
        for key in ("Sheetfile", "SHEETFILE", "Sheet file"):
            root.write_text('(kicad_sch (sheet (property "%s" "child.kicad_sch")))' % key)
            child.write_text("(kicad_sch)")
            for copied in (False, True):
                bench.bench_board(self.board, "hd", self.out, "kicad-cli", runner=base, no_creepage=copied)
            child.unlink()
            for saved in (self.out, None):
                with self.assertRaises(FileNotFoundError):
                    bench.bench_board(self.board, "hd", self.out, "kicad-cli", runner=base, kicad_reports=saved)
            self.assertFalse((Path(self.out) / "b.kicad.json").exists())
        child.write_text("(kicad_sch)")
        def changed(cmd, **kwargs):
            result = base(cmd, **kwargs)
            if cmd[1:3] == ["pcb", "drc"]:
                child.write_text("(kicad_sch (version 20250114))")
            return result
        with self.assertRaisesRegex(RuntimeError, "schematic changed"):
            bench.bench_board(self.board, "hd", self.out, "kicad-cli", runner=changed)

    def test_copy_sheets_preserves_relative_paths(self):
        from pathlib import Path
        project = Path(self.tmp) / "project"
        (project / ".hidden").mkdir(parents=True)
        board = project / "b.kicad_pcb"
        board.write_text("(kicad_pcb)")
        top = board.with_suffix(".kicad_sch")
        top.write_text('(kicad_sch (sheet (property "Sheetfile" ".hidden/a.kicad_sch")))')
        nested = project / ".hidden/a.kicad_sch"
        nested.write_text('(kicad_sch (sheet (property "Sheetfile" "../../shared.kicad_sch")))')
        shared = Path(self.tmp) / "shared.kicad_sch"
        shared.write_text("(kicad_sch)")
        copy = Path(bench.without_creepage(board, self.out))
        for path in (board, top, nested, shared):
            self.assertEqual((copy.parent / os.path.relpath(path, project)).read_bytes(), path.read_bytes())
        for name in ("/outside.kicad_sch", "C:/outside.kicad_sch", "$VAR/file.kicad_sch", "legacy.sch",
                     "missing.kicad_sch", "absent/file.kicad_sch", "../" * 100 + "outside.kicad_sch"):
            nested.write_text('(kicad_sch (sheet (property "Sheetfile" "%s")))' % name)
            with self.assertRaises((ValueError, OSError)):
                bench.without_creepage(board, self.out)
        for broken in ("(kicad_sch (sheet))", "(other)", "("):
            nested.write_text(broken)
            with self.assertRaises(ValueError):
                bench.without_creepage(board, self.out)
        self.assertEqual(shared.read_text(), "(kicad_sch)")

    def test_schematic_of(self):
        self.assertIsNone(bench.schematic_of(self.board))
        for ext in (".sch", ".kicad_sch"):          # the new format first
            with open(os.path.join(self.tmp, "b" + ext), "w"):
                pass
            self.assertEqual(bench.schematic_of(self.board), os.path.join(self.tmp, "b" + ext))

    def test_a_project_with_a_groove_width(self):
        # KiCad uses the width only with its advanced option on: both checkers then use it.
        pro = os.path.splitext(self.board)[0] + ".kicad_pro"

        def project(text):
            with open(pro, "w") as f:
                f.write(text)
        width = '{"board": {"design_settings": {"rules": {"min_groove_width": %s}}}}'
        self.assertEqual(bench.groove_width(os.path.join(self.tmp, "none.kicad_pcb")), 0)
        for value, want in (("0.2", 0.2), ("25", 25), ("0", 0), ("-1", 0), ("25.1", 0), ('"0.2"', 0), ("true", 0), ("null", 0)):
            project(width % value)
            self.assertEqual(bench.groove_width(self.board), want)
            expected = "--creepage-kicad-groove" if want else "--creepage-kicad"
            self.assertEqual(bench.creepage_model(self.board), expected)
            self.assertIn(expected, bench.kicad_report_options(self.board))
        for text in ("{", "[]", '{"board": {}}'):
            project(text)
            self.assertEqual(bench.groove_width(self.board), 0)
        homes, models = [], []

        def runner(cmd, env=None, **kw):
            report = cmd[cmd.index("--output" if "--output" in cmd else "--report") + 1]
            with open(report, "w") as f:
                f.write("{}")
            if "--output" not in cmd:
                models.append([a for a in cmd if a.startswith("--creepage")])
            elif env is None:
                homes.append(None)
            else:
                homes.append(env["KICAD_CONFIG_HOME"])
                self.assertEqual(env.get("PATH"), os.environ.get("PATH"))
                with open(os.path.join(homes[-1], "10.0", "kicad_advanced")) as f:
                    self.assertEqual(f.read(), "EnableCreepageSlot=1\n")
            return Proc(0)
        for value in ("0", "0.2"):
            project(width % value)
            bench.run_kicad("kicad-cli", self.board, os.path.join(self.out, "k.json"), runner)
            bench.run_hyperdrc("hd", self.board, os.path.join(self.out, "h.json"), runner=runner)
        self.assertIsNone(homes[0])
        self.assertFalse(os.path.exists(homes[1]))      # removed after
        self.assertEqual(models, [["--creepage-kicad"], ["--creepage-kicad-groove"]])

    def test_stale_reports_never_stand_in(self):
        stale = os.path.join(self.out, "b.hyperdrc.json")
        with open(stale, "w") as f:
            json.dump({"violations": []}, f)
        # hyperdrc "succeeds" without writing: the old report must not be used
        with self.assertRaises(RuntimeError):
            bench.run_hyperdrc("hd", self.board, stale, runner=lambda *a, **k: Proc(0))
        self.assertFalse(os.path.exists(stale))
        krep = os.path.join(self.out, "b.kicad.json")
        with open(krep, "w") as f:
            f.write("{}")
        with self.assertRaises(RuntimeError):
            bench.run_kicad("kicad-cli", self.board, krep, runner=lambda *a, **k: Proc(1))

    def test_failures(self):
        with self.assertRaises(RuntimeError):
            bench.bench_board(self.board, "hd", self.out, None, [], self.fake_runner({}, {}, hd_rc=1))
        with self.assertRaises(RuntimeError):
            bench.bench_board(self.board, "hd", self.out, "kicad-cli", [],
                              self.fake_runner({"violations": []}, {}, kicad_writes=False))

    def test_main(self):
        ours = {"seconds": 0.001, "counts": {}, "violations": []}
        kicad = {"violations": [{"type": "clearance", "severity": "error", "items": self.items("t1", "t2")}]}
        js = os.path.join(self.tmp, "r.json")
        out, err = io.StringIO(), io.StringIO()
        old = os.environ.get("KICAD_CLI")
        os.environ["KICAD_CLI"] = "kicad-cli"
        try:
            with redirect_stdout(out), redirect_stderr(err):
                rc = bench.main([self.board, "--hyperdrc", "hd", "--out", self.out, "--json", js, "--max-missed", "0",
                                 "--", "--threads", "1"], runner=self.fake_runner(ours, kicad, hd_rc=0))
            self.assertEqual(rc, 1)  # one missed finding, none allowed
            self.assertIn("missed 1 KiCad findings", err.getvalue())
            self.assertIn("What KiCad finds that HyperDRC doesn't check:", out.getvalue())
            self.assertIn("| (none) | | 0 | 0 |", out.getvalue())
            with open(js) as f:
                saved = json.load(f)["rows"][0]
            self.assertEqual(saved["compare"]["missed"], 1)
            self.assertEqual(saved["ledger"]["total"], 0)
            with redirect_stdout(io.StringIO()):
                rc = bench.main([self.board, "--hyperdrc", "hd", "--out", self.out, "--no-creepage"],
                                runner=self.fake_runner(ours, kicad, hd_rc=0))
            self.assertEqual(rc, 0)
            # An extra finding against --max-extra 0: exit 1; with room for it: 0.
            extra = {"seconds": 0.001, "counts": {}, "violations": [
                {"type": "clearance", "severity": "error", "items": self.items("t1", "v1")}]}
            err = io.StringIO()
            with redirect_stdout(io.StringIO()), redirect_stderr(err):
                rc = bench.main([self.board, "--hyperdrc", "hd", "--out", self.out, "--max-extra", "0"],
                                runner=self.fake_runner(extra, {"violations": []}, hd_rc=2))
            self.assertEqual(rc, 1)
            self.assertIn("1 extra findings (allowed 0)", err.getvalue())
            with redirect_stdout(io.StringIO()), redirect_stderr(io.StringIO()):
                rc = bench.main([self.board, "--hyperdrc", "hd", "--out", self.out, "--max-extra", "1"],
                                runner=self.fake_runner(extra, {"violations": []}, hd_rc=2))
            self.assertEqual(rc, 0)
            out = io.StringIO()
            with redirect_stdout(out):  # a board that fails: exit 1, row has the error
                rc = bench.main([self.board, "--hyperdrc", "hd", "--out", self.out, "--no-kicad"],
                                runner=self.fake_runner(ours, kicad, hd_rc=1))
            self.assertEqual(rc, 1)
            self.assertNotIn("What KiCad finds", out.getvalue())  # no KiCad: no ledger
        finally:
            if old is None:
                del os.environ["KICAD_CLI"]
            else:
                os.environ["KICAD_CLI"] = old

    def test_severity_limit(self):
        items = self.items("t1", "t2")
        kicad = {"violations": [{"type": "clearance", "severity": "error", "items": items}]}
        ours = {"violations": [{"type": "clearance", "severity": "warning", "items": items}]}
        with mock.patch.object(bench, "find_kicad_cli", return_value="kicad-cli"):
            for limit, expected in ((0, 1), (1, 0)):
                err = io.StringIO()
                with redirect_stdout(io.StringIO()), redirect_stderr(err):
                    rc = bench.main([self.board, "--hyperdrc", "hd", "--out", self.out, "--max-missed", "0",
                                     "--max-extra", "0", "--max-severity-diff", str(limit)],
                                    runner=self.fake_runner(ours, kicad))
                self.assertEqual(rc, expected)
                if expected:
                    self.assertIn("severity differences: 1 (allowed 0)", err.getvalue())

    def test_box_probe_cache_binds_geometry_rules_and_report(self):
        path = os.path.join(self.tmp, "board.kicad.json")
        stem = os.path.splitext(self.board)[0]
        with open(path, "w") as f:
            f.write("{}")
        for ext in (".kicad_pro", ".kicad_dru"):
            with open(stem + ext, "w") as f:
                f.write(ext)
        row = {"type": "shorting_items", "severity": "error",
               "items": [{"uuid": "bf7dacf2-9953-598e-94b5-425d6e1f4a91"},
                         {"uuid": "cdad645c-735f-525e-9ad0-c70651c5fb3b"}]}

        def runner(cmd, **kw):
            target = cmd[-1]
            with open(target) as f:
                self.assertEqual(f.read(), "point")
            for ext in (".kicad_pro", ".kicad_dru"):
                with open(os.path.splitext(target)[0] + ext) as f:
                    self.assertEqual(f.read(), ext)
            with open(cmd[cmd.index("--output") + 1], "w") as f:
                json.dump(kicad_report(target, violations=[row]), f)
            return subprocess.CompletedProcess(cmd, 0)

        def check(source="board", probe="point", cli=None):
            return bench.check_box_probe(self.board, source, probe, path, cli, runner)

        self.assertEqual(check(), [])
        self.assertEqual(check(cli="test-cli"), [row])
        self.assertEqual(check(), [row])
        self.assertEqual(check("changed box"), [])
        self.assertEqual(check("# comment\nboard"), [])
        self.assertEqual(check(probe="moved probe"), [])
        for fpath in (stem + ".kicad_pro", stem + ".kicad_dru", path):
            with open(fpath, "a") as f:
                f.write(" ")
            self.assertEqual(check(), [])
            with open(fpath, "r+") as f:
                f.truncate(os.stat(fpath).st_size - 1)

        with open(path + ".box-check.json", "w") as f:
            f.write("[]")
        self.assertEqual(check(), [])

    def test_kicad_reports_made_earlier(self):
        ours = {"seconds": 0.001, "counts": {}, "violations": [
            {"type": "clearance", "severity": "error", "items": self.items("t1", "t2")}]}
        reports = os.path.join(self.tmp, "kicad")
        os.makedirs(reports)
        with open(os.path.join(reports, "b.kicad.json"), "w") as f:
            json.dump(kicad_report(self.board, violations=ours["violations"]), f)

        def no_kicad(cmd, capture_output=True, text=True):
            self.assertNotEqual(cmd[1:3], ["pcb", "drc"])
            return self.fake_runner(ours, {}, hd_rc=2)(cmd)
        row = bench.bench_board(self.board, "hd", self.out, None, [], no_kicad, kicad_reports=reports)
        self.assertEqual((row["compare"]["both"], row["compare"]["severity_diff"]), (1, 0))
        self.assertEqual(row["kicad_rules"], "report made earlier")
        self.assertNotIn("kicad_s", row)
        with self.assertRaises(RuntimeError):
            bench.bench_board(self.board, "hd", self.out, None, [], no_kicad, kicad_reports=self.tmp)
        # main: no kicad-cli needed, and the extras allowlist is applied
        allow = os.path.join(self.tmp, "allow.json")
        with open(allow, "w") as f:
            json.dump({"boards": {"b": 1}}, f)
        old_cli = os.environ.pop("KICAD_CLI", None)
        try:
            err = io.StringIO()
            with redirect_stdout(io.StringIO()), redirect_stderr(err):
                rc = bench.main([self.board, "--hyperdrc", "hd", "--out", self.out, "--kicad-reports", reports,
                                 "--expected-extras", allow], runner=no_kicad)
            self.assertEqual(rc, 0)
            self.assertIn("fewer than the 1 allowed", err.getvalue())
            with open(allow, "w") as f:
                json.dump({"boards": {}}, f)
            ours["violations"].append({"type": "clearance", "severity": "error", "items": self.items("t1", "a1")})
            err = io.StringIO()
            with redirect_stdout(io.StringIO()), redirect_stderr(err):
                rc = bench.main([self.board, "--hyperdrc", "hd", "--out", self.out, "--kicad-reports", reports,
                                 "--expected-extras", allow], runner=no_kicad)
            self.assertEqual(rc, 1)
            self.assertIn("b: 1 extra findings (allowed 0)", err.getvalue())
        finally:
            if old_cli is not None:
                os.environ["KICAD_CLI"] = old_cli

    def test_main_usage_errors(self):
        with redirect_stderr(io.StringIO()), self.assertRaises(SystemExit):
            bench.main(["--hyperdrc", "hd"])
        old_path, old_cli = os.environ.get("PATH", ""), os.environ.pop("KICAD_CLI", None)
        os.environ["PATH"] = self.tmp  # no kicad-cli anywhere
        try:
            with redirect_stderr(io.StringIO()), self.assertRaises(SystemExit):
                bench.main([self.board, "--hyperdrc", "hd"])
        finally:
            os.environ["PATH"] = old_path
            if old_cli is not None:
                os.environ["KICAD_CLI"] = old_cli

    def test_demo_boards_and_kicad_cli_lookup(self):
        root = os.path.join(self.tmp, "demos")
        os.makedirs(os.path.join(root, "video"))
        open(os.path.join(root, "video", "video.kicad_pcb"), "w").close()
        self.assertEqual(bench.demo_boards([os.path.join(self.tmp, "none"), root]),
                         [os.path.join(root, "video/video.kicad_pcb")])
        self.assertEqual(bench.demo_boards([os.path.join(self.tmp, "none")]), [])
        self.assertEqual(bench.find_kicad_cli({"KICAD_CLI": "/x/kicad-cli"}), "/x/kicad-cli")
        self.assertEqual(bench.find_kicad_cli({}, which=lambda n: "/usr/bin/" + n), "/usr/bin/kicad-cli")

    @unittest.skipUnless(os.environ.get("HD_BIN"), "HD_BIN not set")
    def test_drawing_and_invalid_rule_file_diagnostics(self):
        for name, complete, errors, counts in (
                ("drawing_context", False, 0, {"track_dangling": 1}),
                ("rule_nested_name", False, 1, {"track_dangling": 1}),
                ("rule_variable_syntax", False, 1, {"track_dangling": 1}),
                ("text_leader_rules", False, 0, {"text_height": 1}),
                ("rule_nonfootprint", False, 1, {"track_dangling": 1}),
                ("text_legacy", True, 0, {"items_not_allowed": 3, "unresolved_variable": 2}),
                ("text_visibility", True, 0, {"items_not_allowed": 3}),
                ("text_slash", True, 0, {"items_not_allowed": 1}),
                ("rule_file_selectors", False, 5, {"track_dangling": 1}),
                ("rule_file_units", False, 5, {"track_dangling": 2, "track_width": 1}),
                ("text_indirect", True, 0, {"unresolved_variable": 3}),
                ("text_pad_fields", True, 0, {"unresolved_variable": 2}),
                ("physical_drawings", True, 0, {"clearance": 3, "items_not_allowed": 1, "via_dangling": 1})):
            with self.subTest(name=name):
                pcb = os.path.join(ROOT, "tests", "kicad", name + ".kicad_pcb")
                result = subprocess.run([os.environ["HD_BIN"], "--input", pcb, "--report", "-", "-q"],
                                        capture_output=True, text=True)
                self.assertEqual(result.returncode, 2, result.stderr)
                report = json.loads(result.stdout)
                self.assertEqual(report["complete"], complete)
                self.assertEqual(report["counts"], counts)
                if name in ("text_pad_fields", "text_indirect"):
                    continue
                custom = report["custom_rules"]
                self.assertEqual(custom["complete"], complete)
                self.assertEqual(len(custom["errors"]), errors)
                if errors:
                    self.assertTrue(all(rule["status"] == "not applied" for rule in custom["rules"]))
                if name == "rule_file_units":
                    # KiCad limits the 3000 mm value to the largest signed 32-bit distance.
                    self.assertEqual([e.split(":")[0] for e in custom["errors"]],
                                     ["line 3", "line 4", "line 5", "line 7", "line 8"])
                if name == "drawing_context":
                    self.assertEqual([rule["status"] for rule in custom["rules"]],
                                     ["applied", "applied", "not applied"])
                    for message in ("physical clearance selects an item type",
                                    "area conditions need unsupported text"):
                        self.assertTrue(any(message in note for note in report["notes"]))

    @unittest.skipUnless(os.environ.get("HD_BIN"), "HD_BIN not set")
    def test_glyph_cache_does_not_supply_physical_geometry(self):
        with mock.patch.object(sys, "path", [os.path.join(ROOT, "tests", "kicad")] + sys.path):
            import make_boards
        for cache in ("saved", "stale", "missing"):
            b = make_boards.glyph_rules()
            if cache == "stale":
                b.items = [s.replace('render_cache "I"', 'render_cache "X"') for s in b.items]
            if cache == "missing":
                b.items = [s.split(" (render_cache")[0] + ")" if " (render_cache" in s else s for s in b.items]
            b.write(self.tmp)
            path = os.path.join(self.tmp, b.name + ".kicad_pcb")
            result = subprocess.run([os.environ["HD_BIN"], "--input", path, "--report", "-", "-q"],
                                    capture_output=True, text=True)
            self.assertEqual(result.returncode, 2, (cache, result.stderr))
            data = json.loads(result.stdout)
            self.assertFalse(data["complete"])
            self.assertTrue(data["custom_rules"]["complete"])
            self.assertTrue(any("physical clearance not fully checked" in n for n in data["notes"]))
            self.assertEqual(data["stats"]["text_thickness_unchecked"], int(cache != "saved"))
            expected = {"generic_warning": 1, "items_not_allowed": 7, "clearance": 1}
            if cache == "saved":
                expected["text_thickness"] = 1
            self.assertEqual(data["counts"], expected)

    @unittest.skipUnless(os.environ.get("HD_BIN"), "HD_BIN not set")
    def test_physical_findings_keep_both_drill_directions_and_each_zone_segment(self):
        # The normal comparison uses sets. Also check the number of reports
        # for each pair and each single item, including repeated findings.
        def findings(report):
            return sorted((v["type"], v["severity"], sorted(i["uuid"] for i in v["items"]))
                          for v in report["violations"] if v["type"] in bench.PHYSICAL_TYPES.values())

        cli = bench.find_kicad_cli()
        for name, count in (("physical", 19), ("physical_zones", 12), ("physical_ignore", 2),
                            ("physical_fab", 1), ("physical_islands", 6), ("physical_drill_ignore", 1),
                            ("physical_inner", 21), ("physical_large_arc", 15), ("physical_search", 4)):
            with self.subTest(name=name):
                pcb = os.path.join(ROOT, "tests", "kicad", name + ".kicad_pcb")
                bench.bench_board(pcb, os.environ["HD_BIN"], self.out, cli)
                report = bench.read_report(os.path.join(self.out, name + ".hyperdrc.json"))
                if name in ("physical_inner", "physical_large_arc"):
                    # A rule selects the silk layer with the footprint reference text.
                    self.assertFalse(report["complete"])
                    self.assertTrue(any("physical clearance not fully checked" in note for note in report["notes"]))
                else:
                    self.assertTrue(report["complete"])
                self.assertEqual(len(findings(report)), count)
                if name == "physical_large_arc":
                    # A short and a physical clearance can name the same two items.
                    self.assertEqual(sum(v["type"] == "shorting_items" for v in report["violations"]), 7)
                    self.assertEqual(sum(v.get("rule") == "test" for v in report["violations"]), 15)
                if cli:
                    oracle = bench.read_report(os.path.join(self.out, name + ".kicad.json"), kicad_board=pcb)
                    self.assertEqual(findings(report), findings(oracle))

    @unittest.skipUnless(os.environ.get("HD_BIN"), "HD_BIN not set")
    def test_creepage_project_tolerance(self):
        with mock.patch.object(sys, "path", [os.path.join(ROOT, "tests", "kicad")] + sys.path):
            import make_boards
        cli = bench.find_kicad_cli()
        # KiCad 10.0.9 finds the same four pairs at both tolerances on the
        # round walls board. Only the distance between A1 and B1 changes.
        for make, fine, coarse in ((make_boards.creep_round_walls, 4, 4),
                                   (make_boards.creep_edge_copper, 2, 3),
                                   (make_boards.creep_zero_tracks, 2, 2)):
            for error, count in ((0.001, fine), (0.05, coarse)):
                with self.subTest(board=make.__name__, max_error=error):
                    board = make()
                    board.rules["max_error"] = error
                    board.write(self.tmp)
                    pcb = os.path.join(self.tmp, board.name + ".kicad_pcb")
                    row = bench.bench_board(pcb, os.environ["HD_BIN"], self.out, cli)
                    report = bench.read_report(os.path.join(self.out, board.name + ".hyperdrc.json"))
                    self.assertTrue(report["complete"])
                    findings = bench.hyperdrc_creepage(report)
                    self.assertEqual(len(findings), count)
                    if make is make_boards.creep_round_walls:
                        gap, = [d for nets, _, d, _ in findings if nets == ("A1", "B1")]
                        self.assertAlmostEqual(gap, 1.7521 if error == 0.001 else 1.6149, delta=bench.CREEPAGE_TOL_MM)
                    if cli:
                        comparison = row["compare"]
                        self.assertEqual(comparison["by_type"]["creepage"]["both"], count)
                        for key in ("missed", "extra", "capped", "severity_diff"):
                            self.assertEqual(comparison[key], 0, key)

    @unittest.skipUnless(os.environ.get("HD_BIN"), "HD_BIN not set")
    def test_hole_and_creepage_ties(self):
        with mock.patch.object(sys, "path", [os.path.join(ROOT, "tests", "kicad")] + sys.path):
            import make_boards
        for make in (make_boards.hole_ties, make_boards.creep_ties):
            board = make()
            board.write(self.tmp)
            pcb = os.path.join(self.tmp, board.name + ".kicad_pcb")
            result = subprocess.run([os.environ["HD_BIN"], "--input", pcb, "--report", "-", "-q",
                                     "--all-track-errors", "--creepage-kicad"], capture_output=True, text=True)
            self.assertEqual(result.returncode, 2, (board.name, result.stderr))
            data = json.loads(result.stdout)
            self.assertTrue(data["complete"], board.name)
            if make is make_boards.hole_ties:
                holes = [v["actual"] for v in data["violations"] if v["type"] == "hole_to_hole"]
                self.assertEqual(sorted(holes), [0, 0] + [0.299499] * 4)
                self.assertEqual(sum(v["type"] == "holes_co_located" for v in data["violations"]), 1)
            else:
                nets = [pair for pair, _, _, _ in bench.hyperdrc_creepage(data)]
                self.assertCountEqual(nets, [("A0", "B0"), ("C0", "D0"), ("E0", "F0"), ("E1", "F1"),
                                             ("G0", "H0"), ("I0", "J0"), ("K0", "L0")])

    @unittest.skipUnless(os.environ.get("HD_BIN"), "HD_BIN not set")
    def test_polygon_ties(self):
        with mock.patch.object(sys, "path", [os.path.join(ROOT, "tests", "kicad")] + sys.path):
            import make_boards
        for make, expected in [(make_boards.polygon_ties, 9), (make_boards.zone_ties, 2)]:
            board = make()
            board.write(self.tmp)
            pcb = os.path.join(self.tmp, board.name + ".kicad_pcb")
            result = subprocess.run([os.environ["HD_BIN"], "--input", pcb, "--report", "-", "-q", "--all-track-errors"],
                                    capture_output=True, text=True)
            self.assertEqual(result.returncode, 2, (board.name, result.stderr))
            data = json.loads(result.stdout)
            self.assertTrue(data["complete"], board.name)
            self.assertEqual(sum(v["type"] == "clearance" for v in data["violations"]), expected, board.name)

    @unittest.skipUnless(os.environ.get("HD_BIN"), "HD_BIN not set")
    def test_arc_geometry(self):
        with mock.patch.object(sys, "path", [os.path.join(ROOT, "tests", "kicad")] + sys.path):
            import make_boards
        for make in make_boards.ARC_BOARDS:
            b = make()
            b.write(self.tmp)
            pcb = os.path.join(self.tmp, b.name + ".kicad_pcb")
            result = subprocess.run([os.environ["HD_BIN"], "--input", pcb, "--report", "-", "-q", "--all-track-errors"],
                                    capture_output=True, text=True)
            self.assertEqual(result.returncode, 2, (b.name, result.stderr))
            data = json.loads(result.stdout)
            self.assertTrue(data["complete"], b.name)
            findings = [v for v in data["violations"] if v["type"] in ("copper_edge_clearance", "shorting_items", "clearance")]
            self.assertTrue(findings, b.name)
            if b.name == "arc_ties":
                # Only the reversed routed arc keeps its width below the chord limit.
                probes = [i["net"] for v in findings if v["type"] == "clearance" for i in v["items"]
                          if i["kind"] == "track" and i["net"].startswith("probe")]
                self.assertCountEqual(probes, ["probe0_0"] + [f"probe{row}_{col}" for row in range(3) for col in range(2, 6)])
                drills = [i["net"] for v in data["violations"] if v["type"] == "hole_clearance"
                          for i in v["items"] if i["kind"] == "arc"]
                self.assertCountEqual(drills, [f"{kind}{col}" for kind in ("hole", "via") for col in (0, 2, 3, 4, 5)])
                self.assertEqual(sum(v["type"] == "shorting_items" for v in findings), 6)
            if b.name == "round_edge_via":
                # Only the shifted via and the original track violate the edge rule.
                self.assertCountEqual([v["type"] for v in findings], ["copper_edge_clearance"] * 2)
                lines = b.pcb().splitlines()
                copper = [lines[i["line"] - 1] for v in findings for i in v["items"] if i["kind"] != "edge"]
                self.assertEqual(len(copper), 2)
                self.assertTrue(any("(at 65.575584 43.189807)" in line for line in copper))
                self.assertTrue(any("(start 0.513711 1.514918)" in line for line in copper))
            if b.name == "legacy_arc_copper":
                probes = [item["net"] for v in findings for item in v["items"] if item["kind"] == "track"]
                self.assertCountEqual(probes, ["probe0_0", "probe0_1", "probe0_4", "probe0_5",
                                               "probe1_2", "probe1_3", "probe2_7", "probe2_8",
                                               "probe3_0", "probe3_1", "probe3_2", "probe3_3", "probe3_4", "probe3_5"])
                self.assertEqual([v["type"] for v in findings], ["clearance"] * 14)
            if b.name == "polygon_arc":
                self.assertAlmostEqual(findings[0]["actual"], 0.1992, delta=0.00005)
            if b.name == "bezier_edge":
                gaps = sorted(v["actual"] for v in findings)
                self.assertEqual(gaps, [0.152863, 0.192863])

    @unittest.skipUnless(bench.find_kicad_cli(), "kicad-cli not installed")
    def test_box_probe_needs_copper_at_the_contact(self):
        with mock.patch.object(sys, "path", [os.path.join(ROOT, "tests", "kicad")] + sys.path):
            import make_boards
        board = make_boards.Board("point").outline(0, 0, 150, 80)
        candidates, positives = {}, set()
        for y, left, right, x in [(10, 23, 27, 25), (20, 23, 127, 25), (30, 73, 77, 25),
                                  (40, 23, 27, 25), (50, 23, 27, 24.01), (60, 23, 27, 25)]:
            # GetDrawPos applies the left margin only to left-justified text.
            margins = "(margins 3 0 0 0)" if y in (40, 60) else ""
            justify = "(justify left)" if y == 40 else ""
            a, b = board.uuid(), board.uuid()
            board.raw(f'(gr_text_box "I" (start {left} {y-2}) (end {right} {y+2}) (layer "F.Cu") '
                      f'(uuid "{a}") {margins} (effects (font (size 1.5 1.5) (thickness 0.2)) {justify}))')
            board.track(24, y, 26, y, 0.1, "F.Cu", "probe", uid=b)
            box = {"uuid": a, "description": "PCB text box 'I' on F.Cu", "pos": {"x": left, "y": y-2}}
            track = {"uuid": b, "description": "Track [probe] on F.Cu, length 0.0000 mm", "pos": {"x": x, "y": y}}
            probe = f'(segment (start {x} {y}) (end {x} {y}) (width 0.1) (layer "F.Cu") (net 1) (uuid "{b}"))'
            ids = tuple(sorted((a, b)))
            candidates[ids] = b, probe, track, box, "error"
            if y in (10, 60):
                positives.add(ids)

        # The text extends beyond the box. A rectangle test rejects this real short.
        a, b = board.uuid(), board.uuid()
        board.raw(f'(gr_text_box "abcdef" (start 68 67) (end 72 73) (angle 0) (border no) '
                  f'(stroke (width 0.1) (type solid)) (margins 0.3 0.4 0.5 0.6) (layer "F.Cu") '
                  f'(uuid "{a}") (effects (font (size 1.3 1.2) (thickness 0.16))))')
        board.track(67.205, 68.5, 67.205, 71.5, 0.1, "F.Cu", "probe", uid=b)
        short = {"items": [{"kind": "track", "uuid": b, "net": "probe", "layer": "F.Cu"},
                           {"kind": "text", "uuid": a, "net": "", "layer": "F.Cu"}],
                 "severity": "error", "layer": "F.Cu", "rule": "", "pos": [67.216786, 70.28356], "gap": -0.106428}
        clearance = {"description": "Clearance violation ( clearance 0.2000 mm; actual 0.0000 mm)",
                     "items": [{"uuid": a, "description": "PCB text box 'abcdef' on F.Cu", "pos": {"x": 68, "y": 67}},
                               {"uuid": b, "description": "Track [probe] on F.Cu, length 3.0000 mm",
                                "pos": {"x": 67.205, "y": 68.5}}]}
        ids = tuple(sorted((a, b)))
        candidates[ids] = bench.box_probe_track(short, clearance, {"F.Cu": "F.Cu"}, *bench.box_contact_index(board.pcb()))
        self.assertIsNotNone(candidates[ids])
        positives.add(ids)
        board.write(self.tmp)
        pcb = os.path.join(self.tmp, "point.kicad_pcb")
        report = os.path.join(self.out, "point.kicad.json")
        cli = bench.find_kicad_cli()
        bench.run_kicad(cli, pcb, report)

        def check(probe):
            source = board.pcb()
            hits = bench.check_box_probe(pcb, source, probe, report, cli)
            self.assertEqual(bench.check_box_probe(pcb, source, probe, report, None), hits)
            for old, new in (("(end 27 12)", "(end 28 12)"), ("(margins 3", "(margins 4")):
                self.assertIn(old, source)
                self.assertEqual(bench.check_box_probe(pcb, source.replace(old, new), probe, report, None), [])
            return hits

        self.assertEqual(bench.confirmed_box_contacts(board.pcb(), candidates, check), positives)

    @unittest.skipUnless(os.environ.get("HD_BIN"), "HD_BIN not set")
    @unittest.skipUnless(bench.find_kicad_cli(), "kicad-cli not installed")
    def test_short_limit_on_copper_text_boxes(self):
        with mock.patch.object(sys, "path", [os.path.join(ROOT, "tests", "kicad")] + sys.path):
            import make_boards
        for count, end in ((190, 1), (210, 1), (210, -0.15)):
            board = make_boards.Board(f"box{count}" + ("_tiny" if end < 0 else ""))
            board.outline(0, 0, 220, 150)
            for i in range(count):
                x, y = 5 + i % 20 * 10, 5 + i // 20 * 10
                board.raw(f'(gr_text_box "I" (start {x-2} {y-2}) (end {x+2} {y+2}) (layer "F.Cu") '
                          f'(uuid "{board.uuid()}") (effects (font (size 1.5 1.5) (thickness 0.2))))')
                # At -0.15 the stroke of I overlaps the end by 1 nm.
                board.track(x - 1, y, x + end, y, 0.1, "F.Cu", "probe")
            board.write(self.tmp)
            pcb = os.path.join(self.tmp, board.name + ".kicad_pcb")
            row = bench.bench_board(pcb, os.environ["HD_BIN"], self.out, bench.find_kicad_cli())
            c = row["compare"]
            self.assertEqual(row["hyperdrc_counts"]["shorting_items"], count)
            self.assertEqual((c["missed"], c["extra"], c["severity_diff"]), (0, 0, 0))
            if end < 0:
                with open(os.path.join(self.out, board.name + ".hyperdrc.json")) as f:
                    gaps = {v["gap"] for v in json.load(f)["violations"] if v["type"] == "shorting_items"}
                self.assertEqual(gaps, {-1e-6})
            shorts = c["by_type"]["shorting_items"]
            self.assertEqual((shorts["both"], shorts["capped"]), (min(count, 199), max(0, count - 199)))
            with open(os.path.join(self.out, board.name + ".kicad.json")) as f:
                n = sum(v["type"] == "clearance" for v in json.load(f)["violations"])
            self.assertEqual(n, len(c.get("clearances_after_short_limit", [])))
            cached = bench.bench_board(pcb, os.environ["HD_BIN"], self.out, kicad_reports=self.out)
            self.assertEqual(cached["compare"], c)
            if n:
                os.unlink(os.path.join(self.out, board.name + ".kicad.json.box-check.json"))
                unverified = bench.bench_board(pcb, os.environ["HD_BIN"], self.out, kicad_reports=self.out)
                self.assertEqual(unverified["compare"]["missed"], n)

    @unittest.skipUnless(os.environ.get("HD_BIN"), "HD_BIN not set")
    def test_zone_connections_fail_closed(self):
        with mock.patch.object(sys, "path", [os.path.join(ROOT, "tests", "kicad")] + sys.path):
            import make_boards as m
        for item in ("custom pad", "rounded primitive", "unknown fill", "line"):
            b = m.Board("unchecked_zone")
            b.outline(-5, -5, 8, 5)
            if item in ("unknown fill", "line"):
                m.smd_pad(b, "P", 0, 0, 1, 1, "GND")
                if item == "line":
                    b.raw('(gr_line (start 1 0) (end 3 0) (stroke (width 0.2) (type solid)) (layer "F.Cu"))')
                else:
                    b.raw('(gr_rect (start 1 0) (end 3 1) (fill) (stroke (width 0.2) (type solid)) (layer "F.Cu"))')
            else:
                # A line joins the anchor. A rounded rectangle still lacks an exact outline.
                primitive = ("(gr_line (start 0 0) (end 1 0) (width 0.2))" if item == "custom pad" else
                             "(gr_rect (start 0 0) (end 1 1) (radius 0.1) (width 0) (fill yes))")
                m.smd_pad(b, "P", 0, 0, 1, 1, "GND", shape="custom",
                          extra=" (options (clearance outline) (anchor circle))"
                                f" (primitives {primitive})")
            b.raw(m.filled_zone(b, "GND", "F.Cu", [(-2, -2, 2, 2)]).replace("connect_pads yes", "connect_pads"))
            b.write(self.tmp)
            result = subprocess.run([os.environ["HD_BIN"], "--input", os.path.join(self.tmp, b.name + ".kicad_pcb"),
                                     "--report", "-", "-q"], capture_output=True, text=True)
            report = json.loads(result.stdout)
            if item == "custom pad":
                self.assertEqual(result.returncode, 0, result.stderr)
                self.assertTrue(report["complete"], report["notes"])
                self.assertEqual(report["counts"], {})
                continue
            if item == "line":
                # The board line has no net. It overlaps the GND fill.
                self.assertEqual(result.returncode, 2, result.stderr)
                self.assertTrue(report["complete"], report["notes"])
                self.assertEqual(report["counts"], {"clearance": 1})
                continue
            self.assertEqual(result.returncode, 3, result.stderr)
            self.assertFalse(report["complete"])
            check = "zone connections" if item == "unknown fill" else "starved_thermal"
            self.assertIn(check + " not fully checked", " ".join(report["notes"]))

    @unittest.skipUnless(os.environ.get("HD_BIN"), "HD_BIN not set")
    @unittest.skipUnless(bench.find_kicad_cli(), "kicad-cli not installed")
    def test_short_limit_on_overlapping_pads(self):
        with mock.patch.object(sys, "path", [os.path.join(ROOT, "tests", "kicad")] + sys.path):
            import make_boards
        board = make_boards.many_shorts()
        board.write(self.tmp)
        pcb = os.path.join(self.tmp, board.name + ".kicad_pcb")
        row = bench.bench_board(pcb, os.environ["HD_BIN"], self.out, bench.find_kicad_cli())
        c = row["compare"]
        # The reference labels also overlap. All three types reach the limit of 199.
        for kind in ("shorting_items", "solder_mask_bridge"):
            self.assertEqual((c["by_type"][kind]["both"], c["by_type"][kind]["capped"]), (199, 31))
            self.assertEqual(row["hyperdrc_counts"][kind], 230)
        self.assertEqual((c["missed"], c["extra"], c["severity_diff"]), (0, 0, 0))
        self.assertEqual(c["by_type"]["silk_overlap"]["both"], 199)
        with open(os.path.join(self.out, board.name + ".kicad.json")) as f:
            report = json.load(f)
        clearances = [v for v in report["violations"] if v["type"] == "clearance"]
        self.assertEqual(len(clearances), len(c.get("clearances_after_short_limit", [])))
        self.assertLessEqual(len(clearances), 31)

    @unittest.skipUnless(os.environ.get("HD_BIN"), "HD_BIN not set")
    def test_net_propagation_with_and_without_a_pad(self):
        # Keep the two original boards. KiCad can select either net on those boards.
        # A pad must remove the ambiguity without changing the findings in HyperDRC.
        sys.path.insert(0, os.path.join(ROOT, "tests", "kicad"))
        import make_boards
        for make, kind, nets, gap in (
            (make_boards.fuzz_found, "clearance", {"+5V", "GND"}, 0.1),
            (make_boards.creep_renet, "creepage", {"D_N", "N1"}, 1.475),
        ):
            for with_pad in (False, True):
                with self.subTest(board=make.__name__, with_pad=with_pad):
                    board = make(with_net_pad=with_pad)
                    board.write(self.tmp)
                    pcb = os.path.join(self.tmp, board.name + ".kicad_pcb")
                    report = os.path.join(self.tmp, "report.json")
                    bench.run_hyperdrc(os.environ["HD_BIN"], pcb, report)
                    with open(report, encoding="utf-8") as f:
                        data = json.load(f)
                    self.assertEqual(any("memory layout" in n for n in data["notes"]), not with_pad)
                    finding, = [v for v in data["violations"] if v["type"] == kind]
                    self.assertEqual({i["net"] for i in finding["items"]}, nets)
                    self.assertAlmostEqual(finding["actual"], gap)

    @unittest.skipUnless(os.environ.get("HD_BIN"), "HD_BIN not set")
    def test_board_on_standard_input_with_real_hyperdrc(self):
        # Through a real pipe: the binary's own standard input. CR LF and a control-Z must
        # arrive unchanged on Windows too, and the text is larger than a pipe's buffer.
        with open(self.board, "rb") as f:
            text = f.read().replace(b"\r\n", b"\n").rstrip()
        self.assertTrue(text.endswith(b")"))
        text = text[:-1] + b'(gr_text "\x1a' + b"x" * 300000 + b'" (at 0 0) (layer "F.SilkS")))\n'
        text = text.replace(b"\n", b"\r\n")
        board = os.path.join(self.tmp, "piped.kicad_pcb")
        with open(board, "wb") as f:
            f.write(text)
        reports = []
        for name, data in ((board, None), ("-", text)):
            report = os.path.join(self.tmp, "piped%d.json" % len(reports))
            p = subprocess.run([os.environ["HD_BIN"], "--input", name, "--no-project", "--report", report, "-q"],
                               input=data, capture_output=True, timeout=120)
            self.assertEqual((p.returncode, p.stderr), (2, b""))
            with open(report, "rb") as f:
                reports.append([line for line in f.read().split(b"\n")
                                if not line.startswith((b'  "source": ', b'  "seconds": '))])
        self.assertEqual(reports[0], reports[1])
        for data in (b"", text[:-5]):
            p = subprocess.run([os.environ["HD_BIN"], "--input", "-", "--no-project"], input=data, capture_output=True, timeout=120)
            self.assertEqual((p.returncode, p.stdout), (1, b""))
            self.assertIn(b"standard input: ", p.stderr)

    @unittest.skipUnless(os.environ.get("HD_BIN"), "HD_BIN not set")
    def test_creepage_table_stdout_matches_binary_file(self):
        board = os.path.join(ROOT, "tests", "kicad", "creep_table_labels.kicad_pcb")
        table = os.path.join(self.tmp, "review.csv")
        cmd = [os.environ["HD_BIN"], "--input", board, "-q", "--creepage-table"]
        for dest in (table, "-"):
            p = subprocess.run(cmd + [dest], capture_output=True, timeout=120)
            self.assertEqual(p.returncode, 2, p.stderr)
        with open(table, "rb") as f:
            self.assertEqual(p.stdout, f.read())
        self.assertNotIn(b"\r", p.stdout)
        self.assertIn(b'\n"phase, gap","A,1",', p.stdout)
        self.assertTrue(p.stdout.endswith(b"\n"))

    @unittest.skipUnless(os.environ.get("HD_BIN") and os.name == "posix", "needs HD_BIN and POSIX pipes")
    def test_creepage_table_reports_closed_pipe(self):
        reader, writer = os.pipe()
        os.close(reader)
        with os.fdopen(writer, "wb") as pipe:
            p = subprocess.run([os.environ["HD_BIN"], "--input", self.board, "--creepage-table", "-"],
                               stdout=pipe, stderr=subprocess.PIPE, timeout=120)
        self.assertEqual(p.returncode, 1)
        self.assertIn(b"cannot write --creepage-table to stdout", p.stderr)

    @unittest.skipUnless(os.environ.get("HD_BIN"), "HD_BIN not set")
    def test_end_to_end_with_real_hyperdrc(self):
        row = bench.bench_board(self.board, os.environ["HD_BIN"], self.out, None)
        self.assertEqual(row["hyperdrc_counts"].get("clearance"), 1)
        with open(os.path.join(self.out, "b.hyperdrc.json")) as f:
            found = bench.hyperdrc_findings(json.load(f))
        self.assertIn(("clearance", (self.ids["t1"], self.ids["t2"])), found)
        # the stage times came through, every stage
        self.assertEqual(set(row["hyperdrc_timing"]), {"total", "map_file", "scan", "parse", "build_board",
                                                       "read_fills", "read_rules", "read_netlist", "connectivity",
                                                       "area_classes", "schematic_parity",
                                                       "build_shapes", "broad_phase", "narrow_phase", "zones",
                                                       "single_item_checks", "dangling", "courtyards", "keepouts", "creepage", "sort", "write"})



# The checker writes every counter even when all checks ran.
ALL_CHECKS = {"checked": sorted(bench.TYPES), "not_checked": []}
NO_EXCLUSIONS = {"in_project": 0, "excluded": 0, "unconfirmed": 0}
CHECKED = {"mask_faces_unchecked": 0, "zones_not_checked": 0, "net_lengths_unchecked": 0, "pair_gaps_unchecked": 0,
           "pair_lengths_unchecked": 0, "track_lengths_unchecked": 0,
           "track_joints_unchecked": 0, "annular_widths_unchecked": 0, "parity_unchecked": 0,
           "pads_not_checked": 0, "net_ties_not_checked": 0, "courtyards_not_checked": 0,
           "items_not_checked": 0, "copper_graphics_not_checked": 0, "text_thickness_unchecked": 0,
           "text_variables_unchecked": 0, "disallow_unchecked": 0, "physical_unchecked": 0, "outline_unchecked": 0,
           "connection_width_unchecked": 0, "zone_pairs_unchecked": 0, "sliver_layers_unchecked": 0}


class SeededTests(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.table = private_summary.Path(tmp.name) / "hyperdrc-defects.json"
        self.board = private_summary.Path(ROOT, "tests", "kicad", "empty_rule_name.kicad_pcb")
        self.text = self.board.read_text(encoding="utf-8")
        self.track = next(line.strip() for line in self.text.splitlines() if "(segment (start 4 6)" in line)
        self.uid = "c2323c22-6b6f-475e-b94d-6551de287ac6"
        self.via = ('(via (at 4 6.55) (size 0.6) (drill 0.3) (layers "F.Cu" "B.Cu") '
                    '(net 4) (uuid "%s"))' % self.uid)
        gap = dict(type="clearance", rule="Clearance violation ( clearance 0.2000 mm)")
        thin = dict(type="track_width", rule="Track width (board setup constraints min width 0.2000 mm)")
        self.rows = [dict(kind="clearance", at=[x, 6.55], before="", after=self.via.replace("at 4", "at %s" % x),
                          hyperdrc=gap, kicad=gap) for x in (4, 12)]
        self.rows.append(dict(kind="track_width", at=[4, 6], before=self.track,
                              after=self.track.replace("width 0.25", "width 0.1"), hyperdrc=thin, kicad=thin))
        self.table.write_text(json.dumps(self.rows), encoding="utf-8")

    @unittest.skipUnless(os.environ.get("HD_BIN") and shutil.which("kicad-cli"), "needs both checkers")
    def test_public_defects(self):
        if not bench.kicad_version.compare(bench.kicad_version.recorded(), bench.kicad_version.installed_text())[0]:
            self.skipTest("needs the KiCad release that CI uses")
        # Both limits come from the project. Omit the custom rules because KiCad
        # can move an unrelated too_many_vias finding between vias on each run.
        board = self.table.parent / self.board.name
        shutil.copyfile(self.board, board)
        shutil.copyfile(self.board.with_suffix(".kicad_pro"), board.with_suffix(".kicad_pro"))
        hd_bin = str(Path(os.environ["HD_BIN"]).resolve())
        actual = subprocess.run

        def run(cmd, **kwargs):
            if cmd[0] == "build/hyperdrc":
                cmd = [hd_bin, *cmd[1:]]
            return actual(cmd, **kwargs)

        with mock.patch.object(subprocess, "run", side_effect=run):
            ok, summary = private_summary.seeded(board, self.table)
        self.assertTrue(ok, summary)
        self.assertIn("KiCad via effects 4.", summary)
        self.assertEqual(board.read_text(encoding="utf-8"), self.text)

    def test_table(self):
        self.assertEqual(private_summary.defect_table(self.table), self.rows)
        for data in ("[", "{}", "[]", "[null]", '[{"at":0,"at":1}]', json.dumps(self.rows[1:]), json.dumps(self.rows * 2)):
            self.table.write_text(data, encoding="utf-8")
            with self.assertRaises((ValueError, TypeError)):
                private_summary.defect_table(self.table)
        for change in (dict(kind="other"), dict(extra=True), dict(after=1), dict(at={}), dict(at=[0]), dict(at=[0, False]),
                       dict(at=[0, float("nan")]), dict(at=[0, 0.0000001]), dict(at=[1e12, 0]),
                       dict(kicad={}), dict(hyperdrc=dict(type="track_width", rule="test")),
                       dict(kicad=dict(type="clearance", rule=" ")), dict(kicad=dict(type="clearance", rule=1))):
            self.table.write_text(json.dumps([dict(self.rows[0], **change), *self.rows[1:]]), encoding="utf-8")
            with self.assertRaises((ValueError, KeyError, TypeError)):
                private_summary.defect_table(self.table)

    def test_injection(self):
        via, _, thin = self.rows
        changed, uid = private_summary.inject(self.text, via)
        self.assertEqual(uid, self.uid)
        self.assertIn(self.via, changed)
        changed, uid = private_summary.inject(self.text, thin)
        self.assertIn(thin["after"], changed)
        self.assertNotIn(self.track, changed)
        self.assertIn(uid, self.track)
        for row in (dict(via, before=self.track), dict(via, at=[1, 2]), dict(via, after=self.via * 2),
                    dict(via, after=self.via.replace("net 4", "net 0")),
                    dict(via, after=self.via.replace(self.uid, uid)),
                    dict(thin, before="missing"), dict(thin, after=self.track),
                    dict(thin, after=self.track.replace("0.25", "0.3")),
                    dict(thin, after=thin["after"].replace("net 1", "net 2")),
                    dict(thin, before=via["after"]), dict(thin, kind="open_connection")):
            with self.assertRaises(ValueError):
                private_summary.inject(self.text, row)
        with self.assertRaises(ValueError):
            private_summary.inject(self.text + self.via, dict(thin, before=self.via))

    def test_new_findings_only(self):
        row = self.rows[0]
        rule = row["kicad"]["rule"]
        finding = private_summary.Finding("clearance", rule, ((self.uid, (4000000, 6550000)),))
        base = Counter([finding])
        for dx, dy, ok in ((0, 0, True), (1, 0, True), (-0.6, 0.8, True),
                           (1.000001, 0, False), (0.6, 0.800001, False)):
            case = dict(row, at=[4 + dx, round(6.55 + dy, 6)])
            for tool in ("hyperdrc", "kicad"):
                hit, count, delta = private_summary.check_delta(base, base + base, case, tool, self.uid)
                self.assertEqual((hit, count, bool(delta)), (ok, 0, not ok))
        for current in (base, Counter(), Counter([finding._replace(rule="other")]),
                        Counter([finding._replace(kind="track_width")])):
            self.assertFalse(private_summary.check_delta(base, current, row, "kicad", self.uid)[0])
        self.assertFalse(private_summary.check_delta(base, base + base, row, "kicad", "other")[0])
        extra = finding._replace(kind="via_dangling")
        effects = [extra, extra._replace(kind="dangling_via"), extra._replace(kind="unconnected_items")]
        unrelated = extra._replace(items=(("other", (0, 0)),))
        current = Counter([finding, *effects, unrelated, unrelated])
        hit, n, delta = private_summary.check_delta(Counter(), current, row, "kicad", self.uid)
        self.assertTrue(hit)
        self.assertEqual(n, 3)
        self.assertEqual(delta, {("+", "via_dangling", rule, ((0, 0),)): 2})
        _, n, delta = private_summary.check_delta(current, base, row, "kicad", self.uid)
        self.assertEqual(delta, {("-", "via_dangling", rule, ((0, 0),)): 2})

    def test_compare_other_changes(self):
        case = self.rows[0]
        hit = private_summary.Finding("clearance", case["kicad"]["rule"], ((self.uid, (4000000, 6550000)),))
        extra = private_summary.Finding("track_width", "rule", (("track", (1000000, 0)),))
        clean = Counter([extra])
        current = Counter([hit])
        _, _, removed = private_summary.check_delta(clean, current, case, "kicad", self.uid)
        self.assertEqual(removed, {("-", "track_width", "rule", ((1000000, 0),)): 1})
        for other in (extra, extra._replace(kind="clearance"), extra._replace(rule="different"),
                      extra._replace(items=(("track", (1000001, 0)),))):
            _, _, delta = private_summary.check_delta(Counter(), Counter([hit, other]), case, "hyperdrc", self.uid)
            self.assertNotEqual(delta, removed)
            self.assertEqual(delta == {("+", "track_width", "rule", ((1000000, 0),)): 1}, other == extra)

    def test_kicad_only(self):
        prop = '(property "Test" "old")'
        field = dict(kind="schematic_field", at=[1, 2], before=prop, after=prop.replace("old", "new"),
                     kicad=dict(type="footprint_symbol_field_mismatch", rule="field"))
        opened = dict(kind="open_connection", at=[1, 2], before=self.track, after="",
                      kicad=dict(type="unconnected_items", rule="open"))
        self.table.write_text(json.dumps([*self.rows, field, opened]), encoding="utf-8")
        self.assertEqual(private_summary.defect_table(self.table)[-2:], [field, opened])
        with self.assertRaises(ValueError):
            private_summary.inject(prop, dict(field, after=prop.replace("Test", "Name")))
        empty = {"hyperdrc": Counter(), "kicad": Counter()}
        with mock.patch.object(private_summary, "reports", side_effect=[(empty, None)] * 4 +
                               [({"kicad": Counter()}, None)] * 2) as reports:
            ok, summary = private_summary.seeded(self.board, self.table)
            self.assertFalse(ok)
            self.assertIn("HyperDRC misses 3. KiCad misses 5.", summary)
            self.assertTrue(all(call.args[1] for call in reports.call_args_list))
        for case in (field, opened):
            with mock.patch.object(bench, "run_kicad") as run, mock.patch.object(bench, "read_report") as read, \
                    mock.patch.object(private_summary, "run_private") as hd:
                def check(cli, board, path, **kwargs):
                    self.assertIn("--schematic-parity", kwargs["extra"])
                    self.assertNotIn(case["before"], private_summary.Path(board).read_text(encoding="utf-8"))

                run.side_effect = check
                board = self.table.with_suffix(".kicad_pcb")
                board.write_text(self.text.replace(self.track, prop + self.track), encoding="utf-8")
                item = dict(uuid=self.uid, pos=dict(x=1, y=2))
                f = dict(type=case["kicad"]["type"], description=case["kicad"]["rule"], severity="error", items=[item])
                section = "schematic_parity" if case == field else "unconnected_items"
                read.return_value = kicad_report(board, **{section: [f]})
                result, uid = private_summary.reports(board, True, case)
                hd.assert_not_called()
                self.assertEqual(set(result), {"kicad"})
                self.assertTrue(private_summary.check_delta(Counter(), result["kicad"],
                                                            case, "kicad", uid)[0])

    def test_bad_findings(self):
        f = dict(type="clearance", description="test", items=[], severity="warning")
        for change in (dict(excluded=1), dict(description=""), dict(severity="unknown"),
                       dict(items=[dict(uuid=self.uid, pos=dict(x=float("inf"), y=0))])):
            with self.assertRaises(ValueError):
                private_summary.findings(kicad_report("test", violations=[dict(f, **change)]))
        self.assertFalse(private_summary.findings(kicad_report("test", violations=[
            dict(f, excluded=True), dict(f, type="lib_footprint_issues")])))
        unknown = dict(f, items=[dict(uuid="outside")])
        self.assertFalse(private_summary.findings(kicad_report("test", violations=[unknown]), set()))

    def test_private_runner_environment(self):
        allowed = {key: key.lower() for key in ("PATH", "HOME", "SYSTEMROOT", "TMPDIR", "TEMP", "TMP")}
        with mock.patch.dict(os.environ, allowed, clear=True, MPS_REPO_TOKEN="private", GITHUB_TOKEN="private"), \
                mock.patch.object(subprocess, "run", return_value=Proc()) as run:
            private_summary.run_private(["kicad-cli"])
            self.assertEqual(run.call_args.kwargs["env"], allowed)

    def test_private_runner_forwards_only_the_kicad_config(self):
        supplied = {"KICAD_CONFIG_HOME": "temporary", "PATH": "other", "UNRELATED": "value"}
        with mock.patch.dict(os.environ, {"PATH": "local", "KICAD_CONFIG_HOME": "user", "UNRELATED": "value"}, clear=True), \
                mock.patch.object(subprocess, "run", return_value=Proc()) as run:
            private_summary.run_private(["kicad-cli"], env=supplied)
            self.assertEqual(run.call_args.kwargs["env"], {"PATH": "local", "KICAD_CONFIG_HOME": "temporary"})
            private_summary.run_private(["kicad-cli"], env=None)
            self.assertEqual(run.call_args.kwargs["env"], {"PATH": "local"})

    def test_private_runner_captures_both_streams(self):
        with mock.patch.object(subprocess, "run", return_value=Proc()) as run:
            for stream in ("stdout", "stderr"):
                for target in (None, sys.stdout, subprocess.PIPE):
                    with self.subTest(stream=stream, target=target), self.assertRaises(ValueError):
                        private_summary.run_private(["kicad-cli"], **{stream: target})
            run.assert_not_called()
            for options in ({}, dict(capture_output=False, text=False), dict(capture_output=True, text=True)):
                private_summary.run_private(["kicad-cli"], **options)
                self.assertIs(run.call_args.kwargs["capture_output"], True)
                self.assertIs(run.call_args.kwargs["text"], True)

    def test_failures_and_privacy(self):
        secret = "PRIVATE-NET " + self.uid + " 6.55"
        board = self.table.with_suffix(".kicad_pcb")
        board.write_text(self.text, encoding="utf-8")
        board.with_suffix(".kicad_dru").write_text('(version 1) (rule "test" (constraint creepage (min 1mm)))',
                                                  encoding="utf-8")
        paths, calls = [], []

        def run(cmd, **kwargs):
            hd = cmd[0] == "build/hyperdrc"
            tool = "hyperdrc" if hd else "kicad"
            copy = private_summary.Path(cmd[cmd.index("--input") + 1] if hd else cmd[-1])
            paths.append(copy.parent)
            calls.append((tool, kwargs["timeout"], "MPS_REPO_TOKEN" in kwargs["env"],
                          "creepage" in copy.with_suffix(".kicad_dru").read_text(encoding="utf-8")))
            path = private_summary.Path(cmd[cmd.index("--report" if hd else "--output") + 1])
            text = copy.read_text(encoding="utf-8")
            item = dict(uuid=self.uid, pos=dict(x=4, y=6.55), description=secret)
            other = dict(item, uuid="806d1a20-2f42-5a38-8710-f9e9d7ffd883")
            f = dict(type="clearance", description=self.rows[0][tool]["rule"], items=[item, other], severity="error")
            records = []
            print(secret)
            print(secret, file=sys.stderr)
            if text != self.text:
                if failure == tool + " timeout":
                    raise subprocess.TimeoutExpired(cmd, 300, stderr=secret)
                if failure == tool + " missing":
                    return Proc()
                if failure == "diagnostic":
                    return Proc(err=secret)
                if failure not in (tool, "both"):
                    if self.track not in text:
                        item.update(uuid="806d1a20-2f42-5a38-8710-f9e9d7ffd883", pos=dict(x=4, y=6))
                        f.update(type="track_width", description=self.rows[-1][tool]["rule"], items=[item])
                    elif "(at 12 6.55)" in text:
                        item["pos"]["x"] = 12
                    records.append(f)
                if failure == "unexpected" and not hd:
                    records.append(f)
                if failure == "cap" and not hd:
                    records *= 499
            path.write_text(json.dumps(kicad_report(copy, violations=records)), encoding="utf-8")
            if failure == tool + " error":
                return Proc(1, secret)
            return Proc(2 if hd and records else 0, secret)

        for failure in (None, "hyperdrc", "kicad", "both", "unexpected", "diagnostic", "cap",
                        "hyperdrc error", "hyperdrc timeout", "hyperdrc missing",
                        "kicad error", "kicad timeout", "kicad missing"):
            paths.clear()
            calls.clear()
            out = io.StringIO()
            with self.subTest(failure=failure), redirect_stdout(out), redirect_stderr(out), \
                    mock.patch.object(private_summary.Path, "rglob", return_value=[board]), \
                    mock.patch.object(private_summary, "defect_table", return_value=self.rows), \
                    mock.patch.dict(os.environ, MPS_REPO_TOKEN=secret), mock.patch.object(subprocess, "run", side_effect=run):
                self.assertEqual(private_summary.main("seeded"), int(bool(failure)))
            self.assertTrue(paths)
            self.assertTrue(all(not path.exists() for path in paths))
            self.assertTrue(all(call[1:] == (300, False, False) for call in calls))
            self.assertEqual(board.read_text(encoding="utf-8"), self.text)
            if failure in (None, "hyperdrc", "kicad", "both", "unexpected"):
                self.assertEqual(len(set(paths)), 4)
                self.assertEqual(paths[::2], paths[1::2])
                self.assertEqual(out.getvalue(), "### Live\nCases 3. HyperDRC misses %d. KiCad misses %d. "
                                 "KiCad via effects 0. Other differences %d.\n" %
                                 (3 if failure in ("hyperdrc", "both") else 0,
                                  3 if failure in ("kicad", "both") else 0, 3 if failure == "unexpected" else 0))
            else:
                self.assertEqual(out.getvalue(), "Live check failed.\n")


class PrivateSummaryTests(unittest.TestCase):
    @unittest.skipUnless(os.environ.get("HD_BIN"), "HD_BIN not set")
    def test_exclusion_reports_in_both_models(self):
        # No severity filter or baseline. The checker returns 2 only for active findings.
        for name, code, excluded, uncertain, active, creepage in [
                ("class_exclusions", 2, 8, 0, 5, 0),
                ("empty_rule_name", 2, 0, 0, 16, 0),
                ("tuning", 2, 0, 0, 10, 0),
                ("zone_query_severity", 2, 0, 1, 4, 0), ("zone_query_layers", 2, 0, 1, 5, 0),
                ("zone_query_order", 2, 0, 1, 4, 0), ("zone_query_marker", 2, 0, 1, 2, 0),
                ("exclusion_pads", 2, 24, 0, 50, 0), ("severity_exclusion", 0, 1, 0, 0, 0),
                ("exclusions", 2, 15, 0, 43, 0), ("severities", 2, 1, 0, 2, 0),
                ("exclusion_creepage_tie", 2, 0, 1, 2, 1)]:
            board = os.path.join(ROOT, "tests", "kicad", name + ".kicad_pcb")
            for model, args in creepage_summary.MODES:
                with self.subTest(board=name, model=model):
                    proc = subprocess.run([os.environ["HD_BIN"], "--input", board, "--report", "-", "-q", "--timing", *args],
                                          capture_output=True, text=True)
                    self.assertEqual(proc.returncode, code)
                    report = json.loads(proc.stdout)
                    self.assertEqual(report["exclusions"]["excluded"], excluded)
                    self.assertEqual(report["exclusions"]["unconfirmed"], uncertain)
                    self.assertEqual(sum(report["counts"].values()), active)
                    self.assertTrue(private_summary.complete(report, code))
                    self.assertFalse(private_summary.complete(report, 2 - code))
                    ok, line = creepage_summary.checked_row("Public", model, code, report, 1, 2)
                    self.assertTrue(ok)
                    self.assertEqual(line.split("|")[3].strip(), str(creepage))
                    self.assertNotIn(name, line)

    @unittest.skipUnless(os.environ.get("HD_BIN"), "HD_BIN not set")
    def test_summary_requires_every_check_even_if_no_finding_was_removed(self):
        board = os.path.join(ROOT, "tests", "kicad", "class_exclusions.kicad_pcb")
        for options in ([], ["--skip", "creepage"], ["--max-per-type", "100"], ["--severity-all"]):
            with self.subTest(options=options):
                proc = subprocess.run([os.environ["HD_BIN"], "--input", board, "--report", "-", "-q", *options],
                                      capture_output=True, text=True)
                self.assertEqual(proc.returncode, 2)
                report = json.loads(proc.stdout)
                self.assertEqual(report["complete"], "--skip" not in options)
                self.assertEqual(sum(report["counts"].values()), 13 if "--severity-all" in options else 5)
                self.assertEqual(private_summary.complete(report, proc.returncode), not options)

    @unittest.skipUnless(os.environ.get("HD_BIN"), "HD_BIN not set")
    def test_project_marker_and_unconfirmed_zone_rule(self):
        board = private_summary.Path(ROOT, "tests", "kicad", "zone_query_severity.kicad_pcb")
        project = json.loads(board.with_suffix(".kicad_pro").read_text(encoding="utf-8"))
        track = "15984483-e590-5bc1-a0e5-dc915f32a682"
        nil = "00000000-0000-0000-0000-000000000000"
        with tempfile.TemporaryDirectory() as folder:
            path = private_summary.Path(folder, "test.kicad_pro")
            for shift in (0, 1):  # Move the track marker by one nm. The zone must stay active.
                marker = f"track_dangling|{14000000 + shift}|7220500|{track}|{nil}"
                project["board"]["design_settings"]["drc_exclusions"] = [[marker, "test"]]
                path.write_text(json.dumps(project), encoding="utf-8")
                proc = subprocess.run([os.environ["HD_BIN"], "--input", board, "--project", path, "--report", "-", "-q"],
                                      capture_output=True, text=True)
                self.assertEqual(proc.returncode, 2)
                report = json.loads(proc.stdout)
                self.assertTrue(private_summary.complete(report, 2))
                self.assertEqual(report["exclusions"], dict(in_project=1, excluded=1 - shift, unconfirmed=1))
                self.assertEqual(report["counts"].get("track_dangling", 0), shift)
                self.assertEqual(report["counts"]["items_not_allowed"], 1)
                zone, = [v for v in report["violations"] if v.get("exclusion_unconfirmed")]
                self.assertEqual(zone["exclusion_rule_index"], 1)
                self.assertEqual(report["custom_rules"]["rules"][1]["severity"], "exclusion")
                self.assertFalse(zone.get("excluded"))

    @unittest.skipUnless(os.environ.get("HD_BIN"), "HD_BIN not set")
    def test_zone_rule_index_distinguishes_repeated_and_empty_names(self):
        board = private_summary.Path(ROOT, "tests", "kicad", "zone_query_severity.kicad_pcb")
        version, query, deny = board.with_suffix(".kicad_dru").read_text(encoding="utf-8").splitlines()
        with tempfile.TemporaryDirectory() as folder:
            path = private_summary.Path(folder, "names.kicad_dru")
            for name, index in (("force", 1), ('""', 0)):
                rules = [query.replace("rule q ", f"rule {name} ")]
                rules.insert(index, deny.replace("rule force ", f"rule {name} "))
                path.write_text("\n".join([version, *rules]) + "\n", encoding="utf-8")
                proc = subprocess.run([os.environ["HD_BIN"], "--input", board, "--rules", path, "--report", "-", "-q"],
                                      capture_output=True, text=True)
                self.assertEqual(proc.returncode, 2)
                report = json.loads(proc.stdout)
                zone, = [v for v in report["violations"] if v.get("exclusion_unconfirmed")]
                self.assertEqual(zone["exclusion_rule_index"], index)
                self.assertEqual(zone["rule"], name.strip('"'))
                self.assertTrue(private_summary.complete(report, 2))
                zone["exclusion_rule_index"] = 1 - index
                self.assertFalse(private_summary.complete(report, 2))
                zone["exclusion_rule_index"] = index
                del zone["rule"]
                self.assertFalse(private_summary.complete(report, 2))

    def test_unconfirmed_rule_needs_its_own_evidence(self):
        secret = "synthetic-private-text"
        rule = dict(name=secret, status="applied", severity="exclusion", why=[])
        # The other rule has the same name. Its severity cannot justify an exclusion.
        rules = dict(complete=True, errors=[], rules=[rule, dict(rule, severity="warning")])
        zone = dict(type="items_not_allowed", severity="error", items=[dict(kind="zone", uuid=secret)],
                    rule=secret, exclusion_unconfirmed=True, exclusion_rule_index=0)
        report = dict(complete=True, custom_rules=rules, checks=ALL_CHECKS, seconds=0, threads=1,
                      stats=dict(CHECKED, pairs_tested=0, creepage_pairs=1, creepage_searches=1), timing={"creepage": 0},
                      exclusions=dict(NO_EXCLUSIONS, unconfirmed=1), violations=[zone], counts={"items_not_allowed": 1})
        row = dict(hyperdrc_exit_code=2, hyperdrc_s=0, kicad_s=0,
                   compare=dict(both=1, missed=0, extra=0, severity_diff=0, capped=0, overlap=0, creepage_unchecked=0))

        def check(rep, valid=False):
            out = io.StringIO()
            with mock.patch.object(private_summary.Path, "rglob", return_value=[private_summary.Path(secret)]), \
                    mock.patch.object(bench, "bench_board", return_value=row), \
                    mock.patch.object(bench, "read_report", return_value=rep), \
                    mock.patch.object(creepage_summary, "run", return_value=(2, rep, 0, 0)), \
                    redirect_stdout(out), redirect_stderr(out):
                self.assertEqual(private_summary.main("compare"), int(not valid))
                self.assertEqual(private_summary.main("creepage"), int(not valid))
                self.assertEqual(creepage_summary.main(["--hyperdrc", "hd", "public=" + secret]), int(not valid))
            self.assertNotIn(secret, out.getvalue())
            self.assertEqual(out.getvalue().count("Matched 1"), 2 if valid else 0)
            self.assertEqual(out.getvalue().count("2 applied"), 6 if valid else 0)

        check(report, valid=True)
        check(dict(report, custom_rules=None))
        check(dict(report, violations=[{k: v for k, v in zone.items() if k != "exclusion_rule_index"}]))
        check(dict(report, exclusions=NO_EXCLUSIONS, violations=[dict(zone, exclusion_unconfirmed=False)]))
        for entries in ([], [dict(rule, name="unknown")], [dict(rule, severity="error")],
                        [{k: v for k, v in rule.items() if k != "severity"}],
                        [{k: v for k, v in rule.items() if k != "name"}], [dict(rule, name=None)],
                        [dict(rule, status="not checked")], [dict(rule, why=[secret])], [{}]):
            check(dict(report, custom_rules=dict(rules, rules=entries)))
        for index in (False, True, -1, 1, 2, 0.0, None, "0"):
            check(dict(report, violations=[dict(zone, exclusion_rule_index=index)]))
        for change in (dict(rule=""), dict(items=[dict(kind="track", uuid=secret)])):
            check(dict(report, violations=[dict(zone, **change)]))
        project = dict(type="track_dangling", severity="warning", items=[dict(uuid=secret)], exclusion_unconfirmed=True)
        mixed = dict(report, violations=[zone, project], counts=dict(report["counts"], track_dangling=1),
                     exclusions=dict(NO_EXCLUSIONS, in_project=1, unconfirmed=2))
        check(mixed, valid=True)
        check(dict(mixed, exclusions=dict(mixed["exclusions"], in_project=0)))
        check(dict(mixed, violations=[dict(zone, exclusion_rule_index=-1), project]))
        check(dict(mixed, violations=[zone, dict(project, rule=secret, exclusion_rule_index=0)]))
        check(dict(mixed, exclusions=dict(mixed["exclusions"], unconfirmed=1)))
        check(dict(mixed, counts={"track_dangling": 1}))
    def test_private_workflow_reports_each_command(self):
        with open(os.path.join(ROOT, ".github", "workflows", "ci.yml"), encoding="utf-8") as f:
            workflow = f.read()
            rest = workflow.split("\n  mps-board:\n", 1)[1]
            job = re.split(r"\n  [\w-]+:", rest, maxsplit=1)[0]
        compare = re.split(r"\n  [\w-]+:", workflow.split("\n  kicad-compare:\n", 1)[1], maxsplit=1)[0]
        self.assertIn("run: HD_BIN=build/hyperdrc python3 tests/python/test_tools.py SeededTests.test_public_defects\n",
                      compare)
        self.assertIn("if: needs.mps-token.outputs.have == 'yes'", job)
        self.assertEqual(job.count("persist-credentials: false"), 2)
        self.assertIn("if: hashFiles('mps/hyperdrc-defects.json') != ''", job)
        for mode in ("compare", "seeded"):
            command = 'python3 tools/private_summary.py %s >> "$GITHUB_STEP_SUMMARY" 2>/dev/null' % mode
            self.assertEqual(job.count(command), 1)
            self.assertIn("        continue-on-error: true\n        run: " + command + "\n", job)
        command = 'python3 tools/private_summary.py creepage 2>/dev/null | tee -a "$GITHUB_STEP_SUMMARY"'
        self.assertEqual(job.count("tools/private_summary.py creepage"), 1)
        self.assertIn("        continue-on-error: true\n        shell: bash\n        run: " + command + "\n", job)
        if sys.platform == "win32":
            return  # This job runs on Ubuntu.
        with tempfile.TemporaryDirectory() as tmp:
            summary = Path(tmp, "job summary")
            summary.write_text("compare\n", encoding="utf-8")
            stub = "python3() { echo 'status row'; echo 'private diagnostic' >&2; return 1; }\n"
            proc = subprocess.run(["bash", "-eo", "pipefail", "-c", stub + command],
                                  env=dict(os.environ, GITHUB_STEP_SUMMARY=str(summary)),
                                  capture_output=True, text=True)
            self.assertEqual(proc.returncode, 1)
            self.assertEqual(proc.stderr, "")
            self.assertEqual(proc.stdout, "status row\n")
            self.assertEqual(summary.read_text(encoding="utf-8"), "compare\nstatus row\n")

    @unittest.skipUnless(os.environ.get("HD_BIN"), "HD_BIN not set")
    def test_physical_slot_end_must_be_a_semicircle_before_rounding(self):
        with mock.patch.object(sys, "path", [os.path.join(ROOT, "tests", "kicad")] + sys.path):
            import make_boards
        # At positive x, KiCad rounds both left arcs to the same centre.
        # The second mid point is 1 nm outside the circle through the ends.
        with tempfile.TemporaryDirectory() as tmp:
            for mid, limit, code, complete in (("15.5", 4, 2, True), ("15.499999", 4, 2, False),
                                               ("15.499999", 3, 3, False)):
                b = make_boards.creep_board("slot_end", f"(rule gap (constraint creepage (min {limit}mm)))\n",
                                           rules={"min_groove_width": 1}, severities={"silk_edge_clearance": "ignore"})
                make_boards.smd_pad(b, "P1", 20, 13, 0.2, 0.2, "A", shape="circle")
                make_boards.smd_pad(b, "P2", 20, 17, 0.2, 0.2, "B", shape="circle")
                for shape in ("arc (start 20 15.5) (mid 20.5 15) (end 20 14.5)",
                              "line (start 20 14.5) (end 16 14.5)",
                              f"arc (start 16 14.5) (mid {mid} 15) (end 16 15.5)",
                              "line (start 16 15.5) (end 20 15.5)"):
                    b.raw(f'(gr_{shape} (stroke (width 0.05) (type default)) (layer "Edge.Cuts") (uuid "{b.uuid()}"))')
                b.write(tmp)
                pcb = os.path.join(tmp, b.name + ".kicad_pcb")
                proc = subprocess.run([os.environ["HD_BIN"], "--input", pcb, "--report", "-", "-q", "--timing"],
                                      capture_output=True, text=True)
                self.assertEqual(proc.returncode, code)
                report = json.loads(proc.stdout)
                self.assertIs(report["complete"], complete)
                with mock.patch.object(creepage_summary, "run", return_value=(code, report, 1, 5)):
                    ok, line = private_summary.creepage_result("Pinned", "physical", pcb, [])
                self.assertIs(ok, complete)
                self.assertNotIn(b.name, line)
                if complete:
                    self.assertIn("| physical | 1 |", line)
                else:
                    self.assertTrue(any("curved outline or cutout" in n for n in report["notes"]))
                    self.assertIn("| physical | incomplete (groove width) |", line)

    def test_single_physical_and_sheet_witnesses(self):
        for kind in bench.VARIABLE_TYPES:
            finding = dict(type=kind, items=[])
            self.assertFalse(creepage_summary.valid_witnesses(finding))
            self.assertFalse(creepage_summary.valid_witnesses(dict(finding, message="message", description="text")))
        rule = dict(name="body", status="applied")
        rules = dict(rules=[rule])
        finding = dict(type="clearance", items=[dict(kind="zone", uuid="id")], rule="body", rule_index=0)
        self.assertTrue(creepage_summary.valid_witnesses(finding, rules))
        for change in (dict(rule="other"), dict(rule_index=True), dict(rule_index=-1), dict(rule_index=1),
                       dict(items=[dict(kind="track", uuid="id")]), dict(items=[dict(kind="graphic", uuid="")])):
            self.assertFalse(creepage_summary.valid_witnesses(dict(finding, **change), rules))
        self.assertFalse(creepage_summary.valid_witnesses(finding, dict(rules=[dict(rule, status="not checked")])))

    def test_witness_counts(self):
        cases = [("missing_tuning_profile", {0}), ("length_out_of_range", {1, 2}),
                 (bench.UNCOUPLED, {1, 2}), ("too_many_vias", {1, 2, 3}),
                 ("connection_width", {1, 2, 3}), ("copper_sliver", {0}), ("zones_intersect", {2}),
                 ("track_on_post_machined_layer", {2, 3}), ("track_not_centered_on_via", {2}),
                 ("unconnected_items", {2}), ("skew_out_of_range", {1}),
                 ("missing_footprint", {0}), ("duplicate_footprints", {2}),
                 ("items_not_allowed", {1}), ("shorting_items", {2}), ("clearance", {2})]
        cases.extend((kind, {1}) for kind in bench.TEXT_TYPES)
        for kind, valid in cases:
            for n in range(4):
                items = [{"uuid": str(i)} for i in range(n)]
                finding = {"type": kind, "severity": "warning", "items": items}
                if kind == "missing_tuning_profile":
                    finding.update(net_class="Ghost", tuning_profile="Ghost")
                report = {"complete": True, "custom_rules": None, "stats": CHECKED,
                          "checks": ALL_CHECKS, "exclusions": NO_EXCLUSIONS,
                          "counts": {kind: 1}, "violations": [finding]}
                self.assertEqual(private_summary.complete(report, 2), n in valid, (kind, n))
        # Every unchecked stat counter, including diff-pair and courtyard counters, must be integer 0.
        for key in ("pair_gaps_unchecked", "pair_lengths_unchecked", "courtyards_not_checked"):
            for bad in (1, False, None):
                stats = dict(CHECKED, **{key: bad})
                report = {"complete": True, "custom_rules": None, "stats": stats,
                          "checks": ALL_CHECKS, "exclusions": NO_EXCLUSIONS, "counts": {}, "violations": []}
                self.assertFalse(creepage_summary.complete(report, 0), (key, bad))
                self.assertFalse(private_summary.complete(report, 0), (key, bad))
            missing = {k: v for k, v in CHECKED.items() if k != key}
            report = {"complete": True, "custom_rules": None, "stats": missing,
                      "checks": ALL_CHECKS, "exclusions": NO_EXCLUSIONS, "counts": {}, "violations": []}
            self.assertFalse(creepage_summary.complete(report, 0), (key, "missing"))

    def test_missing_tuning_profile_requires_names_and_pair_stats(self):
        secret = "synthetic-private-text"
        finding = {"type": "missing_tuning_profile", "severity": "warning", "items": [],
                   "net_class": secret, "tuning_profile": secret}
        rules = dict(complete=True, errors=[], rules=[dict(status="applied")])
        report = {"complete": True, "custom_rules": rules, "checks": ALL_CHECKS, "seconds": 0, "threads": 1,
                  "stats": dict(CHECKED, pairs_tested=0, creepage_pairs=1, creepage_searches=1), "timing": {"creepage": 0},
                  "exclusions": NO_EXCLUSIONS, "counts": {"missing_tuning_profile": 1}, "violations": [finding]}
        row = dict(hyperdrc_exit_code=2, hyperdrc_s=0, kicad_s=0,
                   compare=dict(both=1, missed=0, extra=0, severity_diff=0, capped=0, overlap=0, creepage_unchecked=0))

        def check(rep, valid=False):
            out = io.StringIO()
            with mock.patch.object(private_summary.Path, "rglob", return_value=[private_summary.Path(secret)]), \
                    mock.patch.object(bench, "bench_board", return_value=row), \
                    mock.patch.object(bench, "read_report", return_value=rep), \
                    mock.patch.object(creepage_summary, "run", return_value=(2, rep, 0, 0)), \
                    redirect_stdout(out), redirect_stderr(out):
                self.assertEqual(private_summary.main("compare"), int(not valid))
                self.assertEqual(private_summary.main("creepage"), int(not valid))
                self.assertEqual(creepage_summary.main(["--hyperdrc", "hd", "public=" + secret]), int(not valid))
            self.assertNotIn(secret, out.getvalue())

        check(report, valid=True)
        for bad in ({"type": "missing_tuning_profile", "severity": "warning", "items": []},
                    {k: v for k, v in finding.items() if k != "net_class"},
                    {k: v for k, v in finding.items() if k != "tuning_profile"},
                    dict(finding, net_class=""), dict(finding, tuning_profile=""),
                    dict(finding, net_class=None), dict(finding, tuning_profile=1)):
            check(dict(report, violations=[bad]))
        spurious = {"type": "track_dangling", "severity": "warning", "items": [{"uuid": secret}], "net_class": secret}
        check(dict(report, counts={"track_dangling": 1}, violations=[spurious]))
        for key in ("pair_gaps_unchecked", "pair_lengths_unchecked"):
            for value in (1, -1, False, None, "0"):
                check(dict(report, stats=dict(report["stats"], **{key: value})))
            check(dict(report, stats={k: v for k, v in report["stats"].items() if k != key}))

    def test_outline_and_net_tie_witnesses(self):
        def accepted(kind, items, **fields):
            finding = dict(type=kind, items=items, severity="error", **fields)
            report = dict(complete=True, custom_rules=None, checks=ALL_CHECKS, exclusions=NO_EXCLUSIONS,
                          stats=CHECKED, counts={kind: 1}, violations=[finding])
            return private_summary.complete(report, 2)

        edges = [{"kind": "edge", "uuid": "a"}, {"kind": "edge", "uuid": "b"}]
        board = {"kind": "board", "uuid": ""}
        self.assertTrue(accepted("invalid_outline", [board], description=bench.NO_OUTLINE))
        self.assertTrue(accepted("invalid_outline", edges))
        self.assertTrue(accepted("invalid_outline", edges[:1]))
        self.assertFalse(accepted("invalid_outline", [board]))
        self.assertFalse(accepted("invalid_outline", [board], description=[bench.NO_OUTLINE]))
        for items in ([], edges * 2, [board, edges[0]], [{"kind": "board"}], [{"kind": "edge", "uuid": ""}],
                      [dict(board, uuid="a")], [{"kind": "via", "uuid": "a"}], [None]):
            self.assertFalse(accepted("invalid_outline", items, description=bench.NO_OUTLINE))
        self.assertFalse(accepted("length_out_of_range", [board], description=bench.NO_OUTLINE))

        pads = [{"kind": "pad", "uuid": "a"}, {"kind": "pad", "uuid": "b"}]
        self.assertTrue(accepted("shorting_items", pads))
        for copper in ("zone", "graphic"):
            items = [{"kind": copper, "uuid": "c"}, *pads]
            self.assertTrue(accepted("shorting_items", items, message="net-tie copper"))
            self.assertFalse(accepted("shorting_items", items))
            self.assertFalse(accepted("shorting_items", items, message=True))
            for bad in (items[::-1], items + pads, [*items[:2], edges[0]], [*items[:2], {"kind": "pad", "uuid": ""}]):
                self.assertFalse(accepted("shorting_items", bad, message="net-tie copper"))

    @unittest.skipUnless(os.environ.get("HD_BIN"), "HD_BIN not set")
    def test_public_report_witnesses(self):
        # Check the item lists as emitted by the checker, with its actual exit code.
        for board, kind, n in (("physical", "clearance", 1), ("physical_islands", "clearance", 1),
                               ("text_sheet", "generic_warning", 0), ("text_revision", "unresolved_variable", 0),
                               ("outline_faults", "invalid_outline", 2), ("outline_none", "invalid_outline", 1),
                               ("padstacks", "shorting_items", 3), ("tuning", "missing_tuning_profile", 0),
                               ("via_counts", "too_many_vias", 5), ("lengths", "length_out_of_range", 2),
                               ("diff_uncoupled", bench.UNCOUPLED, 2), ("backdrill", "track_on_post_machined_layer", 3)):
            with self.subTest(board=board):
                pcb = os.path.join(ROOT, "tests", "kicad", board + ".kicad_pcb")
                proc = subprocess.run([os.environ["HD_BIN"], "--input", pcb, "--report", "-", "-q", "--timing",
                                       "--all-track-errors", "--creepage-kicad", "--threads", "1"],
                                      capture_output=True, text=True)
                self.assertEqual(proc.returncode, 2)
                report = json.loads(proc.stdout)
                self.assertTrue(any(v["type"] == kind and len(v["items"]) == n for v in report["violations"]))
                # Backdrill also has pairs too close to a bore to prove a complete result.
                expected = board != "backdrill"
                self.assertIs(report["complete"], expected)
                self.assertIs(private_summary.complete(report, proc.returncode), expected)
                ok, _ = creepage_summary.checked_row("Test", "KiCad", proc.returncode, report, 1, 1)
                self.assertIs(ok, expected)

    @unittest.skipUnless(os.environ.get("HD_BIN"), "HD_BIN not set")
    def test_unchecked_copper_graphics_count_items_even_when_notes_are_grouped(self):
        # One supported line, two empty polygons, two unsupported fills and
        # two copper lines in one scaled footprint. Neither text counts.
        board = """(kicad_pcb (version 20241229)
          (layers (0 "F.Cu" signal) (2 "B.Cu" signal) (25 "Edge.Cuts" user))
          (gr_text "private" (at 0 0) (layer "F.Cu"))
          (gr_line (start 0 0) (end 1 0) (layer "F.Cu"))
          (gr_poly (pts) (layer "F.Cu"))
          (gr_rect (start 0 0) (end 2 2) (fill) (layer "B.Cu"))
          (footprint "F" (layer "F.Cu") (at 0 0)
            (fp_poly (pts) (layer "B.Cu"))
            (fp_rect (start 0 0) (end 2 2) (fill (solid)) (layer "F.Cu")))
          (footprint "S" (layer "F.Cu") (transform (translate 1 1) (scale 2 2))
            (fp_line (start 0 0) (end 1 0) (layer "F.Cu"))
            (fp_line (start 0 0) (end 1 0) (layer "B.Cu"))
            (fp_line (start 0 0) (end 1 0) (layer "F.CrtYd"))
            (fp_text user "private" (at 0 0) (layer "F.Cu"))))"""
        with tempfile.TemporaryDirectory() as folder:
            path = private_summary.Path(folder, "graphics.kicad_pcb")
            path.write_text(board, encoding="utf-8")
            proc = subprocess.run([os.environ["HD_BIN"], "--input", path, "--report", "-", "-q"],
                                  capture_output=True, text=True)
        self.assertIn(proc.returncode, (2, 3))
        report = json.loads(proc.stdout)
        self.assertIs(report["complete"], False)
        self.assertEqual(report["stats"]["graphics"], 1)
        self.assertEqual(report["stats"]["items_not_checked"], 8)  # The board text has stroke geometry.
        self.assertEqual(report["stats"]["copper_graphics_not_checked"], 6)
        with mock.patch.object(bench, "bench_board", return_value=dict(hyperdrc_exit_code=proc.returncode)), \
                mock.patch.object(bench, "read_report", return_value=report):
            ok, result = private_summary.comparison(path)
            self.assertFalse(ok)
            self.assertIn(f"Exit code {proc.returncode}.", result)
            self.assertIn("Unchecked items 8. Unchecked copper graphics 6.", result)

    def test_private_comparison_diagnostics(self):
        secret = "PRIVATE_NET|1.234|secret-path\n### Pinned\nMatched 123"
        stats = dict(CHECKED, items_not_checked=5, connection_width_unchecked=1, zone_pairs_unchecked=7,
                     sliver_layers_unchecked=3, pairs_tested=123456, **{secret: 234567})
        report = dict(complete=False, checks=ALL_CHECKS, stats=stats, source=secret, notes=[secret],
                      custom_rules=dict(rules=[dict(name=secret)]), violations=[
                          dict(type="connection_width", severity="warning", pos=[123, 456],
                               items=[dict(net=secret, uuid=secret)], rule=secret)])
        row = dict(hyperdrc_exit_code=3)
        live = dict(report, stats=dict(stats, copper_graphics_not_checked=5))
        expected = ("Comparison incomplete. Exit code 2. Unchecked sliver layers 3. "
                    "Unchecked connection width 1. Unchecked zone pairs 7. Unchecked items 5.")

        def compare(first=row, pinned=report):
            out = io.StringIO()

            def run(*args, **kwargs):
                self.assertTrue(kwargs["no_creepage"])
                print(secret)
                print(secret, file=sys.stderr)
                item = next(rows)
                if isinstance(item, Exception):
                    raise item
                return item

            rows = iter([first, dict(hyperdrc_exit_code=2)])
            reports = [live] if isinstance(first, Exception) or not isinstance(first, dict) or "error" in first else [pinned, live]
            with mock.patch.object(private_summary.Path, "rglob", return_value=[private_summary.Path(secret)]), \
                    mock.patch.object(bench, "bench_board", side_effect=run), \
                    mock.patch.object(bench, "read_report", side_effect=reports), \
                    redirect_stdout(out), redirect_stderr(out):
                self.assertEqual(private_summary.main("compare"), 1)
            self.assertNotIn(secret, out.getvalue())
            header, summary, second, detail = out.getvalue().splitlines()
            self.assertEqual((header, second, detail), ("### Pinned", "### Live", expected + " Unchecked copper graphics 5."))
            return summary

        self.assertEqual(compare(), expected.replace("Exit code 2", "Exit code 3"))
        self.assertEqual(compare(pinned=dict(report, stats=CHECKED)), "Comparison incomplete. Exit code 3.")
        failure = "Report validation failed. Exit code 3."
        self.assertEqual(set(creepage_summary.UNCHECKED), set(CHECKED))
        for key, label in creepage_summary.UNCHECKED.items():
            valid = dict(CHECKED, **{key: 1})
            if key == "copper_graphics_not_checked":
                valid["items_not_checked"] = 1
            self.assertIn(label + " 1.", compare(pinned=dict(report, stats=valid)))
            ok, line = creepage_summary.checked_row("Public", "physical", 2, dict(report, stats=valid), 1, 2)
            self.assertFalse(ok)
            self.assertIn(label + " 1.", line)
            self.assertNotIn(secret, line)
            for bad in (None, False, True, -1, 1.5, secret, [secret], {secret: 1}, 2**64):
                self.assertEqual(compare(pinned=dict(report, stats=dict(stats, **{key: bad}))), failure)
            self.assertEqual(compare(pinned=dict(report, stats={k: v for k, v in stats.items() if k != key})), failure)
        for invalid in (dict(report, complete=0), dict(report, checks=None), dict(report, baseline={}),
                        dict(report, checks=dict(ALL_CHECKS, not_checked=[secret])), dict(report, stats=None),
                        dict(report, checks=dict(ALL_CHECKS, checked=["track_width"])),
                        dict(report, stats=dict(stats, copper_graphics_not_checked=6)), ValueError(secret)):
            self.assertEqual(compare(pinned=invalid), failure)
        for bad in (dict(row, error=secret), None, RuntimeError(secret)):
            self.assertEqual(compare(first=bad), "Compare error.")
        for code in (0, 1, 2.0, 5, -42, 256, True, None, secret):
            suffix = f" Exit code {code}." if type(code) is int and code in (1, 5) else ""
            self.assertEqual(compare(first=dict(hyperdrc_exit_code=code)), "Report validation failed." + suffix)

    def test_copper_witnesses_and_exclusions(self):
        for kind, n in (("connection_width", 4), ("zones_intersect", 2), ("copper_sliver", 0)):
            items = [dict(uuid=str(i)) for i in range(n)]
            for severity in ("warning", "error"):
                for rule in ("board setup constraints", "netclass 'Default'", "rule (a's)"):
                    finding = dict(type=kind, severity=severity, rule=rule, items=items)
                    report = dict(complete=True, checks=ALL_CHECKS, stats=CHECKED, exclusions=NO_EXCLUSIONS,
                                  counts={kind: 1}, violations=[finding], custom_rules=None)
                    self.assertTrue(creepage_summary.complete(report, 2))
                    self.assertFalse(creepage_summary.complete(report, 0))
                    unconfirmed = dict(report, violations=[dict(finding, exclusion_unconfirmed=True)],
                                       exclusions=dict(NO_EXCLUSIONS, in_project=1, unconfirmed=1))
                    self.assertTrue(creepage_summary.complete(unconfirmed, 2))
                    self.assertFalse(creepage_summary.complete(dict(unconfirmed, exclusions=NO_EXCLUSIONS), 2))
                    excluded = dict(report, violations=[dict(finding, excluded=True, comment=rule)], counts={},
                                    exclusions=dict(NO_EXCLUSIONS, in_project=1, excluded=1))
                    self.assertTrue(creepage_summary.complete(excluded, 0))
                    self.assertFalse(creepage_summary.complete(excluded, 2))
                    if n:
                        for bad in ([items[0]] * n, [dict(uuid=[])] * n, [dict(uuid="")] * n):
                            self.assertFalse(creepage_summary.valid_witnesses(dict(finding, items=bad)))
                    if kind == "connection_width":
                        custom = dict(complete=True, rules=[dict(name=rule, status="applied", severity="exclusion")], errors=[])
                        self.assertTrue(creepage_summary.complete(dict(excluded, custom_rules=custom,
                                                                      exclusions=dict(NO_EXCLUSIONS, excluded=1)), 0))
            checked = [t for t in bench.TYPES if t != kind]
            for wrong in (checked, checked + [checked[0]], checked + [kind, kind]):
                self.assertFalse(creepage_summary.unfiltered(dict(checks=dict(ALL_CHECKS, checked=wrong))))
            self.assertTrue(creepage_summary.unfiltered(dict(checks=dict(ALL_CHECKS, checked=checked + [kind]))))

    def test_comparison_rejects_bad_results_and_keeps_the_next_row(self):
        secret = "synthetic-private-text"
        report = {"complete": True, "counts": {}, "violations": [], "custom_rules": None,
                  "checks": ALL_CHECKS, "exclusions": NO_EXCLUSIONS, "stats": dict(CHECKED, pairs_tested=0), "threads": 1, "seconds": 0}
        counts = dict(both=0, missed=0, extra=0, severity_diff=0, capped=0, overlap=0, creepage_unchecked=0)
        row = dict(compare=counts, hyperdrc_s=0, kicad_s=0, hyperdrc_exit_code=0)
        for bad, partial in ([(dict(row, hyperdrc_exit_code=c), report) for c in (False, None, 2, 3, -9)] +
                             [(dict(row, error=secret), report), (dict(row, kicad_s=float("inf")), report),
                              (dict(row, compare=dict(counts, extra=True)), report), (row, {}),
                              (row, dict(report, complete=False)), (row, dict(report, threads=0)),
                              (row, dict(report, seconds=secret)), (row, dict(report, stats=CHECKED))]):
            out = io.StringIO()
            with mock.patch.object(private_summary.Path, "rglob", return_value=[private_summary.Path(secret)]), \
                    mock.patch.object(bench, "bench_board", side_effect=[bad, row]), \
                    mock.patch.object(bench, "read_report", side_effect=[partial, report]), \
                    redirect_stdout(out), redirect_stderr(out):
                self.assertEqual(private_summary.main("compare"), 1)
            text = out.getvalue()
            self.assertNotIn(secret, text)
            self.assertEqual(text.count("Matched 0"), 1)
            self.assertEqual(text.count("Unchecked copper graphics 0."), 1)
            self.assertIn("### Live\nMatched 0", text)
        with mock.patch.object(private_summary.Path, "rglob") as scan:
            self.assertEqual(private_summary.main(secret), 1)
            scan.assert_not_called()

    def test_missing_and_ambiguous_board_paths_stay_private(self):
        secret = private_summary.Path("synthetic-private-text")
        for mode in ("compare", "creepage"):
            out = io.StringIO()
            with mock.patch.object(private_summary.Path, "rglob", side_effect=[[], [secret, secret]]), \
                    redirect_stdout(out), redirect_stderr(out):
                self.assertEqual(private_summary.main(mode), 1)
            text = out.getvalue()
            self.assertNotIn(str(secret), text)
            if mode == "compare":
                self.assertEqual(text.splitlines(), ["Pinned check failed.", "Live check failed."])
            else:
                self.assertEqual(text.count("| check failed |"), 4)
                self.assertEqual(text.count("| physical |"), 2)
                self.assertEqual(text.count("| KiCad's model |"), 2)

    def test_pinned_creepage_requires_evidence_of_a_search(self):
        secret = "synthetic-private-text"
        rules = dict(complete=True, errors=[], rules=[dict(status="applied", name=secret)])
        stats = dict(CHECKED, creepage_pairs=1, creepage_searches=2)
        clean = dict(complete=True, counts={}, violations=[], seconds=1, custom_rules=rules,
                     checks=ALL_CHECKS, exclusions=NO_EXCLUSIONS, stats=stats, timing={"creepage": 0.5})
        for change in ({}, dict(custom_rules=None), dict(custom_rules=dict(rules, rules=[])),
                       dict(stats=dict(stats, creepage_pairs=0)), dict(stats=dict(stats, creepage_searches=0)),
                       dict(custom_rules=None, stats=dict(stats, creepage_pairs=0, creepage_searches=0))):
            result = (0, dict(clean, **change), 1.25, 32)
            out = io.StringIO()
            with mock.patch.object(private_summary.Path, "rglob", return_value=[private_summary.Path(secret)]), \
                    mock.patch.object(creepage_summary, "run", return_value=result), redirect_stdout(out):
                self.assertEqual(private_summary.main("creepage"), int(bool(change)))
            self.assertNotIn(secret, out.getvalue())
            pinned, live = out.getvalue().splitlines()[2:4], out.getvalue().splitlines()[4:]
            self.assertEqual(len(pinned), 2)
            self.assertEqual(len(live), 2)
            for line in pinned:
                if change:
                    self.assertIn("| incomplete (no creepage search confirmed) | | | | 1.25 | 32 | |", line)
                else:
                    self.assertIn("| 0 | 1 | 2 |", line)
            for line in live:
                self.assertEqual(line.split("|")[3].strip(), "0")
            self.assertTrue(creepage_summary.checked_row("Public", "physical", *result)[0])

    def test_incomplete_surface_status_keeps_board_text_private(self):
        for note, expected in [
                ("outline font text on PRIVATE: silkscreen clearance not fully checked", "surface check, outline font text"),
                ("PRIVATE: silkscreen clearance not fully checked", "surface check"),
                ("PRIVATE on solder mask not checked", "solder mask"),
                ("PRIVATE", None)]:
            report = {"complete": False, "notes": [None, note]}
            ok, line = creepage_summary.checked_row("Pinned", "physical", 3, report, 1, 2)
            self.assertFalse(ok)
            self.assertNotIn("PRIVATE", line)
            self.assertIn("| incomplete" + (" (" + expected + ")" if expected else "") + " |", line)

    def test_creepage_failures_keep_each_row_private(self):
        secret = "synthetic-private-text"
        partial = {"complete": False, "notes": [secret, "creepage not fully checked: 1 arc(s) within reach of a "
                                                "curved board edge or hole " + secret]}
        output = io.StringIO()
        results = iter([(None, None, 900.1, 0), RuntimeError(secret), (-9, None, 4, 23), (3, partial, 1, 5)])
        rows_seen = []

        def measure(*args, **kwargs):
            rows_seen.append(len(output.getvalue().splitlines()))
            print(secret)
            print(secret, file=sys.stderr)
            result = next(results)
            if isinstance(result, Exception):
                raise result
            return result

        with mock.patch.object(private_summary.Path, "rglob", return_value=[private_summary.Path(secret)]), \
                mock.patch.object(creepage_summary, "run", side_effect=measure), \
                redirect_stdout(output), redirect_stderr(output):
            self.assertEqual(private_summary.main("creepage"), 1)
        self.assertEqual(rows_seen, [2, 3, 4, 5])
        self.assertNotIn(secret, output.getvalue())
        rows = output.getvalue().splitlines()[2:]
        self.assertIn("| timeout | | | | 900.10 |  | |", rows[0])
        self.assertIn("| physical | check failed |", rows[1])
        self.assertIn("| signal 9 | | | | 4.00 | 23 | |", rows[2])
        self.assertIn("| incomplete (arc near curved wall) |", rows[3])
        self.assertTrue(all(row.count("|") == 10 for row in rows))

    @unittest.skipUnless(os.environ.get("HD_BIN"), "HD_BIN not set")
    def test_creepage_missing_text_geometry(self):
        with mock.patch.object(sys, "path", [os.path.join(ROOT, "tests", "kicad")] + sys.path):
            import make_boards
        with tempfile.TemporaryDirectory() as tmp:
            for label, hole, missing in [("I", "", False), ("stale", "", True),
                                         ("I", "(pts (xy 21 20) (xy 21 21) (xy 22 21))", True)]:
                b = make_boards.creep_gap()
                b.raw(f'(gr_text_box "I" (start 19 18) (end 24 23) (layer F.Cu) (uuid "{b.uuid()}") '
                      '(effects (font (face "FreeMono") (size 1 1))) '
                      f'(render_cache "{label}" 0 (polygon (pts (xy 20 19) (xy 23 19) (xy 23 22) (xy 20 22)) {hole})))')
                b.write(tmp)
                pcb = os.path.join(tmp, b.name + ".kicad_pcb")
                for model, args in creepage_summary.MODES:
                    proc = subprocess.run([os.environ["HD_BIN"], "--input", pcb, "--report", "-", "-q"] + args,
                                          capture_output=True, text=True)
                    report = json.loads(proc.stdout)
                    self.assertFalse(report["complete"])  # other checks still omit copper text
                    self.assertEqual(any("creepage not fully checked" in n for n in report["notes"]), missing, model)

    @unittest.skipUnless(os.environ.get("HD_BIN"), "HD_BIN not set")
    def test_incomplete_creepage_with_findings(self):
        # Unread copper text is omitted from both creepage searches and keeps complete false.
        with mock.patch.object(sys, "path", [os.path.join(ROOT, "tests", "kicad")] + sys.path):
            import make_boards
        with tempfile.TemporaryDirectory() as tmp:
            b = make_boards.creep_gap()
            b.raw('(gr_text "X" (at 5 3) (layer "F.Cu" knockout) (uuid "%s") '
                  '(effects (font (size 1 1) (thickness 0.15))))' % b.uuid())
            b.write(tmp)
            pcb = os.path.join(tmp, b.name + ".kicad_pcb")
            for model, args in creepage_summary.MODES:
                proc = subprocess.run([os.environ["HD_BIN"], "--input", pcb, "--report", "-", "-q", "--timing"] + args,
                                      capture_output=True, text=True)
                self.assertEqual(proc.returncode, 2)
                report = json.loads(proc.stdout)
                self.assertFalse(report["complete"])
                self.assertEqual(report["stats"]["items_not_checked"], 1)
                with mock.patch.object(creepage_summary, "run", return_value=(2, report, 1, 5)):
                    ok, line = private_summary.creepage_result("Pinned", model, pcb, args)
                self.assertFalse(ok)
                self.assertIn("| incomplete (copper omitted) Unchecked sliver layers 1. Unchecked items 1. |", line)
                self.assertNotIn(b.name, line)
            # Replacing the unread text with a supported drawing must let
            # both models and the comparison finish.
            b = make_boards.creep_gap()
            b.raw('(gr_line (start 5 3) (end 15 3) (stroke (width 0.2) (type default)) '
                  '(layer "F.Cu") (uuid "%s"))' % b.uuid())
            b.write(tmp)
            for model, args in creepage_summary.MODES:
                proc = subprocess.run([os.environ["HD_BIN"], "--input", pcb, "--report", "-", "-q", "--timing"] + args,
                                      capture_output=True, text=True)
                self.assertTrue(private_summary.complete(json.loads(proc.stdout), proc.returncode), model)
            with tempfile.TemporaryDirectory() as stripped:
                board = bench.without_creepage(pcb, stripped)
                proc = subprocess.run([os.environ["HD_BIN"], "--input", board, "--report", "-", "-q", "--timing",
                                       "--all-track-errors", "--creepage-kicad"], capture_output=True, text=True)
                report = json.loads(proc.stdout)
                self.assertEqual(report["stats"]["graphics"], 1)
                self.assertTrue(private_summary.complete(report, proc.returncode))

    def test_mask_item_count(self):
        for kind, valid in (("solder_mask_bridge", (2, 3)), ("silk_over_copper", (1, 2)), ("clearance", (1, 2))):
            for n in range(5):
                self.assertEqual(creepage_summary.witness_count(kind, n), n in valid)

    def test_only_numbers_leave_the_job(self):
        secret = "synthetic-rule-text"
        report = {"seconds": 0.015, "threads": 2, "complete": True,
                  "counts": {"creepage": 1},
                  "violations": [{"type": "creepage", "severity": "error", "items": [{"uuid": "a"}, {"uuid": "b"}]}],
                  "checks": ALL_CHECKS, "exclusions": NO_EXCLUSIONS,
                  "stats": dict(CHECKED, pairs_tested=17, creepage_pairs=1, creepage_searches=1),
                  "timing": {"creepage": 0.0},
                  "notes": [secret], "custom_rules": {"complete": True, "errors": [],
                                                     "rules": [{"name": secret, "status": "applied"}]}}
        counts = dict(both=3, missed=0, extra=0, severity_diff=0, capped=0, overlap=0, creepage_unchecked=4)

        def compare(*args, **kwargs):
            print(secret)
            print(secret, file=sys.stderr)
            self.assertTrue(kwargs["no_creepage"])
            return dict(compare=counts, hyperdrc_s=0.2, kicad_s=1.2, hyperdrc_exit_code=2, diagnostic=secret)

        def check(mode, rc):
            out = io.StringIO()
            with redirect_stdout(out), redirect_stderr(out):
                self.assertEqual(private_summary.main(mode), rc)
            self.assertNotIn(secret, out.getvalue())
            return out.getvalue()

        with mock.patch.object(private_summary.Path, "rglob", return_value=[private_summary.Path(secret)]), \
                mock.patch.object(bench, "bench_board", side_effect=compare), \
                mock.patch.object(bench, "read_report", return_value=report), \
                mock.patch.object(creepage_summary, "run", return_value=(2, report, 1.0, 2.0)):
            comparison = check("compare", 0)
            self.assertIn("pairs tested 17", comparison)
            self.assertEqual(comparison.count("Unchecked copper graphics 0."), 2)
            self.assertIn("1 applied", check("creepage", 0))
            for result, status in [((1, None, 1, 1), "failed (exit 1)"), ((secret, None, 1, 1), "check failed"),
                                   ((None, None, -1, 1), "check failed"), ((2, report, 1, float("nan")), "check failed")]:
                with mock.patch.object(creepage_summary, "run", return_value=result):
                    self.assertIn(status, check("creepage", 1))
            with mock.patch.dict(report, custom_rules=None):
                self.assertIn("no creepage search confirmed", check("creepage", 1))
            for rules in ({"complete": True, "rules": []}, {"complete": True, "rules": [], "errors": False},
                          {}, {"complete": True}, {"rules": []}, {"complete": True, "errors": [], "rules": [{"status": secret}]},
                          {"complete": True, "errors": [], "rules": [{"status": "partly applied"}]},
                          {"complete": True, "errors": [], "rules": [{"status": "not applied"}]}):
                with mock.patch.dict(report, custom_rules=rules):
                    self.assertIn("incomplete", check("creepage", 1))
            finding = report["violations"][0]
            # The comparison still includes a matched exclusion. The checker has no active finding.
            excluded_row = dict(compare=counts, hyperdrc_s=0.2, kicad_s=1.2, hyperdrc_exit_code=0)
            with mock.patch.dict(finding, excluded=True, comment=secret), \
                    mock.patch.dict(report, counts={}, exclusions=dict(NO_EXCLUSIONS, excluded=1)), \
                    mock.patch.object(bench, "bench_board", return_value=excluded_row):
                self.assertIn("Matched 3", check("compare", 0))
                excluded_row["hyperdrc_exit_code"] = 2
                self.assertIn("Report validation failed.", check("compare", 1))
            for change in (dict(type=None), dict(type=secret), dict(severity=secret), dict(items=[]),
                           dict(items=[{"uuid": "a"}]), dict(items=None), dict(items=[{"uuid": "a"}, {}]),
                           dict(items=[{"uuid": ""}, {"uuid": "b"}])):
                with mock.patch.dict(finding, change):
                    self.assertIn("incomplete", check("creepage", 1))
            bored = dict(type="track_on_post_machined_layer", items=[{"uuid": "a"}, {"uuid": "b"}, {"uuid": "c"}])
            with mock.patch.dict(finding, bored), \
                    mock.patch.dict(report, counts={"track_on_post_machined_layer": 1}):
                self.assertNotIn("incomplete", check("creepage", 0))
                with mock.patch.dict(finding, items=[{"uuid": "a"}]):
                    self.assertIn("incomplete", check("creepage", 1))
            # A track can end on more than one machined pad or via. Both commands
            # must reject the track alone and accept all of its connected items.
            kind = "track_on_post_machined_layer"
            for n in range(5):
                items = [{"uuid": str(i)} for i in range(n)]
                with self.subTest(items=n), mock.patch.dict(finding, type=kind, items=items), \
                        mock.patch.dict(report, counts={kind: 1}):
                    for mode in ("compare", "creepage"):
                        output = check(mode, int(n < 2))
                        self.assertEqual(("incomplete" if mode == "creepage" else "Report validation failed.") in output, n < 2)
            with mock.patch.dict(report["timing"], creepage=True):
                self.assertIn("check failed", check("creepage", 1))
            with mock.patch.dict(report, complete=False):
                self.assertIn("Comparison incomplete.", check("compare", 1))
                self.assertIn("incomplete", check("creepage", 1))
            for key in CHECKED:
                with mock.patch.dict(report, stats={k: v for k, v in report["stats"].items() if k != key}):
                    self.assertIn("Report validation failed.", check("compare", 1))
                    self.assertIn("incomplete", check("creepage", 1))
            for key in CHECKED:
                with mock.patch.dict(report["stats"], {key: 1}):
                    self.assertIn("Report validation failed.", check("compare", 1))
                    self.assertIn("incomplete", check("creepage", 1))
            for code, partial in ((0, {}), (2, None), (3, report), (0, report),
                                  (2, dict(report, counts={})), (0, {"complete": True})):
                with mock.patch.object(creepage_summary, "run", return_value=(code, partial, 1.0, 2.0)):
                    self.assertIn("incomplete", check("creepage", 1))
            with mock.patch.dict(report["stats"], creepage_pairs=None):
                self.assertIn("check failed", check("creepage", 1))
            with mock.patch.dict(report["timing"], creepage=-1):
                self.assertIn("check failed", check("creepage", 1))
            counts["both"] = secret
            self.assertIn("Report validation failed.", check("compare", 1))
            counts["both"] = 0
            report["seconds"] = secret
            self.assertIn("Report validation failed.", check("compare", 1))
            with mock.patch.object(bench, "bench_board", side_effect=RuntimeError(secret)):
                self.assertIn("Compare error.", check("compare", 1))


class CreepageSummaryTests(unittest.TestCase):
    REPORT = {"complete": True, "seconds": 0.5, "counts": {"creepage": 3},
              "violations": [{"type": "creepage", "severity": "error", "items": [{"uuid": "a"}, {"uuid": "b"}]}] * 3,
              "checks": ALL_CHECKS, "exclusions": NO_EXCLUSIONS, "stats": dict(CHECKED, creepage_pairs=12, creepage_searches=20),
              "timing": {"creepage": 0.25}, "custom_rules": {"complete": True, "errors": [],
                                                             "rules": [{"status": "applied"}, {"status": "not checked"}]}}

    def fake(self, code=2, write=True, out=None, slow=False, seen=None):
        seen = [] if seen is None else seen

        def run(cmd, capture_output=True, text=True, timeout=None):
            if slow:
                raise subprocess.TimeoutExpired(cmd, timeout)
            self.assertEqual(cmd[1], "-c")                       # measured in a process of its own
            self.assertTrue(cmd[3].isdigit())                    # the memory cap
            self.assertGreaterEqual(float(cmd[4]), 0)            # the command's own time limit
            self.assertEqual(cmd[5], "hd")
            self.assertIn("--timing", cmd)
            seen.append((float(cmd[4]), timeout))
            if write:
                with open(cmd[cmd.index("--report") + 1], "w") as f:
                    json.dump(self.REPORT, f)
            return Proc(0, out if out is not None else "%d 51200\n" % code)
        return run

    def test_run_and_row(self):
        code, rep, secs, mb = creepage_summary.run("hd", "b.kicad_pcb", ["--creepage-kicad"], self.fake())
        self.assertEqual((code, mb), (2, 50.0))
        self.assertEqual(rep["counts"]["creepage"], 3)
        self.assertGreaterEqual(secs, 0)
        self.assertEqual(creepage_summary.row("pinned", "physical", code, rep, 1.234, mb),
                         "| pinned | physical | 3 | 12 | 20 | 0.25 | 1.23 | 50 | 1 applied, 0 not applied |")
        # a failed run: no report, and the row says so
        code, rep, _, _ = creepage_summary.run("hd", "b", [], self.fake(code=1, write=False))
        self.assertEqual((code, rep), (1, None))
        self.assertEqual(creepage_summary.row("x", "m", 1, None, 0, 0), "| x | m | failed (exit 1) | | | | | | |")
        # the measuring process printed nothing usable
        code, rep, _, mb = creepage_summary.run("hd", "b", [], self.fake(out=""))
        self.assertEqual((code, rep, mb), (creepage_summary.MeasurementError.WRAPPER, None, 0.0))
        # out of time: the measuring process says so, having stopped the checker itself
        seen = []
        code, rep, secs, mb = creepage_summary.run("hd", "b", [], self.fake(out="timeout 2048\n", seen=seen), timeout=5)
        self.assertEqual((code, rep, mb), (None, None, 2.0))
        self.assertEqual(seen, [(5.0, 5 + creepage_summary.GRACE)])   # the wrapper is given longer than the checker
        # no limit: none for either
        seen.clear()
        creepage_summary.run("hd", "b", [], self.fake(seen=seen))
        self.assertEqual(seen, [(0.0, None)])
        # the measuring process itself hung: stopped from outside
        code, rep, secs, mb = creepage_summary.run("hd", "b", [], self.fake(slow=True), timeout=5)
        self.assertEqual((code, rep, mb), (None, None, 0.0))
        self.assertEqual(creepage_summary.row("z", "m", None, None, 1200.4, 0), "| z | m | out of time after 1200 s | | | | | | |")
        self.assertIn("invalid report", creepage_summary.row("y", "m", 0, {}, 0, 0))
    def test_both_summaries_require_complete_measurements(self):
        secret = "synthetic-private-text"
        rules = dict(complete=True, errors=[], rules=[dict(status="applied")])
        clean = {"complete": True, "counts": {}, "violations": [], "seconds": 0, "custom_rules": rules,
                 "checks": ALL_CHECKS, "exclusions": NO_EXCLUSIONS, "stats": dict(CHECKED, creepage_pairs=1, creepage_searches=1),
                 "timing": {"creepage": 0.0}, "notes": [secret]}

        def check(result, valid=False, active=0):
            out = io.StringIO()
            with mock.patch.object(creepage_summary, "run", return_value=result), \
                    mock.patch.object(private_summary.Path, "rglob", return_value=[private_summary.Path(secret)]), \
                    redirect_stdout(out), redirect_stderr(out):
                self.assertEqual(creepage_summary.main(["--hyperdrc", "hd", "public=" + secret]), int(not valid))
                self.assertEqual(private_summary.main("creepage"), int(not valid))
            self.assertNotIn(secret, out.getvalue())
            rows = [line for line in out.getvalue().splitlines() if " | physical | " in line or " | KiCad's model | " in line]
            self.assertEqual(len(rows), 6)
            for line in rows:
                self.assertEqual(line.count("|"), 10)
                if valid:
                    self.assertIn("| %d | 1 | 1 | 0.00 | 0.00 | 0 | 1 applied, 0 not applied |" % active, line)
                else:
                    self.assertNotIn("applied", line)
                    self.assertFalse(line.split("|")[3].strip().isdigit())

        check((0, clean, 0, 0), valid=True)
        check((0, dict(clean, counts={"creepage": 0}), 0, 0), valid=True)
        excluded = dict(self.REPORT["violations"][0], excluded=True, comment=secret)
        check((0, dict(clean, violations=[excluded]), 0, 0))
        only = dict(clean, violations=[excluded], exclusions=dict(NO_EXCLUSIONS, excluded=1))
        check((0, only, 0, 0), valid=True)
        check((2, only, 0, 0))
        check((2, dict(only, counts={"creepage": 1}), 0, 0))
        uncertain = dict(self.REPORT["violations"][0], exclusion_unconfirmed=True)
        mixed = dict(clean, violations=[excluded, uncertain], counts={"creepage": 1},
                     exclusions={"in_project": 1, "excluded": 1, "unconfirmed": 1})
        check((2, mixed, 0, 0), valid=True, active=1)
        check((0, mixed, 0, 0))
        for change in (dict(counts={"creepage": 2}), dict(counts={"clearance": 1}), dict(exclusions=None),
                       dict(exclusions=NO_EXCLUSIONS), dict(exclusions=dict(mixed["exclusions"], in_project=0)),
                       dict(included_severities=["error"]), dict(severity_counts={}), dict(baseline={}),
                       dict(max_per_type=1), dict(removed={})):
            check((2, dict(mixed, **change), 0, 0))
        for checks in (None, {}, {"checked": bench.TYPES}, dict(ALL_CHECKS, not_checked=["creepage"]),
                       dict(ALL_CHECKS, checked=None), dict(ALL_CHECKS, checked=bench.TYPES[:-1]),
                       dict(ALL_CHECKS, checked=bench.TYPES + ["creepage"]), dict(ALL_CHECKS, checked=[{}, 1])):
            check((0, dict(clean, checks=checks), 0, 0))
        for key in NO_EXCLUSIONS:
            for value in (False, -1, 0.5, secret, None):
                check((0, dict(clean, exclusions=dict(NO_EXCLUSIONS, **{key: value})), 0, 0))
        for bad in (dict(excluded, excluded=1), dict(excluded, comment=None), dict(excluded, exclusion_unconfirmed=True),
                    dict(uncertain, exclusion_unconfirmed=1), dict(uncertain, known=False), dict(uncertain, comment=secret)):
            cases = [bad, uncertain] if bad.get("excluded") else [excluded, bad]
            check((2, dict(mixed, violations=cases), 0, 0))
        for key in ("complete", "stats", "timing", "counts", "seconds", "custom_rules", "violations", "exclusions", "checks"):
            check((0, {k: v for k, v in clean.items() if k != key}, 0, 0))
        for report in ({}, None, [], secret, {"complete": True}, dict(clean, complete=1), dict(clean, complete=False, notes=None),
                       dict(clean, counts={"creepage": 1}), dict(clean, counts={"creepage": False}), dict(clean, counts={secret: 0}),
                       dict(clean, timing=None), dict(clean, timing={}), dict(clean, stats=[]), dict(clean, custom_rules={})):
            check((0, report, 0, 0))
        for key in (*CHECKED, "creepage_pairs", "creepage_searches"):
            check((0, dict(clean, stats={k: v for k, v in clean["stats"].items() if k != key}), 0, 0))
            for value in (False, -1, 1.5, secret, None):
                check((0, dict(clean, stats=dict(clean["stats"], **{key: value})), 0, 0))
        for value in (False, -0.01, float("nan"), float("inf"), 10 ** 400, secret, None):
            check((0, dict(clean, timing={"creepage": value}), 0, 0))
            check((0, dict(clean, seconds=value), 0, 0))
            check((0, clean, value, 0))
            check((0, clean, 0, value))
        for code in (2, 3, False, secret):
            check((code, clean, 0, 0))
        check((0, self.REPORT, 0, 0))

    def test_bad_report_file_does_not_hide_the_next_run(self):
        secret = "synthetic-private-text"
        for data in (b"", b"\xff", b"{}", b"[" * 5000, ('{"' + secret).encode()):
            replies = iter((data, json.dumps(self.REPORT).encode()))

            def runner(cmd, **kwargs):
                with open(cmd[cmd.index("--report") + 1], "wb") as f:
                    f.write(next(replies))
                return Proc(0, "2 51200", secret)

            out = io.StringIO()
            with redirect_stdout(out), redirect_stderr(out):
                self.assertEqual(creepage_summary.main(["--hyperdrc", "hd", "--max-memory", "0", "public=" + secret], runner), 1)
            self.assertNotIn(secret, out.getvalue())
            self.assertIn("| KiCad's model | incomplete or invalid report |", out.getvalue())
            self.assertIn("| physical | 3 | 12 | 20 | 0.25 |", out.getvalue())
    def test_measurement_failures(self):
        secret = "synthetic-private-text"
        for result in (Proc(1, "1 0", secret), Proc(0, secret), Proc(0, "0 -1"), OSError(secret)):
            runner = mock.Mock(side_effect=[result, result, result])
            out = io.StringIO()
            with redirect_stdout(out), redirect_stderr(out):
                rc = creepage_summary.main(["--hyperdrc", "hd", "--max-memory", "0", "public=" + secret], runner)
                code, rep, secs, mb = creepage_summary.run("hd", secret, [], runner)
            self.assertEqual(rc, 1)
            self.assertEqual(out.getvalue().count("measurement wrapper failed"), 2)
            self.assertNotIn("exit 1", out.getvalue())
            self.assertNotIn(secret, out.getvalue())
            with mock.patch.object(creepage_summary, "run", return_value=(code, rep, secs, mb)) as run:
                ok, line = private_summary.creepage_result("Pinned", "physical", secret, [])
                self.assertEqual(run.call_args.kwargs["max_mb"], 5000)
                self.assertFalse(ok)
                self.assertIn("measurement wrapper failed", line)
                self.assertNotIn(secret, line)

    @mock.patch.object(sys, "platform", "darwin")
    def test_darwin_requires_explicit_opt_out(self):
        run = mock.Mock()
        out = io.StringIO()
        with redirect_stdout(out), redirect_stderr(out):
            for args in ([], ["--max-memory", "100"]):
                self.assertEqual(creepage_summary.main(["--hyperdrc", "hd", "public=b"] + args, run), 1)
        run.assert_not_called()
        self.assertEqual(out.getvalue().count("memory cap unsupported on macOS"), 4)
        self.assertIn("--max-memory 0", out.getvalue())
        self.assertNotIn("exit 1", out.getvalue())
        with redirect_stdout(io.StringIO()):
            self.assertEqual(creepage_summary.main(["--hyperdrc", "hd", "--max-memory", "0", "public=b"], self.fake()), 0)
        for value in ("-1", "0.5"):
            with redirect_stderr(io.StringIO()), self.assertRaises(SystemExit):
                creepage_summary.main(["--hyperdrc", "hd", "--max-memory", value, "public=b"], run)
        with self.assertRaises(ValueError):
            creepage_summary.run("hd", "b", [], run, max_mb=0.5)
        run.assert_not_called()

    @mock.patch.object(sys, "platform", "linux")
    def test_main(self):
        out = io.StringIO()
        with redirect_stdout(out):
            args = ["--hyperdrc", "hd", "pinned=a.kicad_pcb=secret", "private/folder=b.kicad_pcb"]
            rc = creepage_summary.main(args, self.fake())
        self.assertEqual(rc, 0)
        lines = out.getvalue().splitlines()
        self.assertEqual(len(lines), 2 + 4)
        self.assertIn("| pinned | KiCad's model | 3 |", lines[2])
        self.assertIn("| Board 2 | physical | 3 |", lines[5])
        self.assertNotIn("kicad_pcb", out.getvalue())
        self.assertNotIn("private/folder", out.getvalue())
        with redirect_stdout(io.StringIO()):
            self.assertEqual(creepage_summary.main(["--hyperdrc", "hd", "a=b"], self.fake(code=1, write=False)), 1)
            self.assertEqual(creepage_summary.main(["--hyperdrc", "hd", "a=b"], self.fake(code=3)), 1)
            with mock.patch.dict(self.REPORT, complete=False):
                self.assertEqual(creepage_summary.main(["--hyperdrc", "hd", "a=b"], self.fake()), 1)

    # The measuring process uses the `resource` module and an address-space limit: Linux, where
    # the tool is run (CI's mps-board job). macOS doesn't enforce the limit and Windows has no
    # such module.
    @unittest.skipUnless(sys.platform.startswith("linux") or sys.platform == "darwin", "requires resource")
    def test_measure_reports_kib(self):
        # ru_maxrss is in bytes on macOS and KiB on Linux. Use a known value on both.
        for platform, expected in (("darwin", 5), ("linux", 5120)):
            with mock.patch.object(sys, "argv", ["-", "0", "0", "dummy"]), \
                    mock.patch.object(sys, "platform", platform), mock.patch("subprocess.run", return_value=Proc(0)), \
                    mock.patch("resource.getrusage", return_value=mock.Mock(ru_maxrss=5120)), \
                    redirect_stdout(io.StringIO()) as out:
                exec(creepage_summary.MEASURE, {})
            self.assertEqual(out.getvalue().strip(), "0 %d" % expected)

    @unittest.skipUnless(sys.platform.startswith("linux"), "the measuring process is for Linux")
    def test_measure_caps_memory(self):
        # The real measuring process: a run within its cap succeeds; one past it fails.
        ok = subprocess.run([sys.executable, "-c", creepage_summary.MEASURE, "0", "0", sys.executable, "-c", "pass"],
                            capture_output=True, text=True)
        self.assertEqual(ok.stdout.split()[0], "0")
        big = subprocess.run([sys.executable, "-c", creepage_summary.MEASURE, "200", "0", sys.executable, "-c", "x = bytearray(400 << 20)"],
                             capture_output=True, text=True)
        self.assertNotEqual(big.stdout.split()[0], "0")

    @unittest.skipUnless(sys.platform.startswith("linux"), "the measuring process is for Linux")
    def test_measure_stops_the_command_when_out_of_time(self):
        # The real measuring process with a command that would run for a minute: it reports the
        # timeout, and the command is gone (not left running into the next measurement).
        with tempfile.TemporaryDirectory() as tmp:
            pid_file = os.path.join(tmp, "pid")
            child = "import os, sys, time; open(sys.argv[1], 'w').write(str(os.getpid())); time.sleep(60)"
            t0 = time.perf_counter()
            p = subprocess.run([sys.executable, "-c", creepage_summary.MEASURE, "0", "1", sys.executable, "-c", child, pid_file],
                               capture_output=True, text=True, timeout=30)
            self.assertLess(time.perf_counter() - t0, 20)
            self.assertEqual(p.stdout.split()[0], "timeout")
            with open(pid_file) as f:
                pid = int(f.read())
            with self.assertRaises(ProcessLookupError):   # reaped: no such process
                os.kill(pid, 0)


if __name__ == "__main__":
    unittest.main()
