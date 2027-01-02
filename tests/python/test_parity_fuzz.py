#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 Lee Farrand
"""Tests for tools/parity_fuzz.py. Runs without KiCad: kicad-cli and hyperdrc are replaced by a
fake runner that writes reports from the board's text, and the GitHub API by a fake. With HD_BIN
set and kicad-cli on the PATH, a few real seeds run end to end too."""
import io
import json
import math
import os
import random
import re
import shutil
import subprocess
import sys
import tempfile
import unittest
from contextlib import redirect_stderr, redirect_stdout
from unittest import mock

from fake_drc import kicad_report

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, os.path.join(ROOT, "tools"))
import bench  # noqa: E402
import parity_fuzz as pf  # noqa: E402
import schematic  # noqa: E402


class Proc:
    def __init__(self, rc=0, out="", err=""):
        self.returncode, self.stdout, self.stderr = rc, out, err


def segment_uuids(text):
    """uuids of the segments in a board's text, in order."""
    root = bench.parse_sexpr(text)
    return [bench.child(c, "uuid")[1] for c in root[1:] if isinstance(c, list) and c and c[0] == "segment"]


class FakeTools:
    """kicad-cli and hyperdrc in one runner. KiCad reports a clearance finding between the
    planted pair of items whenever both are on the board, and a missing footprint whenever the
    symbol `missing` is in the schematic it was asked to compare with; hyperdrc reports `ours` (by
    default nothing). Every call is recorded."""

    def __init__(self, pair=None, hd_rc=0, hd_writes=True, kicad_writes=True, ours=None, kicad_extra=None, missing=None):
        self.pair, self.hd_rc, self.hd_writes, self.kicad_writes = pair, hd_rc, hd_writes, kicad_writes
        self.ours = ours
        self.kicad_extra = kicad_extra or []
        self.missing = missing
        self.calls = []

    def __call__(self, cmd, capture_output=True, text=True, env=None):
        self.calls.append(cmd)
        if cmd[1:3] == ["sch", "export"]:
            with open(cmd[cmd.index("--output") + 1], "w", encoding="utf-8") as f:
                f.write("(export)")
            return Proc()
        if cmd[1:3] == ["pcb", "drc"]:
            report, board = cmd[cmd.index("--output") + 1], cmd[-1]
            if not self.kicad_writes:
                return Proc(1, err="kicad failed")
            with open(board, encoding="utf-8") as f:
                text = f.read()
            found = list(self.kicad_extra)
            if self.pair and all(('(uuid "%s")' % u) in text for u in self.pair):
                found.append({"type": "clearance", "severity": "error",
                              "items": [{"uuid": self.pair[0]}, {"uuid": self.pair[1]}]})
            parity = []
            if self.missing and "--schematic-parity" in cmd:
                with open(os.path.splitext(board)[0] + ".kicad_sch", encoding="utf-8") as f:
                    if '(reference "%s")' % self.missing in f.read():
                        parity = [{"type": "missing_footprint", "severity": "warning", "items": [],
                                   "description": "Missing footprint"}]
            with open(report, "w", encoding="utf-8") as f:
                json.dump(kicad_report(board, violations=found, schematic_parity=parity), f)
            return Proc(0, out="Found %d schematic parity issues\n" % len(parity) if "--schematic-parity" in cmd else "")
        report = cmd[cmd.index("--report") + 1]
        if self.hd_writes:
            with open(report, "w", encoding="utf-8") as f:
                json.dump({"complete": True, "violations": self.ours or [], "notes": ["n"]}, f)
        return Proc(self.hd_rc, err="boom" if self.hd_rc not in (0, 2, 3) else "")


class Tmp(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.mkdtemp(prefix="pf-test-")

    def tearDown(self):
        shutil.rmtree(self.tmp, ignore_errors=True)


class FormatTests(unittest.TestCase):
    def test_mm(self):
        self.assertEqual(pf.mm(0), "0")
        self.assertEqual(pf.mm(1500000), "1.5")
        self.assertEqual(pf.mm(80000000), "80")
        self.assertEqual(pf.mm(123456789), "123.456789")
        self.assertEqual(pf.mm(-1), "-0.000001")
        self.assertEqual(pf.mm(-2500000), "-2.5")
        self.assertEqual(pf.mm(2.6), "0.000003")          # rounded to whole nm

    def test_rot(self):
        x, y = pf.rot(1, 0, math.pi / 2)
        self.assertAlmostEqual(x, 0)
        self.assertAlmostEqual(y, 1)

    def test_fmt_angle(self):
        self.assertEqual(pf.fmt_angle(90), "90")
        self.assertEqual(pf.fmt_angle(67.6), "67.6")
        self.assertEqual(pf.fmt_angle(12.34567), "12.346")

    def test_parse_seeds(self):
        self.assertEqual(pf.parse_seeds("0:3"), [0, 1, 2])
        self.assertEqual(pf.parse_seeds("5"), [5])
        self.assertEqual(pf.parse_seeds("1, 7,9,"), [1, 7, 9])


def before_drawing_checks(test):
    # Isolate tests of the prefix before the drawing and physical checks.
    return mock.patch.multiple(pf.Gen, physical=lambda self: None, drawing_rules=lambda self: None,
                               mask=lambda self: None, saved_glyph=lambda self, r: None,
                               creepage_graphics=lambda self: None)(test)


def before_footprint_checks(test):
    # Compare the prefix of each board before later steps add items and
    # rules or write schematic fields into existing footprints.
    return mock.patch.multiple(pf.Gen, microvia_classes=lambda self: None, with_schematic=lambda self: None,
                               assertion_rules=lambda self: None, disabled_layers=lambda self: None,
                               pad_checks=lambda self: None, grooves=lambda self: None,
                               m_sliver=lambda self: None, zone_pairs=lambda self: None,
                               connection_width=lambda self: None, mask=lambda self: None,
                               creepage_graphics=lambda self: None, saved_glyph=lambda self, r: None)(test)


class GeneratorTests(Tmp):
    @mock.patch.object(pf.Gen, "skew_rule", lambda self: None)
    @mock.patch.object(pf.Gen, "tuning", lambda self: None)
    @mock.patch.object(pf.Gen, "diff_pair", lambda self: None)
    @before_footprint_checks
    @mock.patch.object(pf.Gen, "graphics", lambda self: None)
    @mock.patch.object(pf.Gen, "texts", lambda self: None)
    @mock.patch.object(pf.Gen, "property_rules", lambda self: None)
    @mock.patch.object(pf.Gen, "grooves", lambda self: None)
    @mock.patch.object(pf.Gen, "m_sliver", lambda self: None)
    @mock.patch.object(pf.Gen, "zone_pairs", lambda self: None)
    @mock.patch.object(pf.Gen, "connection_width", lambda self: None)
    @before_drawing_checks
    def test_via_count(self):
        limits, severities = set(), set()
        for seed in range(0, 200, 8):
            case = pf.generate(seed)
            with mock.patch.object(pf.Gen, "via_count", lambda self: None):
                old = pf.generate(seed)
            self.assertEqual(case.items, old.items)
            self.assertEqual(case.dru[:-1], old.dru)
            rule = bench.parse_sexpr(case.dru[-1])
            constraint = bench.child(rule, "constraint")
            self.assertEqual(constraint[1], "via_count")
            limits.add(int(bench.child(constraint, "min")[1]))
            severities.add(bench.child(rule, "severity")[1])
        self.assertEqual(limits, {0, 1, 2})
        self.assertEqual(severities, {"warning", "error"})
        self.assertNotIn("constraint via_count", pf.generate(1).dru_text())

    @mock.patch.object(pf.Gen, "graphics", lambda self: None)
    @mock.patch.object(pf.Gen, "texts", lambda self: None)
    @mock.patch.object(pf.Gen, "property_rules", lambda self: None)
    @mock.patch.object(pf.Gen, "courtyards", lambda self: None)
    @mock.patch.object(pf.Gen, "m_bored", lambda self: None)
    @mock.patch.object(pf.Gen, "m_via_centre", lambda self: None)
    @before_footprint_checks
    @mock.patch.object(pf.Gen, "grooves", lambda self: None)
    @before_drawing_checks
    def test_tuning_profiles(self):
        severities, missing, gaps = set(), set(), set()
        for seed in range(3, 200, 8):
            case = pf.generate(seed)
            with mock.patch.object(pf.Gen, "tuning", lambda self: None):
                before = pf.generate(seed)
            self.assertEqual(case.items[:-2], before.items)
            self.assertNotIn("tuning_profiles", before.project())
            project = case.project()
            self.assertEqual(project["net_settings"]["meta"]["version"], 5)
            classes = {c["name"]: c.get("tuning_profile") for c in project["net_settings"]["classes"]}
            self.assertEqual(classes["Pair"], "Z90")
            missing.add(classes.get("Unused"))
            severities.add(case.severities["tuning_profile_track_geometries"])
            profile, = project["tuning_profiles"]["tuning_profiles_impedance_geometric"]
            self.assertEqual(profile["profile_name"], "Z90")
            self.assertEqual(profile["layer_entries"][0]["diff_pair_gap"], 200000)
            a, b = [bench.parse_sexpr(t) for t in case.items[-2:]]
            distance = float(bench.child(b, "start")[2]) - float(bench.child(a, "start")[2])
            gaps.add(round((distance - float(bench.child(a, "width")[1])) * 1e6))
        self.assertEqual(severities, {"ignore", "warning", "error"})
        self.assertEqual(missing, {None, "Missing"})
        self.assertLess(min(gaps), 199500)
        self.assertGreater(max(gaps), 200500)

    @mock.patch.object(pf.Gen, "tuning", lambda self: None)
    @mock.patch.object(pf.Gen, "skew_rule", lambda self: None)
    @mock.patch.object(pf.Gen, "length_rule", lambda self: None)
    @mock.patch.object(pf.Gen, "graphics", lambda self: None)
    @mock.patch.object(pf.Gen, "texts", lambda self: None)
    @mock.patch.object(pf.Gen, "property_rules", lambda self: None)
    @mock.patch.object(pf.Gen, "courtyards", lambda self: None)
    @mock.patch.object(pf.Gen, "m_bored", lambda self: None)
    @mock.patch.object(pf.Gen, "m_via_centre", lambda self: None)
    @before_footprint_checks
    @mock.patch.object(pf.Gen, "grooves", lambda self: None)
    @before_drawing_checks
    def test_diff_pair_gaps(self):
        gaps, limits = set(), set()
        for seed in range(0, 200, 8):
            case = pf.generate(seed)
            with mock.patch.object(pf.Gen, "diff_pair", lambda self: None):
                before = pf.generate(seed)
            self.assertEqual(case.items[:-2], before.items)
            self.assertEqual(case.dru[:-1], before.dru)
            self.assertIn("constraint diff_pair_gap", case.dru[-1])
            self.assertIn("constraint diff_pair_uncoupled", case.dru[-1])
            limits.add(bench.parse_sexpr(case.dru[-1])[-1][-1][1])
            self.assertIn(case.severities[bench.UNCOUPLED], {"error", "warning"})
            self.assertIn(case.severities["diff_pair_gap_out_of_range"], {"error", "warning"})
            tracks = [bench.parse_sexpr(t) for t in case.items[-2:]]
            first, second = (case.nets[int(bench.child(t, "net")[1])] for t in tracks)
            self.assertIn((first, second), [("DP_P", "DP_N"), ("DP+", "DP-"), ("DPP_2", "DPN_2")])
            y, z = (float(bench.child(t, "start")[2]) for t in tracks)
            gaps.add(round((z - y) * 1e6) - 200000)
        self.assertTrue(min(gaps) < 349500 and max(gaps) > 650500)
        self.assertTrue({"0.999999mm", "1mm", "1.000001mm", "3.999999mm"} <= limits)
        self.assertNotIn("constraint diff_pair_gap", pf.generate(1).dru_text())

    def test_slivers(self):
        drawings = []
        for seed in range(100):
            gen = pf.Gen(seed)
            for item in gen.build().items:
                if item.startswith("\t(gr_poly ") and "(stroke (width 0) (type default)) (fill yes)" in item:
                    self.assertFalse(gen.creepage)
                    drawings.append(item)
        self.assertGreater(len(drawings), 10)
        self.assertTrue(any('layer "F.Cu"' in item for item in drawings))
        self.assertTrue(any('layer "B.Cu"' in item for item in drawings))

    @mock.patch.multiple(pf.Gen, mask=lambda self: None, saved_glyph=lambda self, r: None,
                         creepage_graphics=lambda self: None)
    def test_physical_rules_and_items(self):
        complete = pf.generate(1)
        self.assertIn("physical_clearance", complete.dru_text())
        gen = pf.Gen(1)
        with mock.patch.object(pf.Gen, "physical", lambda self: None):
            case = gen.build()
        items, rules = list(case.items), list(case.dru)
        self.assertEqual(complete.items[:-2], items)
        self.assertEqual(complete.dru[:-1], rules)
        gen.physical()
        self.assertEqual(case.items[:-2], items)
        self.assertEqual(case.dru[:-1], rules)
        self.assertIn("physical_clearance (min 0.2mm)", case.dru_text())
        self.assertIn("physical_hole_clearance (min 0.35mm)", case.dru_text())
        self.assertIn("PHYSICAL", case.pcb())
        self.assertIn("(via ", case.items[-2])
        self.assertIn("(segment ", case.items[-1])

    def test_flat_footprint_rectangle_keeps_the_copper_regression(self):
        case = pf.generate(104084135)
        self.assertIn("(fp_rect (start 1.15 -1.2) (end -1.8 -1.2)", case.pcb())
        self.assertNotIn("(rule physical ", case.dru_text())

    def test_creepage_graphics(self):
        count = 0
        for seed in range(200):
            case = pf.generate(seed)
            with mock.patch.object(pf.Gen, "creepage_graphics", lambda self: None):
                plain = pf.generate(seed)
            if case.items == plain.items:
                continue
            count += 1
            self.assertEqual(case.items[:-2], plain.items)
            self.assertEqual(case.dru, plain.dru)
            self.assertTrue(any("constraint creepage" in rule for rule in case.dru))
            track, line = (bench.parse_sexpr(item) for item in case.items[-2:])
            self.assertEqual((track[0], line[0]), ("segment", "gr_line"))
            layer = bench.child(line, "layer") or bench.child(line, "layers")
            self.assertEqual(bench.child(track, "layer")[1], layer[1])
        self.assertGreater(count, 10)



    @mock.patch.object(pf.Gen, "saved_glyph", lambda self, r: None)
    def test_mask(self):
        seen = set()
        for seed in range(40):
            case = pf.generate(seed)
            with mock.patch.object(pf.Gen, "mask", lambda self: None):
                plain = pf.generate(seed)
            self.assertEqual(case.items[:len(plain.items)], plain.items)
            extra = " ".join(case.items[len(plain.items):])
            if extra:
                self.assertIn("(solder_mask_margin ", extra)
                self.assertIn("(via ", extra)
                self.assertIn("(gr_line ", extra)
                seen.update(word for word in ("F.Mask", "B.Mask", "(front yes)", "(front no)",
                                              "(solder_mask_margin -") if word in extra)
            dru = case.dru_text() or ""
            seen.update(word for word in ("solder_mask_expansion", "bridged_mask", "solder_mask_sliver") if word in dru)
        self.assertEqual(len(seen), 8, seen)
        g = pf.Gen(0)
        g.cells.clear()
        g.mask_rules()
        self.assertEqual(g.c.dru, [])

    def test_deterministic_per_seed(self):
        for seed in (0, 1, 17, 123456):
            a, b = pf.generate(seed), pf.generate(seed)
            self.assertEqual(a.pcb(), b.pcb())
            self.assertEqual(a.project(), b.project())
            self.assertEqual(a.dru_text(), b.dru_text())
        self.assertNotEqual(pf.generate(1).pcb(), pf.generate(2).pcb())

    def test_written_files_are_identical(self):
        p1 = pf.generate(3).write(os.path.join(self.tmp, "a"))
        p2 = pf.generate(3).write(os.path.join(self.tmp, "b"))
        for ext in (".kicad_pcb", ".kicad_pro"):
            with open(p1[:-10] + ext, "rb") as f1, open(p2[:-10] + ext, "rb") as f2:
                self.assertEqual(f1.read(), f2.read())

    def test_boards_parse_and_uuids_are_unique(self):
        for seed in range(30):
            case = pf.generate(seed)
            text = case.pcb()
            root = bench.parse_sexpr(text)
            self.assertEqual(root[0], "kicad_pcb")
            uuids = [line.split('(uuid "', 1)[1].split('"', 1)[0] for line in text.split("\n") if '(uuid "' in line]
            all_uuids = [u for u in text.split('(uuid "')[1:]]
            self.assertEqual(len({u.split('"', 1)[0] for u in all_uuids}), len(all_uuids), seed)
            self.assertTrue(uuids)
            # the first `fixed` items are the outline
            self.assertGreater(case.fixed, 0)
            for item in case.items[:case.fixed]:
                self.assertIn('(layer "Edge.Cuts")', item)

    def test_rounded_outlines_in_both_forms(self):
        # A rounded outline is four lines and four arcs, or one rectangle with a corner radius.
        # The other items of the board do not depend on the form, except for footprint numbers.
        forms = {}
        for seed in range(80):
            case = pf.generate(seed)
            outline = case.items[:case.fixed]
            corners = [i for i in outline if "(radius " in i]
            arcs = [i for i in outline if i.startswith("\t(gr_arc ")]
            if corners:
                self.assertEqual((len(corners), len(outline)), (1, 1), seed)
                self.assertIn("(start 0 0)", corners[0])
            elif arcs:
                self.assertEqual((len(arcs), len(outline)), (4, 8), seed)
            forms["radius" if corners else "arcs" if arcs else "square"] = seed
        self.assertEqual(set(forms), {"radius", "arcs", "square"})
        seed, real = forms["radius"], pf.random.Random

        def lines_and_arcs(value):
            r = real(value)
            if value == seed * 2654435761 + 101:
                r.random = lambda: 1.0
            return r
        case = pf.generate(seed)
        with mock.patch.object(pf.random, "Random", side_effect=lines_and_arcs):
            other = pf.generate(seed)
        self.assertEqual(other.fixed, 8)

        def rest(c):        # a footprint's number counts the items before it
            return [re.sub(r"\b(NT|[PQJLGFTEZ])(\d+)\b", lambda m: "%s%d" % (m[1], int(m[2]) - c.fixed), i) for i in c.items[c.fixed:] + c.dru]
        self.assertEqual(rest(case), rest(other))

    def test_covers_every_kind_of_item(self):
        seen = set()
        for seed in range(80):
            case = pf.generate(seed)
            text = case.pcb()
            for word in ("(segment ", "(arc ", "(via (at", "(via blind", "(via buried", "(via micro", "(gr_rect ",
                         "(gr_arc ", "(gr_circle ", "(keepout ", "(zone (net", " smd rect ", " smd roundrect ",
                         " smd oval ", " smd circle ", " smd trapezoid ", " smd custom ", "(chamfer ",
                         " thru_hole ", " np_thru_hole ", '(layer "B.Cu") (uuid', "(drill oval"):
                if word in text:
                    seen.add(word)
            if case.zones:
                seen.add("zones")
            if case.dru:
                seen.add("rules")
            if case.inner == 4:
                seen.add("6 layers")
            if case.inner == 0:
                seen.add("2 layers")
        missing = {"(segment ", "(arc ", "(via (at", "(via blind", "(via buried", "(via micro", "(gr_rect ", "(gr_arc ",
                   "(gr_circle ", "(keepout ", "(zone (net", " smd rect ", " smd roundrect ", " smd oval ",
                   " smd circle ", " smd trapezoid ", " smd custom ", "(chamfer ", " thru_hole ", " np_thru_hole ",
                   '(layer "B.Cu") (uuid', "(drill oval", "zones", "rules", "6 layers", "2 layers"} - seen
        self.assertEqual(missing, set())

    @mock.patch.object(pf.Gen, "disabled_layers", lambda self: None)
    @mock.patch.object(pf.Gen, "pad_checks", lambda self: None)
    @mock.patch.object(pf.Gen, "grooves", lambda self: None)
    @mock.patch.object(pf.Gen, "m_sliver", lambda self: None)
    @mock.patch.object(pf.Gen, "zone_pairs", lambda self: None)
    @mock.patch.object(pf.Gen, "connection_width", lambda self: None)
    @before_drawing_checks
    @mock.patch.multiple(pf.Gen, mask=lambda self: None, saved_glyph=lambda self, r: None)
    @mock.patch.object(pf.Gen, "creepage_graphics", lambda self: None)
    def test_schematics(self):
        """About a third of the boards have a schematic. Its symbols, with the footprints, make
        every kind of difference the parity checks look for, and agree often enough to show that
        nothing is reported then."""
        kinds, boards, agree = set(), 0, 0
        for seed in range(80):
            c = pf.generate(seed)
            with mock.patch.object(pf.Gen, "with_schematic", lambda self: None):
                before = pf.generate(seed)
            if c.symbols is None:             # the other boards are what they were
                self.assertEqual(c.pcb(), before.pcb())
                continue
            # Only the fields and attributes of the footprints change, and footprints come after the rest.
            for a, b in zip(c.items, before.items):
                self.assertEqual(*(re.sub(r'\t\t\((?:property "(?!Reference")|attr ).*\n', "", i) for i in (a, b)))
            self.assertTrue(all(i.startswith("\t(footprint ") for i in c.items[len(before.items):]))
            self.assertEqual(c.dru, before.dru)
            boards += 1
            root = bench.parse_sexpr(c.schematic_text(c.symbols))
            self.assertEqual(sum(1 for n in root if isinstance(n, list) and n[0] == "symbol"), len(c.symbols))
            fps = {}
            for f in bench.parse_sexpr(c.pcb())[1:]:
                if isinstance(f, list) and f[0] == "footprint":
                    texts = {n[1]: n[2] for n in f if isinstance(n, list) and n[0] == "property"}
                    if texts["Reference"] in fps:
                        kinds.add("duplicate")
                    fps[texts["Reference"]] = (f[1], texts, bench.child(f, "attr") or [])
            refs = [s["reference"] for s in c.symbols]
            self.assertEqual(len(refs), len(set(refs)))
            if set(fps) - set(refs):
                kinds.add("extra")
            for s in c.symbols:
                if s["reference"] not in fps:
                    kinds.add("missing")
                    continue
                lib_id, texts, attr = fps[s["reference"]]
                same = True
                for kind, differs in (("value", texts["Value"] != s["value"]), ("footprint", lib_id != s["footprint"]),
                                      ("dnp", s["dnp"] != ("dnp" in attr)),
                                      ("bom", s["in_bom"] == ("exclude_from_bom" in attr)),
                                      ("fields", any(texts.get(k) != v for k, v in s["fields"].items()))):
                    if differs:
                        kinds.add(kind)
                        same = False
                agree += same
        self.assertTrue(15 <= boards <= 45, boards)
        self.assertGreater(agree, 20)
        self.assertEqual(kinds, {"duplicate", "extra", "missing", "value", "footprint", "dnp", "bom", "fields"})

    def test_tracks_near_the_centre_of_a_via(self):
        # Track and arc ends at, 1 nm from and at the edge of the centre of a via. The check is on.
        seen = set()
        for seed in range(80):
            case = pf.generate(seed)
            self.assertEqual(case.project()["board"]["design_settings"]["rule_severities"]["track_not_centered_on_via"],
                             "error")
            root = bench.parse_sexpr(case.pcb())
            nm = lambda node, key: tuple(round(float(v) * 1e6) for v in bench.child(node, key)[1:3])
            vias = [(nm(c, "at"), round(float(bench.child(c, "size")[1]) * 1e6)) for c in root[1:]
                    if isinstance(c, list) and c and c[0] == "via"]
            for c in root[1:]:
                if not isinstance(c, list) or not c or c[0] not in ("segment", "arc"):
                    continue
                for end in (nm(c, "start"), nm(c, "end")):
                    for at, size in vias:
                        d = math.hypot(end[0] - at[0], end[1] - at[1])
                        seen.update((c[0], what) for what, hit in (
                            ("centre", d == 0), ("1 nm", d == 1), ("edge", d == size // 2), ("outside", d == size // 2 + 1)) if hit)
            seen.update(w for w in ("(remove_unused_layers yes)", "(padstack (mode custom)", "(padstack (mode front_inner_back)")
                        if w in case.pcb())
        self.assertEqual(seen, {(k, w) for k in ("segment", "arc") for w in ("centre", "1 nm", "edge", "outside")}
                         | {"(remove_unused_layers yes)", "(padstack (mode custom)", "(padstack (mode front_inner_back)"})

    @before_drawing_checks
    def test_groove_widths(self):
        # The board with and without the part that draws the grooves.
        def plain(seed):
            with mock.patch.object(pf.Gen, "grooves", lambda self: None):
                return pf.generate(seed)
        widths, kinds, sides, count = set(), set(), set(), 0
        for seed in range(300):
            case, before = pf.generate(seed), plain(seed)
            width = case.project()["board"]["design_settings"]["rules"].get("min_groove_width")
            self.assertNotIn("min_groove_width", before.rules)
            if width is None:       # nothing else changes
                self.assertEqual((case.pcb(), case.project(), case.dru_text()), (before.pcb(), before.project(), before.dru_text()))
                continue
            count += 1
            widths.add(width)
            self.assertFalse(any("(radius " in i for i in case.items[:case.fixed]), seed)
            self.assertIn("(rule groove ", case.dru[-1])
            self.assertNotIn("(net_tie_pad_groups ", case.pcb(), seed)
            self.assertEqual(case.dru[:-1], before.dru)
            new = "\n".join(i for i in case.items if i not in set(before.items))
            kinds |= {k for k in ("(gr_rect ", "(gr_circle ", "(gr_line ", "np_thru_hole circle", "np_thru_hole oval") if k in new}
            sides |= {k for k in ("(segment ", "(via ", " smd ", "\t(arc ") if k in new}
            # A copper arc near a round wall is not fully checked: a board has the one or the other.
            if any(i.startswith("\t(arc ") for i in case.items):
                self.assertFalse({"(gr_circle ", "(gr_line ", "np_thru_hole"} & {k for k in ("(gr_circle ", "(gr_line ", "np_thru_hole") if k in new})
        self.assertEqual(widths, {g / 1e6 for g in pf.GROOVE_NM})
        self.assertEqual(len(kinds), 5)
        self.assertEqual(len(sides), 4)
        self.assertTrue(50 <= count <= 100, count)

    def test_groove_rule_reaches_custom_pads_before_they_are_drawn(self):
        # Neither seed has a creepage rule until grooves() runs. Keep the
        # pad and its layer overrides, including the endpoints of the arc.
        for seed, primitive in (
            (2027015198, "(gr_circle (center 0.84 -1.36) (end 1.39 -1.36) (width 0) (fill yes))"),
            (2027015249, "(gr_line (start -0.337469 1.45) (end 0.2 1.37) (width 0.1))"),
        ):
            with self.subTest(seed=seed):
                case = pf.generate(seed)
                rules = [r for r in case.dru if "constraint creepage" in r]
                self.assertEqual(len(rules), 1)
                self.assertIn("(rule groove ", rules[0])
                # Earlier drawings can change the generated reference number.
                pads = [i for i in case.items if "np_thru_hole custom" in i and primitive in i]
                self.assertEqual(len(pads), 1)
                self.assertNotIn("(gr_arc ", pads[0])

    def test_second_groove_starts_beyond_the_first(self):
        # A 1 mm rectangle used to overlap the previous one on seed 51.
        rects = re.findall(r'gr_rect \(start ([.\d]+) [.\d]+\) \(end ([.\d]+) ', pf.generate(51).pcb())
        self.assertGreaterEqual(len(rects), 2)
        self.assertAlmostEqual(float(rects[-1][0]) - float(rects[-2][1]), 0.25)

    def test_seeds_of_earlier_nightly_runs_have_no_groove_width(self):
        stored = pf.load_seeds(os.path.join(ROOT, "tools", "parity_seeds.json"))
        nightly = [s for s in stored if s in pf.NO_GROOVES]
        self.assertTrue(nightly)
        for seed in [312, 1506] + nightly + list(range(pf.NO_GROOVES.start, pf.NO_GROOVES.start + 40)) + [pf.NO_GROOVES.stop - 1]:
            self.assertNotIn("min_groove_width", pf.generate(seed).rules)
        self.assertTrue(any("min_groove_width" in pf.generate(s).rules for s in range(pf.NO_GROOVES.stop, pf.NO_GROOVES.stop + 40)))
        # Saved cases after that range must retain the groove that exposed the failure.
        self.assertIn(2027020607, stored)
        self.assertEqual(pf.generate(2027020607).rules["min_groove_width"], 2.0)

    @mock.patch.object(pf.Gen, "thermal_zone", lambda self: None)
    @mock.patch.object(pf.Gen, "property_rules", lambda self: None)
    @mock.patch.object(pf.Gen, "assertion_rules", lambda self: None)
    @before_drawing_checks
    def test_connection_width(self):
        deltas = set()
        for seed in range(150):
            case = pf.generate(seed)
            if "min_connection" not in case.rules:
                continue
            self.assertIn("JNECK", case.items[-2])
            track = bench.parse_sexpr(case.items[-1])
            self.assertEqual(track[0], "segment")
            width = float(bench.child(track, "width")[1])
            deltas.add(round((case.rules["min_connection"] - width) * 1e6) - 12000)
        self.assertEqual(deltas, {-1, 0, 1, 10000})

    @mock.patch.object(pf.Gen, "connection_width", lambda self: None)
    @mock.patch.object(pf.Gen, "pad_generator", lambda self: None)
    @before_drawing_checks
    def test_zone_pairs(self):
        # About a third of the boards have pairs of zones whose outlines overlap, touch or just
        # miss: the last items, so the rest of the board does not depend on them.
        with_pairs, seen = 0, set()
        for seed in range(150):
            gen = pf.Gen(seed)
            gen.zone_pairs = lambda: None
            plain = gen.build()
            case = pf.generate(seed)
            self.assertEqual(case.items[:len(plain.items)], plain.items)
            self.assertEqual((case.dru, case.rules), (plain.dru, plain.rules))
            pairs = case.items[len(plain.items):]
            self.assertEqual(len(pairs) % 2, 0)
            self.assertLessEqual(len(pairs), 6)
            if not pairs:
                continue
            with_pairs += 1
            self.assertTrue(case.zones)
            for a, b in zip(pairs[::2], pairs[1::2]):
                za, zb = bench.parse_sexpr(a), bench.parse_sexpr(b)
                same = [bench.child(za, k) == bench.child(zb, k) for k in ("net", "priority", "layers")]
                seen.add(("net", same[0]))
                seen.add(("priority", same[1]))
                seen.add(("layers", same[2]))
                seen.add(("arc", "(arc " in a))
                seen.add(("hole", a.count("(polygon ") > 1))
        self.assertGreater(with_pairs, 30)
        self.assertLess(with_pairs, 75)
        self.assertEqual(len(seen), 10)          # each of the five both ways

    @mock.patch.object(pf.Gen, "thermal_zone", lambda self: None)
    @mock.patch.object(pf.Gen, "property_rules", lambda self: None)
    @mock.patch.object(pf.Gen, "assertion_rules", lambda self: None)
    @mock.patch.object(pf.Gen, "grooves", lambda self: None)
    @before_drawing_checks
    def test_creepage_rules(self):
        # About a third of the boards have creepage rules, with and without conditions, layers
        # and severities; arc tracks are on boards with them and without them (KiCad's creepage
        # from an arc track is reproduced).
        with_rules, arcs_without, arcs_with, words = 0, 0, 0, set()
        for seed in range(150):
            case = pf.generate(seed)
            dru = [r for r in case.dru if not r.startswith(("(rule text", "(rule m", "(rule s", "(rule d", "(rule p", "(rule f", "(rule length73", "(rule skew74", "(rule count ", "(rule pair "))]
            rules = [r for r in dru if "constraint creepage" in r]
            if not rules:
                arcs_without += "\n\t(arc (start" in case.pcb()
                continue
            with_rules += 1
            arcs_with += "\n\t(arc (start" in case.pcb()                    # an arc track (pads may have arcs)
            self.assertLessEqual(len(rules), 2)
            self.assertEqual(dru[-len(rules):], rules)       # after the other rules
            for r in rules:
                self.assertRegex(r, r"^\(rule c\d+ .*\(constraint creepage \((min|max) [0-9.]+mm\)\)\)$")
                for w in ("(condition ", "(layer ", "(severity warning)", "(max ", "(min "):
                    if w in r:
                        words.add(w)
                if "(condition " not in r:
                    words.add("no condition")
        self.assertGreater(with_rules, 30)
        self.assertLess(with_rules, 75)
        self.assertGreater(arcs_without, 30)
        self.assertGreater(arcs_with, 10)
        self.assertEqual(words, {"(condition ", "(layer ", "(severity warning)", "(max ", "(min ", "no condition"})
        # the same rules every time
        self.assertEqual(pf.generate(7).dru, pf.generate(7).dru)

    @mock.patch.object(pf.Gen, "pad_checks", lambda self: None)
    @mock.patch.object(pf.Gen, "disabled_layers", lambda self: None)
    @mock.patch.object(pf.Gen, "assertion_rules", lambda self: None)
    @mock.patch.object(pf.Gen, "with_schematic", lambda self: None)
    @mock.patch.object(pf.Gen, "microvia_classes", lambda self: None)
    @mock.patch.object(pf.Gen, "thermal_zone", lambda self: None)
    @mock.patch.object(pf.Gen, "from_to", lambda self: None)
    @mock.patch.object(pf.Gen, "skew_rule", lambda self: None)
    @mock.patch.object(pf.Gen, "length_rule", lambda self: None)
    @mock.patch.object(pf.Gen, "via_count", lambda self: None)
    @mock.patch.object(pf.Gen, "tuning", lambda self: None)
    @mock.patch.object(pf.Gen, "diff_pair", lambda self: None)
    @mock.patch.object(pf.Gen, "split_net", lambda self: None)
    @mock.patch.object(pf.Gen, "joined_copper", lambda self: None)     # it comes after the shape rules
    @mock.patch.object(pf.Gen, "texts", lambda self: None)
    @mock.patch.object(pf.Gen, "graphics", lambda self: None)
    @mock.patch.object(pf.Gen, "property_rules", lambda self: None)
    @mock.patch.object(pf.Gen, "courtyards", lambda self: None)
    @mock.patch.object(pf.Gen, "m_bored", lambda self: None)
    @mock.patch.object(pf.Gen, "m_via_centre", lambda self: None)
    @mock.patch.object(pf.Gen, "fields", lambda self: None)
    @mock.patch.object(pf.Gen, "grooves", lambda self: None)
    @mock.patch.object(pf.Gen, "m_sliver", lambda self: None)
    @mock.patch.object(pf.Gen, "connection_width", lambda self: None)
    @mock.patch.object(pf.Gen, "zone_pairs", lambda self: None)
    @before_drawing_checks
    @mock.patch.object(pf.Gen, "mask", lambda self: None)
    @mock.patch.object(pf.Gen, "creepage_graphics", lambda self: None)
    def test_shape_rules(self):
        # Two boards in five have track_angle and track_segment_length rules, after every other
        # rule, with motifs drawn after every other item but the faulty pads: the rest of the board is as before.
        with_rules, words = 0, set()
        for seed in range(150):
            case = pf.generate(seed)
            rules = [r for r in case.dru if r.startswith("(rule s")]
            with mock.patch.object(pf.Gen, "shape_rules", lambda self: None):
                before = pf.generate(seed)
            self.assertEqual([r for r in case.dru if not r.startswith("(rule s")], before.dru)
            self.assertEqual(case.items[:len(before.items)], before.items)
            if not rules:
                self.assertEqual(case.pcb(), before.pcb())
                continue
            with_rules += 1
            self.assertGreater(len(case.items), len(before.items))
            for r in rules:
                # an angle has no unit, a length must have one
                self.assertRegex(r, r"^\(rule s\d+ .*\(constraint (track_angle( \((min|max) [0-9]+\))+"
                                    r"|track_segment_length( \((min|max) [0-9.]+mm\))+)\)\)$")
                words.update(w for w in ("track_angle", "track_segment_length", "(condition ", "(layer ",
                                         "(severity warning)", "(severity ignore)", "(max ", "(min ") if w in r)
            added = "\n".join(case.items[len(before.items):])
            words.update(w for w in ("(segment ", "(arc ", " smd ", " thru_hole ", "(drill (offset", "(chamfer ",
                                     "(rect_delta ", "(roundrect_rratio ") if w in added)
        self.assertGreater(with_rules, 40)
        self.assertLess(with_rules, 80)
        self.assertEqual(words, {"track_angle", "track_segment_length", "(condition ", "(layer ", "(severity warning)",
                                 "(severity ignore)", "(max ", "(min ", "(segment ", "(arc ", " smd ", " thru_hole ",
                                 "(drill (offset", "(chamfer ", "(rect_delta ", "(roundrect_rratio "})

    @mock.patch.object(pf.Gen, "pad_checks", lambda self: None)
    @mock.patch.object(pf.Gen, "disabled_layers", lambda self: None)
    @mock.patch.object(pf.Gen, "assertion_rules", lambda self: None)
    @mock.patch.object(pf.Gen, "with_schematic", lambda self: None)
    @mock.patch.object(pf.Gen, "microvia_classes", lambda self: None)
    @mock.patch.object(pf.Gen, "thermal_zone", lambda self: None)
    @mock.patch.object(pf.Gen, "from_to", lambda self: None)
    @mock.patch.object(pf.Gen, "skew_rule", lambda self: None)
    @mock.patch.object(pf.Gen, "length_rule", lambda self: None)
    @mock.patch.object(pf.Gen, "via_count", lambda self: None)
    @mock.patch.object(pf.Gen, "tuning", lambda self: None)
    @mock.patch.object(pf.Gen, "diff_pair", lambda self: None)
    @mock.patch.object(pf.Gen, "split_net", lambda self: None)
    @mock.patch.object(pf.Gen, "joined_copper", lambda self: None)
    @mock.patch.object(pf.Gen, "texts", lambda self: None)
    @mock.patch.object(pf.Gen, "graphics", lambda self: None)
    @mock.patch.object(pf.Gen, "courtyards", lambda self: None)
    @mock.patch.object(pf.Gen, "m_bored", lambda self: None)
    @mock.patch.object(pf.Gen, "m_via_centre", lambda self: None)
    @mock.patch.object(pf.Gen, "fields", lambda self: None)
    @mock.patch.object(pf.Gen, "shape_rules", lambda self: None)
    @mock.patch.object(pf.Gen, "property_rules", lambda self: None)
    @mock.patch.object(pf.Gen, "grooves", lambda self: None)
    @mock.patch.object(pf.Gen, "connection_width", lambda self: None)
    @mock.patch.object(pf.Gen, "zone_pairs", lambda self: None)
    @mock.patch.object(pf.Gen, "m_sliver", lambda self: None)
    @before_drawing_checks
    @mock.patch.object(pf.Gen, "mask", lambda self: None)
    @mock.patch.object(pf.Gen, "creepage_graphics", lambda self: None)
    def test_membership(self):
        with mock.patch.object(pf.Gen, "membership", lambda self: None):
            before = [pf.generate(s) for s in range(60)]
        used, functions, nested, inside, sheets = 0, set(), 0, 0, set()
        for old in before:
            case = pf.generate(old.seed)
            rules = case.dru[len(old.dru):]
            self.assertEqual(case.dru[:len(old.dru)], old.dru)
            groups = [i for i in case.items if i.startswith("\t(group ")]
            self.assertEqual(bool(rules), bool(groups))
            if not rules:                     # the other boards are what they were
                self.assertEqual(case.pcb(), old.pcb())
                continue
            used += 1
            # nothing of the board goes away, and nothing moves
            self.assertEqual(len(case.items) - len(groups), len(old.items))
            for a, b in zip(case.items, old.items):
                self.assertEqual(re.sub(r'\t\t\((?:sheetname|group) .*\n', "", a), b)
            functions |= set(re.findall(r"memberOf\w*", " ".join(rules)))
            sheets |= set(re.findall(r'\(sheetname "([^"]+)"\)', case.pcb()))
            inside += case.pcb().count("\t\t(group ")
            ids = set(re.findall(r'\(uuid "([^"]+)"\)', case.pcb()))
            own = {re.search(r'\(uuid "([^"]+)"\)', g).group(1) for g in groups}
            named = [m for g in groups for m in re.findall(r'"([^"]+)"', g[g.index("(members"):])]
            self.assertLessEqual(set(named), ids)
            self.assertEqual(len(named), len(set(named)))
            nested += len(own & set(named))
        self.assertTrue(10 <= used <= 32, used)
        self.assertEqual(functions, {"memberOf", "memberOfGroup", "memberOfSheet", "memberOfSheetOrChildren"})
        self.assertEqual(sheets, set(pf.Gen.SHEETS))
        self.assertGreater(nested, 0)
        self.assertGreater(inside, 0)

    def test_text_variables(self):
        boards = " ".join(pf.generate(seed).pcb() for seed in range(80))
        for token in ("${MISSING}", "${LAYER}", "${TITLE}", "${TXT1:REFERENCE}", "${DRC_ERROR stop}",
                      "${DRC_WARNING A}${DRC_WARNING A}", r"\${DRC_ERROR escaped}", "${DRC_WARNING}"):
            self.assertIn(token, boards, token)

    @mock.patch.object(pf.Gen, "grooves", lambda self: None)
    @mock.patch.object(pf.Gen, "connection_width", lambda self: None)
    @mock.patch.object(pf.Gen, "zone_pairs", lambda self: None)
    @mock.patch.object(pf.Gen, "m_sliver", lambda self: None)
    @mock.patch.object(pf.Gen, "pad_checks", lambda self: None)
    @mock.patch.object(pf.Gen, "disabled_layers", lambda self: None)
    @mock.patch.object(pf.Gen, "assertion_rules", lambda self: None)
    @mock.patch.object(pf.Gen, "with_schematic", lambda self: None)
    @before_drawing_checks
    @mock.patch.multiple(pf.Gen, mask=lambda self: None, saved_glyph=lambda self, r: None)
    @mock.patch.object(pf.Gen, "creepage_graphics", lambda self: None)
    def test_microvia_classes(self):
        # Net classes with microvia sizes of their own, on boards that have microvias; Default at
        # times with another diameter than the board's minimum, or with none.
        without, defaults, at, nets = 0, set(), set(), set()
        for seed in range(150):
            case = pf.generate(seed)
            classes = {c["name"]: c for c in case.project()["net_settings"]["classes"]}
            if "UA" not in classes:
                without += 1
                self.assertNotIn('"UA1"', case.pcb())
                continue
            self.assertGreater(case.inner, 0)
            self.assertNotIn("microvia_diameter", classes["UC"])
            self.assertEqual(len({classes[c]["priority"] for c in ("UA", "UB", "UC")}), 3)
            least = case.rules["min_microvia_diameter"]
            dflt = classes["Default"].get("microvia_diameter")
            self.assertNotIn(None, classes["Default"].values())
            defaults.add("none" if dflt is None else "smaller" if dflt < least else "larger" if dflt > least else "equal")
            sizes = {"class": pf.nm(classes["UA"]["microvia_diameter"]), "board": pf.nm(least)}
            for item in case.items[-14:]:                    # the last items: two rows of seven
                self.assertTrue(item.startswith("\t(via micro "), item)
                via = bench.parse_sexpr(item)
                size, drill = (pf.nm(float(bench.child(via, k)[1])) for k in ("size", "drill"))
                self.assertLess(drill, size)
                net = case.nets[int(bench.child(via, "net")[1])]
                nets.add(net)
                at.update((k, (size > v) - (size < v)) for k, v in sizes.items() if net == "UA1")
        self.assertGreater(without, 50)
        self.assertLess(without, 120)
        self.assertEqual(defaults, {"none", "smaller", "larger", "equal"})
        self.assertEqual(nets, {"UA1", "UB1", "UC1", "UAB1", "UAC1", "U1", ""})
        self.assertEqual(at, {(k, s) for k in ("class", "board") for s in (-1, 0, 1)})

    @mock.patch.object(pf.Gen, "grooves", lambda self: None)
    @mock.patch.object(pf.Gen, "connection_width", lambda self: None)
    @mock.patch.object(pf.Gen, "zone_pairs", lambda self: None)
    @mock.patch.object(pf.Gen, "m_sliver", lambda self: None)
    @mock.patch.object(pf.Gen, "pad_checks", lambda self: None)
    @mock.patch.object(pf.Gen, "disabled_layers", lambda self: None)
    @mock.patch.object(pf.Gen, "assertion_rules", lambda self: None)
    @mock.patch.object(pf.Gen, "with_schematic", lambda self: None)
    @before_drawing_checks
    @mock.patch.multiple(pf.Gen, mask=lambda self: None, saved_glyph=lambda self, r: None)
    @mock.patch.object(pf.Gen, "creepage_graphics", lambda self: None)
    def test_microvia_classes_leave_the_other_items_alone(self):
        # Seeds recorded as failing must keep their boards: the new items only follow the others.
        real = pf.Gen.microvia_classes
        try:
            for seed in range(20):
                pf.Gen.microvia_classes = lambda self: None
                old = pf.generate(seed)
                pf.Gen.microvia_classes = real
                new = pf.generate(seed)
                self.assertEqual(new.items[:len(old.items)], old.items)
                self.assertEqual(new.nets[:len(old.nets)], old.nets)
                self.assertEqual((new.rules, new.dru, new.inner), (old.rules, old.dru, old.inner))
        finally:
            pf.Gen.microvia_classes = real

    @mock.patch.object(pf.Gen, "grooves", lambda self: None)
    @mock.patch.object(pf.Gen, "pad_checks", lambda self: None)
    @mock.patch.object(pf.Gen, "disabled_layers", lambda self: None)
    @before_drawing_checks
    @mock.patch.multiple(pf.Gen, mask=lambda self: None, saved_glyph=lambda self, r: None)
    def test_assertion_rules(self):
        # About two boards in five have assertions, after the other rules, about every type of
        # item and never about one that hyperdrc doesn't read (text).
        with_rules, seen = 0, set()
        for seed in range(200):
            case = pf.generate(seed)
            rules = [r for r in case.dru if "constraint assertion" in r]
            with mock.patch.object(pf.Gen, "assertion_rules", lambda self: None):
                before = pf.generate(seed)
            self.assertEqual((case.pcb(), case.dru[:len(before.dru)]), (before.pcb(), before.dru))
            self.assertEqual(len(case.dru), len(before.dru) + len(rules))
            if not rules:
                continue
            with_rules += 1
            self.assertLessEqual(len(rules), 3)
            self.assertEqual(case.dru[-len(rules):], rules)
            for r in rules:
                m = re.match(r'\(rule a\d+ (?:\(severity \w+\) )?(?:\(layer [^)]*\) )?\(condition "([^"]+)"\) '
                             r'\(constraint assertion "([^"]+)"\)\)$', r)
                self.assertIsNotNone(m, r)
                cond, test = m.groups()
                self.assertRegex(cond, r"^A\.(Type|NetClass|NetName) == '")
                self.assertNotIn("||", cond)
                if "'Graphic'" in cond:
                    self.assertIn("A.Layer == 'Edge.Cuts'", cond)
                for w in ("'Track'", "'Via'", "'Pad'", "'Zone'", "'Footprint'", "'Graphic'", "A.NetClass =="):
                    if w in cond:
                        seen.add(w)
                for w in ("A.Width ", "A.Diameter ", "A.Hole ", "intersectsArea", "enclosedByArea", "existsOnLayer", "L.Layer",
                          "A.Layer", "memberOfFootprint", "memberOfGroup", "memberOfSheet(", "memberOfSheetOrChildren", "A.Reference",
                          "&&", "||", "!A."):
                    if w in test:
                        seen.add(w)
                for w in ("(severity warning)", "(severity exclusion)", "(layer "):
                    if w in r:
                        seen.add(w)
        self.assertGreater(with_rules, 55)
        self.assertLess(with_rules, 105)
        self.assertEqual(seen, {"'Track'", "'Via'", "'Pad'", "'Zone'", "'Footprint'", "'Graphic'", "A.NetClass ==", "A.Width ",
                                "A.Diameter ", "A.Hole ", "intersectsArea", "enclosedByArea", "existsOnLayer", "L.Layer",
                                "A.Layer", "memberOfFootprint", "memberOfGroup", "memberOfSheet(", "memberOfSheetOrChildren",
                                "A.Reference", "&&", "||", "!A.", "(severity warning)",
                                "(severity exclusion)", "(layer "})

    @mock.patch.object(pf.Gen, "grooves", lambda self: None)
    @mock.patch.object(pf.Gen, "pad_checks", lambda self: None)
    @before_drawing_checks
    @mock.patch.multiple(pf.Gen, mask=lambda self: None, saved_glyph=lambda self, r: None)
    def test_items_on_disabled_layers(self):
        # About one board in seven has items on copper layers it does not use: every kind, and
        # rules that name such a layer. They come after everything else.
        boards, kinds, vias, words = 0, set(), set(), set()
        for seed in range(400):
            case = pf.generate(seed)
            off = lambda name: name.startswith("In") and name not in case.copper()
            found = 0
            for text in case.items:
                item = bench.parse_sexpr(text)
                parts = [item] + [c for c in item[1:] if isinstance(c, list)]
                for part in parts:
                    # A via's padstack sets sizes. Its "Inner" entry is not a board layer.
                    if part[0] == "padstack":
                        continue
                    names = [n for c in part[1:] if isinstance(c, list) and c and c[0] in ("layer", "layers") for n in c[1:]]
                    if any(off(n) for n in names):
                        found += 1
                        kinds.add(part[0])
                        if part[0] == "via":
                            vias.add(part[1] if isinstance(part[1], str) else "through")
            boards += bool(found)
            rules = [r for r in case.dru if r.startswith("(rule disabled")]
            self.assertEqual(case.dru[len(case.dru) - len(rules):], rules)
            self.assertTrue(found or not rules)
            for r in rules:
                words.update(w for w in ("(layer inner)", '(layer "In*.Cu")', "A.Layer ==", "existsOnLayer", "disallow") if w in r)
        self.assertGreater(boards, 35)
        self.assertLess(boards, 85)
        self.assertEqual(vias, {"through", "blind", "buried", "micro"})
        self.assertEqual(words, {"(layer inner)", '(layer "In*.Cu")', "A.Layer ==", "existsOnLayer", "disallow"})
        self.assertLessEqual({"segment", "arc", "via", "zone", "gr_line", "gr_arc", "gr_circle", "gr_rect", "gr_poly", "gr_curve",
                              "gr_text", "gr_text_box", "property", "fp_text", "fp_text_box", "fp_line", "fp_poly", "pad"}, kinds)

    @mock.patch.object(pf.Gen, "groove_rng", lambda self: None)
    @mock.patch.object(pf.Gen, "connection_width", lambda self: None)
    @mock.patch.object(pf.Gen, "zone_pairs", lambda self: None)
    @mock.patch.object(pf.Gen, "m_sliver", lambda self: None)
    @mock.patch.object(pf.Gen, "disabled_layers", lambda self: None)
    @mock.patch.object(pf.Gen, "graphics", lambda self: None)
    @before_drawing_checks
    @mock.patch.multiple(pf.Gen, mask=lambda self: None, saved_glyph=lambda self, r: None)
    @mock.patch.object(pf.Gen, "creepage_graphics", lambda self: None)
    def test_faulty_pads_and_net_ties(self):
        # Most of the boards without zones. They come last and from a generator of their own, so
        # the other items of a seed stay as they were.
        some, ties, creepage, words = 0, 0, 0, set()
        for seed in range(120):
            case = pf.generate(seed)
            odd = [i for i in case.items if re.search(r'"fuzz:[DT]\d+"', i)]
            self.assertEqual(case.paste, '"F.Paste" user' in case.pcb())
            if not odd:
                continue
            self.assertEqual(case.items[-len(odd):], odd)
            self.assertTrue(case.paste)
            self.assertFalse(case.zones)  # KiCad's writer changes such pads
            some += 1
            tie = [i for i in odd if "(net_tie_pad_groups " in i]
            ties += bool(tie)
            if any("constraint creepage" in r for r in case.dru):
                creepage += 1
                self.assertFalse(tie)
                # an arc or a ring near a curved edge is not fully checked
                self.assertFalse(any(re.search(r"_arc |_circle [^c]*center[^f]*\(fill no\)", i) for i in odd))
            for w in ("(fp_line ", "(fp_arc ", "(fp_circle ", "(fp_rect ", "(fp_poly ", "(gr_line ", "(gr_arc ", "(gr_circle ",
                      "(gr_rect ", "(gr_poly ", "(mode custom)", "(mode front_inner_back)", "(property ", "(clearance -",
                      "(solder_mask_margin -", "(solder_paste_margin -", "(solder_paste_margin_ratio ", " connect ", "(rect_delta ",
                      "(chamfer_ratio -", "(offset ", "(drill oval "):
                if any(w in i for i in odd):
                    words.add(w)
        self.assertGreater(some, 40)
        self.assertLess(some, 80)
        self.assertGreater(ties, 25)
        self.assertGreater(creepage, 10)
        self.assertEqual(len(words), 22, words)
        g = pf.Gen(1)
        g.cells = []                                      # a full board: nothing to add
        g.m_odd_pads(random.Random(1))
        g.m_net_tie(random.Random(1))
        self.assertEqual(g.c.items, [])

    def test_footprint_checks_generate_both_severities_and_repeated_unknown_numbers(self):
        severities, attrs = set(), set()
        for seed in range(60):
            case = pf.generate(seed)
            settings = case.project()["board"]["design_settings"]
            levels = settings.get("rule_severities", {})
            if "footprint" not in levels:
                continue
            severities.add((levels["footprint"], levels["footprint_type_mismatch"]))
            for item in case.items:
                if re.search(r'"fuzz:T\d+"', item) and "(net_tie_pad_groups " in item:
                    self.assertIn('"X,X"', item)
                    attrs.add("tie")
                if '"fuzz:D' in item:
                    attrs.add(re.search(r"\(attr (\w+)\)", item)[1])
        self.assertEqual(attrs, {"smd", "through_hole", "tie"})
        self.assertEqual(severities, {("warning", "error"), ("error", "warning")})

    def test_a_hole_as_wide_as_its_pad_is_not_turned(self):
        # Turned, HyperDRC can't decide whether such a hole leaves copper (less than 1 nm).
        equal = turned = 0
        for seed in range(200):
            for i in pf.generate(seed).items:
                fp = re.search(r'\(footprint "fuzz:D\d+".*?\(at \S+ \S+ (\S+)\)', i, re.S)
                pad = re.search(r"thru_hole \w+ \(at [^)]*\) \(size (\S+) (\S+)\) \(drill (?:oval )?([\d.]+)(?: ([\d.]+))?", i)
                if not fp or not pad:
                    continue
                if {pad[3], pad[4]} & {pad[1], pad[2]}:
                    equal += 1
                    self.assertEqual(float(fp[1]) % 90, 0, i)
                else:
                    turned += float(fp[1]) % 90 != 0
        self.assertGreater(equal, 10)
        self.assertGreater(turned, 10)

    def test_dangling_severities_and_rules(self):
        severities, actions = set(), set()
        for seed in range(80):
            c = pf.generate(seed)
            settings = c.project()["board"]["design_settings"]
            self.assertEqual(settings["rule_severities"], {"track_not_centered_on_via": "error", **c.severities})
            self.assertLessEqual(set(c.severities), set(bench.PARITY_TYPES) | {
                                                     "footprint", "footprint_type_mismatch", "track_dangling", "via_dangling", "unconnected_items",
                                                     "isolated_copper", "starved_thermal", "skew_out_of_range",
                                                     "diff_pair_gap_out_of_range", "tuning_profile_track_geometries",
                                                     bench.UNCOUPLED, "courtyards_overlap", "missing_courtyard", "malformed_courtyard",
                                                     "pth_inside_courtyard", "npth_inside_courtyard", "copper_sliver"})
            severities.update(c.severities.values())
            for rule in c.dru:
                if "via_dangling" in rule:
                    actions.update(a for a in ("ignore", "error") if "(severity %s)" % a in rule)
                    if "(severity" not in rule:
                        actions.add("none")
        self.assertEqual(severities, {"error", "warning", "ignore"})
        self.assertEqual(actions, {"ignore", "error", "none"})

    def test_thermal_zones(self):
        seen = set()
        for seed in range(20):
            g = pf.Gen(seed)
            g.thermal_zone()
            self.assertTrue(g.c.zones)
            self.assertIn("FLOAT", g.c.pcb())
            self.assertIn("island_removal_mode 1", g.c.pcb())
            seen.add(g.c.rules["min_resolved_spokes"])
        self.assertEqual(seen, {2, 3, 4})

    def test_from_to(self):
        seen, counts = set(), set()
        for seed in range(100):
            g = pf.Gen(seed)
            g.from_to()
            counts.add(len(g.c.dru))
            if not g.c.dru:
                self.assertFalse(g.c.items)
                continue
            self.assertEqual(g.c.pcb().count("(segment "), 3)
            self.assertEqual(g.c.pcb().count(" smd circle "), 3)
            self.assertEqual("(via " in g.c.pcb(), len(g.c.dru) == 2)
            args = re.search(r"fromTo\('([^']+)', '([^']+)'\)", g.c.dru[0]).groups()
            self.assertIn("FT1-1", args)
            seen.update(args)
            for rule in g.c.dru:
                self.assertIn("A.fromTo('%s', '%s')" % args, rule)
        self.assertEqual(counts, {0, 1, 2})
        self.assertEqual(seen, {"FT1-1", "FT2", "ft2-?", "FT3-*", "FT?-1", "FT2*", "MISSING"})

    @mock.patch.object(pf.Gen, "skew_rule", lambda self: None)
    @mock.patch.object(pf.Gen, "tuning", lambda self: None)
    @mock.patch.object(pf.Gen, "diff_pair", lambda self: None)
    @mock.patch.object(pf.Gen, "via_count", lambda self: None)
    @before_footprint_checks
    @mock.patch.object(pf.Gen, "graphics", lambda self: None)
    @mock.patch.object(pf.Gen, "texts", lambda self: None)
    @mock.patch.object(pf.Gen, "property_rules", lambda self: None)
    @mock.patch.object(pf.Gen, "grooves", lambda self: None)
    @before_drawing_checks
    def test_length_rules(self):
        words = set()
        for seed in range(60):
            case = pf.generate(seed)
            with mock.patch.object(pf.Gen, "length_rule", lambda self: None):
                old = pf.generate(seed)
            self.assertEqual(case.pcb(), old.pcb())
            self.assertEqual(case.dru[:len(old.dru)], old.dru)
            for rule in case.dru[len(old.dru):]:
                self.assertIn("(constraint length ", rule)
                words.update(w for w in ("SPLIT", "fromTo", "layer outer", "severity warning",
                                         "(min ", "(max ", "(opt ", "3.999999mm", "4.000001mm") if w in rule)
        self.assertEqual(len(words), 9, words)

    @before_footprint_checks
    @mock.patch.object(pf.Gen, "graphics", lambda self: None)
    @mock.patch.object(pf.Gen, "texts", lambda self: None)
    @mock.patch.object(pf.Gen, "property_rules", lambda self: None)
    @mock.patch.object(pf.Gen, "grooves", lambda self: None)
    @before_drawing_checks
    def test_skew_rules(self):
        words = set()
        for seed in range(120):
            case = pf.generate(seed)
            with mock.patch.object(pf.Gen, "skew_rule", lambda self: None):
                old = pf.generate(seed)
            self.assertEqual(case.pcb(), old.pcb())
            self.assertEqual(case.dru[:len(old.dru)], old.dru)
            for rule in case.dru[len(old.dru):]:
                self.assertIn("(constraint skew ", rule)
                words.update(w for w in ("SPLIT", "inDiffPair", "within_diff_pairs", "layer outer",
                                         "severity warning", "(min ", "(max ", "(opt ",
                                         "(constraint length ", "0.499999mm", "0.500001mm") if w in rule)
        self.assertEqual(len(words), 11, words)

    def test_split_nets(self):
        seen = set()
        for seed in range(30):
            gen = pf.Gen(seed)
            gen.split_net()
            self.assertEqual(gen.c.nets, ["", "SPLIT", "SINGLE"])
            self.assertEqual(gen.c.pcb().count(" smd circle "), 5)
            seen.add((gen.c.zones, gen.c.pcb().count("(segment ")))
        self.assertEqual(seen, {(True, 1), (True, 2), (False, 1), (False, 2)})

    @mock.patch.object(pf.Gen, "thermal_zone", lambda self: None)
    @mock.patch.object(pf.Gen, "from_to", lambda self: None)
    @mock.patch.object(pf.Gen, "skew_rule", lambda self: None)
    @mock.patch.object(pf.Gen, "length_rule", lambda self: None)
    @mock.patch.object(pf.Gen, "via_count", lambda self: None)
    @mock.patch.object(pf.Gen, "tuning", lambda self: None)
    @mock.patch.object(pf.Gen, "diff_pair", lambda self: None)
    @mock.patch.object(pf.Gen, "split_net", lambda self: None)
    @mock.patch.object(pf.Gen, "graphics", lambda self: None)
    @mock.patch.object(pf.Gen, "texts", lambda self: None)
    @mock.patch.object(pf.Gen, "property_rules", lambda self: None)
    @mock.patch.object(pf.Gen, "courtyards", lambda self: None)
    @mock.patch.object(pf.Gen, "m_bored", lambda self: None)
    @mock.patch.object(pf.Gen, "m_via_centre", lambda self: None)
    @before_footprint_checks
    @mock.patch.object(pf.Gen, "grooves", lambda self: None)
    @before_drawing_checks
    def test_joined_copper_comes_last(self):
        # The motif for dangling items has its own random numbers and runs after the others, so
        # it adds to a seed's board and changes nothing else on it.
        with mock.patch.object(pf.Gen, "joined_copper"):
            before = [pf.generate(seed) for seed in range(12)]
        for seed, old in enumerate(before):
            new = pf.generate(seed)
            self.assertGreater(len(new.items), len(old.items))
            self.assertEqual(new.items[:len(old.items)], old.items)
            self.assertEqual(new.dru[:len(old.dru)], old.dru)

    def test_arcs_start_at_pads_of_every_shape(self):
        # KiCad connects an arc to a rectangle on the axes by a rule of its own.
        met = set()
        for seed in range(60):
            g = pf.Gen(seed)
            g.c.net("N")
            g.netnames = ["N"]
            with mock.patch.object(g, "pad_body", side_effect=lambda shape, *a, **k: met.add(shape) or ""):
                g.m_arc_pad()
            self.assertEqual(sum(item.startswith("\t(arc") for item in g.c.items), 1)
        self.assertEqual(met, {"rect", "roundrect", "trapezoid", "oval", "circle"})

    @mock.patch.object(pf.Gen, "property_rules", lambda self: None)
    @mock.patch.object(pf.Gen, "courtyards", lambda self: None)
    @mock.patch.object(pf.Gen, "m_bored", lambda self: None)
    @mock.patch.object(pf.Gen, "m_via_centre", lambda self: None)
    @before_footprint_checks
    @mock.patch.object(pf.Gen, "grooves", lambda self: None)
    @mock.patch.object(pf.Gen, "physical", lambda self: None)
    @mock.patch.object(pf.Gen, "mask", lambda self: None)
    def test_texts(self):
        seen = set()
        for seed in range(40):
            case = pf.generate(seed)
            with mock.patch.object(pf.Gen, "texts", lambda self: None):
                plain = pf.generate(seed)
            self.assertEqual(case.items[:len(plain.items)], plain.items)
            extra = " ".join(case.items[len(plain.items):] + case.dru[len(plain.dru):])
            seen.update(word for word in ("gr_text ", "gr_text_box", "fp_text ", "fp_text_box", "property ",
                                          "hide yes", "justify mirror", "bold yes", "text_height", "text_thickness",
                                          "disallow graphic", "disallow text", "gr_line", "fp_line", "test:Stroke", "italic yes", "~{X}", "R_{1}", "test:Silk", "F.Mask", "B.Mask", "silk_clearance")
                        if word in extra)
        self.assertEqual(len(seen), 22, seen)  # The next test checks saved glyphs separately.

    def test_saved_glyph_keeps_other_probes(self):
        seen = False
        for seed in range(40):
            case = pf.generate(seed)
            with mock.patch.object(pf.Gen, "saved_glyph", lambda self, r: None):
                old = pf.generate(seed)
            items = [item for item in case.items if "render_cache" not in item]
            seen |= len(items) < len(case.items)
            self.assertEqual(case.pcb(items), old.pcb())
            probes = [rule for rule in case.dru if rule.startswith("(rule text_glyph ")]
            self.assertEqual(len(probes), len(case.items) - len(items))
            if probes:
                self.assertIn('(layer "User.1")', probes[0])
                self.assertIn('(constraint text_thickness (min 0.1mm))', probes[0])
                self.assertIn('(39 "User.1" user)', case.pcb())
            self.assertEqual([rule for rule in case.dru if rule not in probes], old.dru)
            self.assertEqual(case.project(), old.project())
        self.assertTrue(seen)

    @mock.patch.object(pf.Gen, "texts", lambda self: None)
    @mock.patch.object(pf.Gen, "property_rules", lambda self: None)
    @mock.patch.object(pf.Gen, "courtyards", lambda self: None)
    @mock.patch.object(pf.Gen, "m_bored", lambda self: None)
    @mock.patch.object(pf.Gen, "m_via_centre", lambda self: None)
    @before_footprint_checks
    @mock.patch.object(pf.Gen, "physical", lambda self: None)
    def test_graphics(self):
        """Copper graphics of every shape on the board and in footprints, filled and not, net ties
        and rules about graphics. This step skips boards with creepage rules. The separate
        creepage_graphics step adds their drawings later."""
        seen, boards = set(), 0
        for seed in range(150):
            case = pf.generate(seed)
            graphics = []
            # A slot can have several edge segments in one shrinkable item.
            for node in bench.parse_sexpr(case.pcb()):
                if not isinstance(node, list):
                    continue
                for g in [node] + [c for c in node if isinstance(c, list)]:
                    layers = (bench.child(g, "layer") or bench.child(g, "layers") or ["", ""])[1:] if g[0][:3] in ("gr_", "fp_") else []
                    if any(n.endswith(".Cu") for n in layers):
                        graphics.append(g)
                        seen.add(g[0])
                        seen.add("fill " + (bench.child(g, "fill") or ["", "none"])[1])
                        seen.update(k for k in ("radius", "layers", "net") if bench.child(g, k))
                        if any(c[0] == "arc" for c in bench.child(g, "pts") or []):
                            seen.add("arc in outline")
            if any("constraint creepage" in r for r in case.dru):
                self.assertEqual(graphics, [], seed)
                continue
            boards += bool(graphics)
            for word, there in (("net tie", any("net_tie_pad_groups" in item for item in case.items)),
                                ("rule", any(r.startswith("(rule g") for r in case.dru)),
                                ("disallow", any("disallow graphic" in r for r in case.dru)),
                                ("group", any('(group "drawn"' in item for item in case.items))):
                if there:
                    seen.add(word)
            with mock.patch.object(pf.Gen, "graphics", lambda self: None):
                plain = pf.generate(seed)
            self.assertEqual(case.items[:len(plain.items)], plain.items)
            self.assertEqual(case.dru[:len(plain.dru)], plain.dru)
        self.assertGreater(boards, 30)
        kinds = {p + k for p in ("gr_", "fp_") for k in ("line", "arc", "circle", "rect", "poly", "curve")}
        self.assertEqual((kinds | {"fill yes", "fill no", "fill hatch", "radius", "layers", "net", "arc in outline", "net tie",
                                   "rule", "disallow", "group"}) - seen, set())

    def test_graphics_use_boundary_gaps(self):
        # Curves and rotated polygons use the same 1 nm offsets as arc tracks and pads.
        seen = set()
        for seed in range(80):
            g = pf.Gen(seed)
            g.project()
            for motif in (g.g_beside, g.g_net_tie, g.g_edge):
                with mock.patch.object(g, "boundary_gap", return_value=199500) as gap:
                    motif()
                    if gap.called:
                        seen.add((motif.__name__, gap.call_args.args))
        self.assertEqual(seen, {("g_beside", ("clearance",)), ("g_beside", ("hole_clearance",)),
                                ("g_net_tie", ()), ("g_edge", ("edge_clearance",))})

    @before_footprint_checks
    @mock.patch.object(pf.Gen, "graphics", lambda self: None)
    @mock.patch.object(pf.Gen, "texts", lambda self: None)
    @mock.patch.object(pf.Gen, "property_rules", lambda self: None)
    @before_drawing_checks
    def test_courtyards(self):
        # About half of the boards have groups of footprints with courtyards, all below the board,
        # with every kind of shape; rules and severities are with and without.
        boards, with_rules, off, words, shapes = 0, 0, 0, set(), set()
        real = pf.Gen.courtyard

        def spy(gen, r, shape, *rest):
            shapes.add(shape)
            return real(gen, r, shape, *rest)
        with mock.patch.object(pf.Gen, "courtyard", spy):
            for seed in range(120):
                case = pf.generate(seed)
                groups = [i for i in case.items if re.search(r'Reference" "C[A-Z]\d+"', i)]
                rules = [r for r in case.dru if "courtyard_clearance" in r]
                with mock.patch.object(pf.Gen, "courtyards", lambda self: None):
                    plain = pf.generate(seed)
                self.assertTrue(plain.severities.items() <= case.severities.items())
                if not groups:
                    self.assertEqual((rules, case.severities), ([], plain.severities))
                    self.assertEqual(case.project(), plain.project())
                    continue
                boards += 1
                with_rules += bool(rules)
                self.assertEqual(case.dru[:len(rules)], rules)
                self.assertEqual(case.items[-len(groups):], groups)       # after everything else
                for g in groups:
                    y = float(bench.child(bench.parse_sexpr(g), "at")[2])
                    self.assertGreater(y, pf.Gen.H / 1e6 + 5)
                text = "\n".join(groups + rules)
                for w in ("fp_rect", "fp_line", "fp_circle", "fp_poly", "fp_arc", "(arc ", '"F.CrtYd"', '"B.CrtYd"', "allow_missing_courtyard",
                          "pad_prop_heatsink", " np_thru_hole ", "(drill oval", "(severity ignore)", "(min -0.1mm)", "(min 0.400001mm)"):
                    if w in text:
                        words.add(w)
                off += any(v == "ignore" for k, v in case.severities.items() if k not in plain.severities)
        self.assertGreater(boards, 40)
        self.assertLess(boards, 80)
        self.assertGreater(with_rules, 20)
        self.assertGreater(off, 5)
        self.assertEqual(shapes, set(pf.Gen.COURTYARDS))
        self.assertEqual(len(words), 15, words)

    @mock.patch.object(pf.Gen, "courtyards", lambda self: None)
    @before_footprint_checks
    @before_drawing_checks
    @mock.patch.multiple(pf.Gen, mask=lambda self: None, saved_glyph=lambda self, r: None)
    def test_bores(self):
        # About a third of the boards have backdrilled or post-machined vias and pads. The other
        # items of those boards come first and are not changed by them.
        words = ("(backdrill ", "(tertiary_drill ", "(front_post_machining counterbore", "(back_post_machining counterbore",
                 "(front_post_machining countersink", "(back_post_machining countersink", "(depth ", "(angle ")
        unplated = 0
        bored, seen, in_via, in_pad = 0, set(), 0, 0
        for seed in range(150):
            case = pf.generate(seed)
            has = [any(w in item for w in words[:6]) for item in case.items]
            seen.update(w for w in words for item in case.items if w in item)
            in_via += any(h and item.startswith("\t(via") for h, item in zip(has, case.items))
            in_pad += any(h and item.startswith("\t(footprint") for h, item in zip(has, case.items))
            if True not in has:
                continue
            bored += 1
            unplated += any(h and " np_thru_hole " in item for h, item in zip(has, case.items))
            with mock.patch.object(pf.Gen, "m_bored", lambda self: None):
                plain = pf.generate(seed)
            self.assertEqual(case.items[:has.index(True)], plain.items)
            self.assertEqual(case.dru, plain.dru)
        self.assertGreater(bored, 30)
        self.assertLess(bored, 75)
        self.assertGreater(in_via, 10)
        self.assertGreater(in_pad, 10)
        self.assertGreater(unplated, 3)
        self.assertEqual(seen, set(words))

    def test_narrow_bores_after_the_last_free_cell(self):
        case = pf.generate(2027034603)
        self.assertTrue(any("(start 72 25)" in item for item in case.items))
        self.assertTrue(any("(via buried (at 10 10)" in item and "(tertiary_drill (size 0.5)" in item
                            for item in case.items))
        self.assertTrue(any("(start 10 10) (end 10 12.152781)" in item for item in case.items))
        # Two narrow bores on a full board must use separate positions.
        case = pf.generate(2027033230)
        for x in (10, 20):
            self.assertTrue(any('footprint "fuzz:B' in item and f"(at {x} 10 0)" in item for item in case.items))
            self.assertTrue(any(f"(start {x} 10)" in item for item in case.items))

    @mock.patch.object(pf.Gen, "thermal_zone", lambda self: None)
    @mock.patch.object(pf.Gen, "from_to", lambda self: None)
    @mock.patch.object(pf.Gen, "skew_rule", lambda self: None)
    @mock.patch.object(pf.Gen, "length_rule", lambda self: None)
    @mock.patch.object(pf.Gen, "via_count", lambda self: None)
    @mock.patch.object(pf.Gen, "tuning", lambda self: None)
    @mock.patch.object(pf.Gen, "diff_pair", lambda self: None)
    @mock.patch.object(pf.Gen, "split_net", lambda self: None)
    @mock.patch.object(pf.Gen, "joined_copper", lambda self: None)
    @mock.patch.object(pf.Gen, "courtyards", lambda self: None)
    @mock.patch.object(pf.Gen, "m_bored", lambda self: None)
    @mock.patch.object(pf.Gen, "m_via_centre", lambda self: None)
    @mock.patch.object(pf.Gen, "fields", lambda self: None)
    @mock.patch.object(pf.Gen, "shape_rules", lambda self: None)
    @mock.patch.object(pf.Gen, "membership", lambda self: None)
    @mock.patch.object(pf.Gen, "graphics", lambda self: None)
    @mock.patch.object(pf.Gen, "texts", lambda self: None)
    @mock.patch.object(pf.Gen, "property_rules", lambda self: None)
    @mock.patch.object(pf.Gen, "connection_width", lambda self: None)
    @mock.patch.object(pf.Gen, "zone_pairs", lambda self: None)
    @mock.patch.object(pf.Gen, "m_sliver", lambda self: None)
    @mock.patch.object(pf.Gen, "microvia_classes", lambda self: None)
    @mock.patch.object(pf.Gen, "with_schematic", lambda self: None)
    @mock.patch.object(pf.Gen, "assertion_rules", lambda self: None)
    @mock.patch.object(pf.Gen, "disabled_layers", lambda self: None)
    @mock.patch.object(pf.Gen, "pad_checks", lambda self: None)
    @mock.patch.object(pf.Gen, "grooves", lambda self: None)
    @before_drawing_checks
    @mock.patch.object(pf.Gen, "mask", lambda self: None)
    @mock.patch.object(pf.Gen, "creepage_graphics", lambda self: None)
    def test_pair_rules(self):
        # About a third of the boards have rules with the 'A' and 'B' forms and the old function
        # names, and the pours and courtyards they are about, after everything else.
        with mock.patch.object(pf.Gen, "pair_rules", lambda self: None):
            before = [pf.generate(s) for s in range(200)]
        used, words = 0, set()
        fns = [f + "('%s')" % a for f in pf.Gen.AREA_FNS for a in "AB"] + [f + "('A')" for f in pf.Gen.COURTYARD_FNS]
        for old in before:
            case = pf.generate(old.seed)
            rules, items = case.dru[len(old.dru):], case.items[len(old.items):]
            self.assertEqual(case.dru[:len(old.dru)], old.dru)
            self.assertEqual(case.items[:len(old.items)], old.items)
            self.assertEqual(bool(rules), bool(items))
            if not rules:                     # the other boards are what they were
                self.assertEqual(case.pcb(), old.pcb())
                continue
            used += 1
            self.assertEqual([r[:9] for r in rules], ["(rule p1 ", "(rule p2 "])
            words |= {w for w in fns + ["B.", "disallow footprint"] if w in " ".join(rules)}
            words |= {w for w in ("(filled_polygon ", "F.CrtYd", "B.CrtYd") if w in " ".join(items)}
            for r in rules:                   # KiCad's answer would depend on its order
                if "Keepout('" in r or "insideArea" in r:
                    self.assertRegex(r, r"[AB]\.Type != 'Zone' && ")
        self.assertTrue(45 <= used <= 95, used)
        self.assertEqual(words, set(fns) | {"B.", "disallow footprint", "(filled_polygon ", "F.CrtYd", "B.CrtYd"})

    def test_project_with_pair_rules_fields_classes_and_exclusions(self):
        case = pf.generate(1)
        self.assertTrue(any(rule.startswith("(rule p1 ") for rule in case.dru))
        self.assertTrue(any(rule.startswith("(rule f") for rule in case.dru))
        project = case.project()
        self.assertTrue(case.class_assignments)
        self.assertEqual(project["component_class_settings"]["assignments"], case.class_assignments)
        self.assertTrue(case.exclusions())
        self.assertEqual(project["board"]["design_settings"]["drc_exclusions"], case.exclusions())

    def test_groove_with_pair_rules_fields_classes_and_exclusions(self):
        for seed in (103, 181):
            case = pf.generate(seed)
            self.assertIn("min_groove_width", case.rules)
            self.assertEqual(sum(rule.startswith("(rule groove ") for rule in case.dru), 1)
            self.assertTrue(any(rule.startswith("(rule p1 ") for rule in case.dru))
            self.assertTrue(any(rule.startswith("(rule f") for rule in case.dru))
            self.assertTrue(case.class_assignments)
            self.assertTrue(case.exclusions())

    @mock.patch.object(pf.Gen, "thermal_zone", lambda self: None)
    @mock.patch.object(pf.Gen, "from_to", lambda self: None)
    @mock.patch.object(pf.Gen, "skew_rule", lambda self: None)
    @mock.patch.object(pf.Gen, "length_rule", lambda self: None)
    @mock.patch.object(pf.Gen, "via_count", lambda self: None)
    @mock.patch.object(pf.Gen, "tuning", lambda self: None)
    @mock.patch.object(pf.Gen, "diff_pair", lambda self: None)
    @mock.patch.object(pf.Gen, "split_net", lambda self: None)
    @mock.patch.object(pf.Gen, "joined_copper", lambda self: None)
    @mock.patch.object(pf.Gen, "courtyards", lambda self: None)
    @mock.patch.object(pf.Gen, "m_bored", lambda self: None)
    @mock.patch.object(pf.Gen, "m_via_centre", lambda self: None)
    @mock.patch.object(pf.Gen, "graphics", lambda self: None)
    @mock.patch.object(pf.Gen, "connection_width", lambda self: None)
    @mock.patch.object(pf.Gen, "zone_pairs", lambda self: None)
    @mock.patch.object(pf.Gen, "m_sliver", lambda self: None)
    @mock.patch.object(pf.Gen, "texts", lambda self: None)
    @mock.patch.object(pf.Gen, "property_rules", lambda self: None)
    @mock.patch.object(pf.Gen, "microvia_classes", lambda self: None)
    @mock.patch.object(pf.Gen, "with_schematic", lambda self: None)
    @mock.patch.object(pf.Gen, "assertion_rules", lambda self: None)
    @mock.patch.object(pf.Gen, "disabled_layers", lambda self: None)
    @mock.patch.object(pf.Gen, "pad_checks", lambda self: None)
    @mock.patch.object(pf.Gen, "grooves", lambda self: None)
    @before_drawing_checks
    @mock.patch.object(pf.Gen, "mask", lambda self: None)
    @mock.patch.object(pf.Gen, "creepage_graphics", lambda self: None)
    def test_fields(self):
        with mock.patch.object(pf.Gen, "fields", lambda self: None):
            before = [pf.generate(s) for s in range(100)]
        used, names, asked, hidden, kinds = 0, set(), set(), 0, set()
        for old in before:
            case = pf.generate(old.seed)
            rules = case.dru[len(old.dru):]
            self.assertEqual(case.dru[:len(old.dru)], old.dru)
            if not rules:                     # the other boards are what they were
                self.assertEqual(case.pcb(), old.pcb())
                continue
            used += 1
            # nothing of the board goes away, and nothing moves
            self.assertEqual(len(case.items), len(old.items))
            added = "".join(case.items)
            for a, b in zip(case.items, old.items):
                self.assertEqual(re.sub(r'\t\t\((?:property "(?!Reference")|fp_text user ).*\n', "", a), b)
            names |= set(re.findall(r'\(property "([^"]*)"', added)) - {"Reference"}
            hidden += len(re.findall(r'\(fp_text user .*hide', added))
            for r in rules:
                self.assertRegex(r, r"^\(rule f\d+ \(condition \"A\.getField\('")
                asked |= set(re.findall(r"getField\('(\w+)'\)", r))
                kinds.add(re.search(r"\(constraint (\w+)", r).group(1))
        self.assertTrue(20 <= used <= 50, used)
        self.assertEqual(names, set(pf.Gen.FIELDS))
        self.assertEqual(asked, set(pf.Gen.FIELD_NAMES))
        self.assertEqual(kinds, {"disallow", "clearance", "edge_clearance", "track_width"})
        self.assertGreater(hidden, 0)

    def test_component_classes(self):
        # About a third of the boards have component classes: in the footprints, from the project,
        # and in one to three rules. The other boards have none.
        with_rules, in_board, in_project, words = 0, 0, 0, set()
        for seed in range(150):
            case = pf.generate(seed)
            rules = [r for r in case.dru if r.startswith("(rule k")]
            static, assigned = "(component_classes (class " in case.pcb(), "component_class_settings" in case.project()
            if not rules:
                self.assertFalse(static or assigned)
                continue
            with_rules += 1
            in_board += static
            in_project += assigned
            self.assertLessEqual(len(rules), 3)
            for r in rules:
                self.assertRegex(r, r'^\(rule k\d+ \(condition "[^"]+"\) \(constraint (hole_)?clearance \(min [0-9.]+mm\)\)\)$')
                words |= {w for w in ("hasComponentClass(", "A.ComponentClass ==", "A.ComponentClass !=", "== B.ComponentClass", "${Class:") if w in r}
            for a in case.class_assignments:
                self.assertEqual(sorted(a), ["component_class", "conditions", "conditions_operator"])
                words |= set(a["conditions"] or ["always"])
        self.assertGreater(with_rules, 30)
        self.assertLess(with_rules, 75)
        self.assertGreater(in_board, 20)
        self.assertGreater(in_project, 20)
        self.assertEqual(words, {"hasComponentClass(", "A.ComponentClass ==", "A.ComponentClass !=", "== B.ComponentClass", "${Class:", "always",
                                 "REFERENCE", "FOOTPRINT", "SIDE", "ROTATION", "SHEET_NAME", "CUSTOM"})

    def test_arcs_run_both_ways(self):
        cw = ccw = 0
        for seed in range(40):
            for c in bench.parse_sexpr(pf.generate(seed).pcb())[1:]:
                if isinstance(c, list) and c and c[0] == "arc":
                    s, m, e = (tuple(float(v) for v in bench.child(c, k)[1:]) for k in ("start", "mid", "end"))
                    cross = (m[0] - s[0]) * (e[1] - s[1]) - (m[1] - s[1]) * (e[0] - s[0])
                    if cross > 0:
                        cw += 1
                    elif cross < 0:
                        ccw += 1
        self.assertGreater(cw, 0)
        self.assertGreater(ccw, 0)

    def test_boundary_gaps_include_both_sides_of_each_tie(self):
        g = pf.Gen(28)
        for creepage in (False, True):
            g.creepage = creepage
            for kind in ("clearance", "edge_clearance", "hole_clearance", "hole_to_hole"):
                g.targets[kind] = [200000]
                limit = 200000 if g.creepage and kind == "clearance" else 199500
                expected = {-1, 0, 1, limit - 1, limit, limit + 1}
                self.assertLessEqual(expected, {g.boundary_gap(kind) for _ in range(300)})
                if kind == "hole_to_hole" or (kind == "clearance" and g.creepage):
                    for turned in (False, True):
                        gaps = {g.gap(kind, turned) for _ in range(300)}
                        self.assertLessEqual(expected, gaps)

    def test_polygon_pairs_use_boundary_gaps_at_each_angle(self):
        seen = set()
        for seed in range(200):
            g = pf.Gen(seed)
            g.project()
            with mock.patch.object(g, "boundary_gap", return_value=199500) as gap:
                g.m_pad_track()
                if gap.called:
                    text = g.c.items[-2]
                    angle = float(bench.child(bench.parse_sexpr(text), "at")[3])
                    seen.add(angle if angle % 45 == 0 else "other")
                    for kind in ("roundrect", "rect_delta", "chamfer", "custom"):
                        if kind in text:
                            seen.add(kind)
                gap.reset_mock()
                g.m_pad_pad()
                if gap.called:
                    seen.add("pair")
        self.assertLessEqual({0, 90, 180, 270, 45, "other", "roundrect", "rect_delta", "chamfer", "custom", "pair"}, seen)

    # The seeds of issue #22 with an extra hole_to_hole finding (nightly runs, 2026-11-22 to
    # 2026-12-22).
    HOLE_SEEDS = [103898415, 103905608, 103915302, 103915440, 103940785, 103974012, 103978434, 103978455,
                  103983876, 104002009, 104022306, 104035599, 104048837]

    @staticmethod
    def turned_hole_gaps(seed):
        """For each pair of drilled holes off the axes: the gap between them less each hole to hole
        limit of the board (a rule's value less the epsilon), in nm."""
        nm = lambda text: int(round(float(text) * 1e6))
        case = pf.generate(seed)
        limits = {int(round(case.rules["min_hole_to_hole"] * 1e6))}
        for r in case.dru:
            limits.update(nm(v) for v in re.findall(r"\(constraint hole_to_hole \(min ([0-9.]+)mm\)\)", r))
        holes = []
        for c in bench.parse_sexpr(case.pcb())[1:]:
            if isinstance(c, list) and c and c[0] == "via":
                at, drill = bench.child(c, "at"), bench.child(c, "drill")
                holes.append((nm(at[1]), nm(at[2]), nm(drill[1])))
            elif isinstance(c, list) and c and c[0] == "footprint":
                at = bench.child(c, "at")           # the generator puts drilled pads at the footprint's origin
                for pad in (p for p in c if isinstance(p, list) and p and p[0] == "pad" and "smd" not in p):
                    drill = bench.child(pad, "drill")
                    if drill and drill[1] != "oval":  # a faulty pad can have no hole
                        holes.append((nm(at[1]), nm(at[2]), nm(drill[1])))
        out = []
        for i, (x1, y1, d1) in enumerate(holes):
            for x2, y2, d2 in holes[i + 1:]:
                if x1 != x2 and y1 != y2:
                    gap = math.hypot(x2 - x1, y2 - y1) - (d1 + d2) / 2
                    out += [gap - (t - pf.EPS_NM) for t in limits if t > pf.EPS_NM]
        return out

    def test_hole_seeds_reproduce_the_original_ties(self):
        # Each of the 13 boards has a turned pair less than half a nm inside
        # the limit. KiCad rounds the centre distance up to the limit.
        for seed in self.HOLE_SEEDS:
            ties = [off for off in self.turned_hole_gaps(seed) if abs(off) <= 3]
            self.assertEqual(len(ties), 1, seed)
            self.assertTrue(-0.5 <= ties[0] < 0, (seed, ties))

    def test_seed_1571_keeps_the_rounded_pad_and_track(self):
        # KiCad measures 1 nm between these two items. A repeated corner gives a short.
        self.assertIn(1571, pf.load_seeds(os.path.join(ROOT, "tools", "parity_seeds.json")))
        items = bench.parse_sexpr(pf.generate(1571).pcb())[1:]
        footprints = [c for c in items if c[0] == "footprint" and ["at", "45", "25", "41.4"] in c]
        tracks = [c for c in items if c[0] == "segment" and ["start", "45.053279", "25.619598"] in c]
        self.assertEqual((len(footprints), len(tracks)), (1, 1))
        pad = bench.child(footprints[0], "pad")
        self.assertEqual(pad[2:4], ["thru_hole", "roundrect"])
        self.assertIn(["at", "0", "0", "41.4"], pad)
        self.assertIn(["size", "1.5", "0.8"], pad)
        self.assertIn(["roundrect_rratio", "0.5"], pad)
        self.assertIn(["end", "45.608034", "25.130515"], tracks[0])
        self.assertIn(["width", "0.2"], tracks[0])
        self.assertIn(["layer", "B.Cu"], tracks[0])
        self.assertNotEqual(bench.child(pad, "net")[1], bench.child(tracks[0], "net")[1])

    def test_outline_faults(self):
        # Over some seeds: outlines whose joints have gaps on both sides of KiCad's 10 um, curves,
        # footprints' own outlines, every kind of text on Edge.Cuts, boards without an outline;
        # and none on a board with creepage rules, which are measured around the outline.
        want = {"gr_curve", "fp_line", "fp_arc", "fp_rect", "fp_circle", "fp_poly", "gr_text", "gr_text_box", "fp_text",
                "fp_text_box", "property", "dimension", "table", "barcode"}
        kinds, none, creepage = set(), 0, 0
        for seed in range(1000):
            if kinds >= want and none and creepage:
                break
            b = pf.generate(seed)
            root = bench.parse_sexpr(b.pcb())
            items = [c for c in root[1:] if isinstance(c, list) and c]
            parts = [p for f in items if f[0] == "footprint" for p in f[1:] if isinstance(p, list) and p]

            def on_edge(c):
                return "Edge.Cuts" in (bench.child(c, "layer") or [])
            found = [c for c in items + parts if on_edge(c)]
            extra = [c for c in found if c[0] not in ("gr_line", "gr_arc", "gr_rect", "gr_circle", "gr_poly")]
            if "constraint creepage" in (b.dru_text() or ""):
                creepage += 1
                self.assertFalse([c for c in extra if not c[0].startswith("fp_")])
            kinds |= {c[0] for c in extra}
            none += not [c for c in found if c[0].startswith("gr_") and "text" not in c[0]]
        self.assertEqual(want - kinds, set())
        self.assertGreater(none, 0)
        self.assertGreater(creepage, 0)

    def test_axis(self):
        self.assertTrue(pf.Gen.axis(0.0))
        self.assertTrue(pf.Gen.axis(-math.pi / 2))
        self.assertFalse(pf.Gen.axis(0.3))
        for a in (-3.1, -1.8, -0.5, 0.3, 1.4, 2.7):
            snapped = pf.Gen.nearest_axis(a)
            self.assertTrue(pf.Gen.axis(snapped), (a, snapped))

    def test_collinear_tracks_stay_on_axes_or_diagonals(self):
        # Off-axis collinear touching or overlapping tracks have |dot| within 1 ULP of 1, where
        # KiCad's ARM FMA contraction differs from x86-64. Seeds 312, 1506, 533, 1107, 1382, 1487,
        # 2623, 3521, 3895, 3914, 4632 and 4980 all hit this before m_cross, m_end_to_end and
        # m_parallel snapped collinear overlapping pairs to the nearest axis.
        fma_seeds = [255, 312, 533, 1107, 1382, 1487, 1506, 2623, 3521, 3895, 3914, 4632, 4980]
        off_axis_crossings = 0
        axis_coincident = 0
        for seed in fma_seeds + list(range(300)):
            case = pf.generate(seed)
            segs = []
            for item in case.items:
                m = re.match(r'\s*\(segment \(start ([^ ]+) ([^)]+)\) \(end ([^ ]+) ([^)]+)\).*\(layer "([^"]+)"\)', item)
                if m:
                    x0, y0, x1, y1 = [round(float(v) * 1e6) for v in m.groups()[:4]]
                    segs.append((x0, y0, x1, y1, m.group(5)))
            for i, a in enumerate(segs):
                for b in segs[i + 1:]:
                    if a[4] != b[4]:
                        continue
                    if (max(min(a[0], a[2]), min(b[0], b[2])) > min(max(a[0], a[2]), max(b[0], b[2]))
                            or max(min(a[1], a[3]), min(b[1], b[3])) > min(max(a[1], a[3]), max(b[1], b[3]))):
                        continue
                    dax, day = a[2] - a[0], a[3] - a[1]
                    dbx, dby = b[2] - b[0], b[3] - b[1]
                    if (dax == 0 and day == 0) or (dbx == 0 and dby == 0):
                        continue
                    if dax * dby - day * dbx != 0:
                        if dax != 0 and day != 0:
                            off_axis_crossings += 1
                        continue
                    if (b[0] - a[0]) * day - (b[1] - a[1]) * dax != 0:
                        continue
                    # Collinear and overlapping: must be on an axis or 45-degree diagonal.
                    self.assertTrue(dax == 0 or day == 0 or abs(dax) == abs(day), (seed, a, b))
                    if dax == 0 or day == 0:
                        axis_coincident += 1
        self.assertGreater(off_axis_crossings, 20)
        self.assertGreater(axis_coincident, 20)

    def test_m_parallel_zero_offset_snaps_to_axis(self):
        # Force m_parallel to pick off == 0 at a non-axis angle and verify it snaps to an axis.
        g = pf.Gen(1)
        g.angle = lambda: 0.4
        g.width = lambda: 100000
        g.gap = lambda *a, **kw: -100000
        g.m_parallel()
        self.assertEqual(len(g.c.items), 2)
        for item in g.c.items:
            m = re.match(r'\s*\(segment \(start ([^ ]+) ([^)]+)\) \(end ([^ ]+) ([^)]+)\)', item)
            self.assertIsNotNone(m)
            x0, y0, x1, y1 = [round(float(v) * 1e6) for v in m.groups()]
            self.assertTrue(x0 == x1 or y0 == y1, item)

    def test_padless_net2_avoids_ambiguous_touching_nets(self):
        g = pf.Gen(1)
        self.assertEqual(g.padless_net2("N1", "N2", True), "")
        self.assertEqual(g.padless_net2("N1", "N2", False), "N2")
        self.assertEqual(g.padless_net2("N1", "N1", True), "N1")
        self.assertEqual(g.padless_net2("", "N2", True), "N2")
        self.assertEqual(g.padless_net2("N1", "", True), "")
        g.nets2 = lambda: ("N1", "N2")
        g.m_cross()
        nets = [int(m.group(1)) for it in g.c.items for m in [re.search(r'\(net (\d+)\)', it)] if m]
        self.assertEqual(len(nets), 2)
        self.assertIn(0, nets)

    def test_first_mixed_joint_keeps_both_nets(self):
        for seed, pair, expected in (
            (103941488, ("3c63817c", "479c330e"), ["N2", "HV2"]),
            (104085100, ("0e71dad7", "074dbdf2"), ["HV2", "N3"]),
            (104085100, ("8644bc6a", "1dd076e5"), ["N4", ""]),
        ):
            case = pf.generate(seed)
            items = [next(i for i in case.items if uid in i) for uid in pair]
            nets = [case.nets[int(bench.child(bench.parse_sexpr(i), "net")[1])] for i in items]
            self.assertEqual(nets, expected, (seed, pair))

    def test_mixed_joint_cap_preserves_random_draws(self):
        # Seed 103978455 draws more joints after the second mixed pair.
        capped, original = pf.Gen(103978455), pf.Gen(103978455)
        original.padless_net2 = lambda n1, n2, touching: n2
        for gen in (capped, original):
            # Keep the net codes stable even if a net loses its only track.
            for name in gen.netnames:
                gen.c.net(name)
            gen.shape_rules()
        self.assertEqual(capped.shape.getstate(), original.shape.getstate())
        self.assertEqual(capped.r.getstate(), original.r.getstate())
        self.assertEqual(len(capped.c.items), len(original.c.items))
        changes = [(a, b) for a, b in zip(capped.c.items, original.c.items) if a != b]
        self.assertEqual(len(changes), 1)
        after, before = changes[0]
        self.assertEqual(after, before.replace("(net %d)" % original.c.net("D_N"), "(net 0)"))

    def test_outline_faults_round_rect_is_unfilled(self):
        g = pf.Gen(43)
        of = pf.OutlineFaults(g)
        found_round = False
        for _ in range(40):
            s = of.closed("gr", (40000000, 30000000), 1000000)
            if "(radius " in s:
                found_round = True
                self.assertIn("(fill no)", s)
                self.assertNotIn("(fill yes)", s)
        self.assertTrue(found_round)

    def test_write_without_rules_removes_the_file(self):
        case = next(pf.generate(s) for s in range(50) if pf.generate(s).dru)
        path = case.write(self.tmp)
        dru = path[:-len(".kicad_pcb")] + ".kicad_dru"
        self.assertTrue(os.path.exists(dru))
        case.write(self.tmp, rules=[])
        self.assertFalse(os.path.exists(dru))
        case.write(self.tmp, rules=[])                    # nothing to remove: fine
        self.assertEqual(case.dru_text([]), "")

    def test_write_with_and_without_a_schematic(self):
        c = pf.Case(1, 0)
        c.symbols = [{"reference": "R1", "pins": [("1", "A"), ("2", None)]}]
        c.severities = {"net_conflict": "error"}
        board = c.write(self.tmp)
        self.assertEqual(bench.schematic_of(board), os.path.join(self.tmp, "fuzz1.kicad_sch"))
        with open(bench.schematic_of(board), encoding="utf-8") as f:
            text = f.read()
        self.assertEqual(text, c.schematic_text(c.symbols))   # the same on every write
        self.assertIn('(global_label "A"', text)
        self.assertEqual(c.project()["board"]["design_settings"]["rule_severities"],
                         {"track_not_centered_on_via": "error", "net_conflict": "error"})
        c.write(self.tmp, symbols=[])
        self.assertIsNotNone(bench.schematic_of(board))       # an empty schematic is one
        c.write(self.tmp, symbols=None)
        self.assertIsNone(bench.schematic_of(board))

    def test_project_has_classes_and_patterns(self):
        pro = pf.generate(2).project()
        names = [c["name"] for c in pro["net_settings"]["classes"]]
        self.assertEqual(names[:3], ["Default", "HV", "LV"])
        self.assertEqual(pro["net_settings"]["netclass_patterns"][0]["pattern"], "HV*")
        case = pf.Case(1, 0)
        self.assertNotIn("netclass_patterns", case.project()["net_settings"])

    def test_exclusions(self):
        """The project has exclusions in each form, for each type, at KiCad's marker and 1 nm away."""
        kinds, forms, moved = set(), set(), 0
        for seed in range(20):
            case = pf.generate(seed)
            pcb = case.pcb()
            entries = case.project()["board"]["design_settings"]["drc_exclusions"]
            self.assertEqual(entries, case.exclusions())
            self.assertEqual(case.pcb(), pcb)
            centres = set()
            for item in case.items:
                m = pf.VIA_ITEM.match(item)
                if m:
                    centres.add((round(float(m[2]) * 1e6), round(float(m[3]) * 1e6)))
            for entry in entries:
                forms.add("text" if isinstance(entry, str) else "comment" if entry[1] else "no comment")
                kind, x, y, main, aux = (entry if isinstance(entry, str) else entry[0]).split("|")
                kinds.add(kind)
                self.assertIn(main, pcb)
                self.assertEqual(aux in pcb, kind == "hole_to_hole")
                if not kind.startswith("track"):
                    here = (int(x), int(y)) in centres
                    self.assertTrue(here or (int(x) - 1, int(y)) in centres)
                    moved += not here
        self.assertEqual(forms, {"text", "comment", "no comment"})
        self.assertLessEqual({"track_width", "track_segment_length", "annular_width", "drill_out_of_range",
                              "hole_to_hole"}, kinds)
        self.assertGreater(moved, 0)


class CorpusTests(Tmp):
    """The boards that the reader's fuzz target starts from."""

    FOLDER = os.path.join(ROOT, "fuzz", "corpus")

    def test_a_board_for_each_kind(self):
        for kind, pattern in pf.CORPUS_KINDS.items():
            with self.subTest(kind=kind):
                text = pf.corpus_board(kind)
                self.assertRegex(text, re.compile(pattern, re.M))
                self.assertIn('(layer "Edge.Cuts")', text)
                self.assertEqual(text, pf.corpus_board(kind))
                # the outline, the item and at most one more
                items = [c[0] for c in bench.parse_sexpr(text)[1:] if isinstance(c, list)
                         and c[0] in ("segment", "arc", "via", "footprint", "zone", "gr_circle")]
                self.assertLessEqual(len(items), 2)

    def test_the_corpus_has_each_kind(self):
        # The files are not compared with the generator's boards of today: they are only seeds, and
        # a change of the generator does not make them wrong.
        for kind, pattern in pf.CORPUS_KINDS.items():
            with self.subTest(kind=kind):
                with open(os.path.join(self.FOLDER, "generated-%s.kicad_pcb" % kind), "rb") as f:
                    data = f.read()
                self.assertLessEqual(len(data), pf.CORPUS_MAX)
                text = data.decode("utf-8")
                self.assertEqual(bench.parse_sexpr(text)[0], "kicad_pcb")
                if kind == "zone":          # as KiCad saved it, with its fill
                    self.assertIn("(filled_polygon", text)
                else:
                    self.assertRegex(text, re.compile(pattern, re.M))

    @unittest.skipUnless(os.environ.get("HD_BIN"), "HD_BIN not set")
    def test_hyperdrc_reads_the_corpus(self):
        for kind in pf.CORPUS_KINDS:
            with self.subTest(kind=kind):
                p = subprocess.run([os.environ["HD_BIN"], "--input", os.path.join(self.FOLDER, "generated-%s.kicad_pcb" % kind),
                                    "--report", os.path.join(self.tmp, "r.json")], capture_output=True, text=True)
                self.assertIn(p.returncode, (0, 2, 3), p.stderr)

    def test_the_size_agrees_with_the_fuzz_job(self):
        with open(os.path.join(ROOT, ".github", "workflows", "ci.yml"), encoding="utf-8") as f:
            sizes = re.findall(r"fuzz_board .*-max_len=(\d+)", f.read())
        self.assertTrue(sizes)
        self.assertEqual(set(sizes), {str(pf.CORPUS_MAX)})

    def test_ci_builds_and_runs_each_fuzzer(self):
        with open(os.path.join(ROOT, "fuzz", "CMakeLists.txt"), encoding="utf-8") as f:
            targets = set(re.findall(r"^add_executable\((fuzz_\w+)\s", f.read(), re.M))
        with open(os.path.join(ROOT, ".github", "workflows", "ci.yml"), encoding="utf-8") as f:
            job = re.split(r"\n  [\w-]+:", f.read().split("\n  fuzz:\n", 1)[1], maxsplit=1)[0]
        self.assertIn("fuzz_courtyard", targets)
        builds = re.findall(r"^ +(?:- run: )?cmake --build .*?--target (.*)", job, re.M)
        runs = re.findall(r"^ +(?:- run: )?build/fuzz/(fuzz_\w+) .*?-max_total_time=[1-9]", job, re.M)
        self.assertFalse(targets.difference(" ".join(builds).split()), "missing CI build targets")
        self.assertFalse(targets.difference(runs), "missing timed CI runs")
        self.assertEqual(len(runs), len(set(runs)), "duplicate timed CI fuzz runs")

    def test_kicad_fills_the_zone(self):
        out = os.path.join(self.tmp, "corpus")

        def runner(cmd, **kw):
            with open(cmd[-1], "a", encoding="utf-8", newline="\n") as f:
                f.write("saved by KiCad\n")
            return tools(cmd)

        tools = FakeTools()
        with mock.patch.object(bench, "find_kicad_cli", return_value="kicad-cli"), redirect_stdout(io.StringIO()) as said:
            self.assertEqual(pf.main(["corpus", "--out", out], runner=runner), 0)
        names = ["generated-%s.kicad_pcb" % k for k in pf.CORPUS_KINDS]
        self.assertEqual(sorted(os.listdir(out)), sorted(names))
        self.assertEqual([os.path.basename(line) for line in said.getvalue().split()], names)
        self.assertEqual(len(tools.calls), 1)      # KiCad is needed for the zone only
        self.assertIn("--refill-zones", tools.calls[0])
        self.assertIn("--save-board", tools.calls[0])
        for name in names:
            with open(os.path.join(out, name), encoding="utf-8") as f:
                self.assertEqual("saved by KiCad" in f.read(), name == "generated-zone.kicad_pcb")

    def test_a_board_that_is_too_large_is_refused(self):
        with mock.patch.object(pf, "CORPUS_MAX", 1000), self.assertRaisesRegex(ValueError, "track has more than 1000"):
            pf.write_corpus(self.tmp, "kicad-cli", FakeTools())
        self.assertEqual(os.listdir(self.tmp), [])

    def test_a_kind_that_is_not_drawn_is_an_error(self):
        with mock.patch.dict(pf.CORPUS_KINDS, {"track": "no such item"}), mock.patch.object(pf, "generate", lambda seed: case):
            case = pf.Gen(0).build()
            with self.assertRaisesRegex(ValueError, "does not draw track"):
                pf.corpus_board("track")

    def test_needs_kicad(self):
        with mock.patch.object(bench, "find_kicad_cli", return_value=None), redirect_stderr(io.StringIO()) as err:
            with self.assertRaises(SystemExit):
                pf.main(["corpus", "--out", self.tmp])
        self.assertIn("kicad-cli not found", err.getvalue())


class SchematicTests(unittest.TestCase):
    def test_text(self):
        ids = iter(range(1000))
        pins = [("1", 'N"1'), ("2", schematic.NO_CONNECT), ("[3,4]", None)]
        text = schematic.schematic("p", [
            {"reference": "U1", "value": "a\\b", "footprint": "L:F", "pins": pins, "filters": "F* G*", "dnp": True,
             "in_bom": False, "fields": {"MPN": "x\ny"}},
            {"reference": "U2", "pins": [("1", "B")] * 65, "on_board": False}], lambda: "id%d" % next(ids))
        root = bench.parse_sexpr(text)
        library = bench.child(root, "lib_symbols")
        self.assertEqual([s[1] for s in library[1:]], ["parity:S1", "parity:S2"])
        self.assertIn('(property "ki_fp_filters" "F* G*"', text)
        self.assertIn('(property "Value" "a\\\\b"', text)
        self.assertIn('(property "MPN" "x\\ny"', text)
        self.assertIn('(global_label "N\\"1"', text)
        self.assertEqual(text.count("(no_connect "), 1)
        self.assertEqual(text.count("(global_label "), 66)
        placed = [n for n in root if isinstance(n, list) and n[0] == "symbol"]
        flags = [[bench.child(s, k)[1] for k in ("in_bom", "on_board", "dnp")] for s in placed]
        self.assertEqual(flags, [["no", "yes", "yes"], ["yes", "no", "no"]])
        # the second doesn't fit under the first: a column of its own
        self.assertNotEqual(bench.child(placed[0], "at")[1], bench.child(placed[1], "at")[1])
        self.assertEqual(text.count('(uuid "id'), next(ids))    # each uuid is one item's
        self.assertTrue(text.endswith(")\n"))


class IgnoreTests(Tmp):
    def write(self, data):
        path = os.path.join(self.tmp, "ignore.json")
        with open(path, "w") as f:
            json.dump(data, f)
        return path

    def test_missing_file(self):
        self.assertEqual(pf.load_ignore(os.path.join(self.tmp, "none.json")), [])

    def test_forms(self):
        e = {"side": "extra", "type": "clearance", "reason": "KiCad x"}
        self.assertEqual(pf.load_ignore(self.write({"ignore": [e]})), [e])
        self.assertEqual(pf.load_ignore(self.write([e])), [e])

    def test_entry_needs_a_reason(self):
        for bad in ({"side": "extra", "type": "clearance"}, {"side": "both", "type": "x", "reason": "r"},
                    {"side": "missed", "reason": "r"}, {"kind": "kicad_varies"}, {"kind": "other", "reason": "r"}):
            with self.assertRaises(ValueError):
                pf.load_ignore(self.write([bad]))

    def test_repository_list_is_valid(self):
        entries = pf.load_ignore()
        self.assertEqual([e.get("kind") for e in entries], ["kicad_varies"])
        self.assertIn("std::set<CN_ITEM*>", entries[0]["reason"])

    def test_kind_entries_take_no_part_in_classify(self):
        cmp = {"by_type": {"clearance": {"missed": 1}}}
        self.assertEqual(pf.classify(cmp, [{"kind": "kicad_varies", "reason": "r"}]),
                         ([("missed", "clearance")], []))

    def test_signature_and_classify(self):
        cmp = {"by_type": {"clearance": {"missed": 1, "extra": 0}, "shorting_items": {"missed": 0, "extra": 2},
                           "hole_to_hole": {"both": 3}}}
        self.assertEqual(pf.signature(cmp), [("extra", "shorting_items"), ("missed", "clearance")])
        un, ign = pf.classify(cmp, [{"side": "extra", "type": "shorting_items", "reason": "r"}])
        self.assertEqual(un, [("missed", "clearance")])
        self.assertEqual(ign, [("extra", "shorting_items")])


class CheckBoardTests(Tmp):
    def setUp(self):
        super().setUp()
        self.case = pf.generate(1)
        self.board = self.case.write(self.tmp)
        self.segs = segment_uuids(self.case.pcb())

    def test_ok(self):
        r = pf.check_board(self.board, "hd", "kicad-cli", False, FakeTools())
        self.assertEqual(r["status"], "ok")
        self.assertEqual(r["signature"], [])

    def test_mismatch(self):
        r = pf.check_board(self.board, "hd", "kicad-cli", False, FakeTools(pair=self.segs[:2]))
        self.assertEqual(r["status"], "mismatch")
        self.assertEqual(r["signature"], [["missed", "clearance"]])

    def test_refill_options_reach_kicad(self):
        tools = FakeTools()
        pf.check_board(self.board, "hd", "kicad-cli", True, tools)
        self.assertIn("--refill-zones", tools.calls[0])
        self.assertIn("--save-board", tools.calls[0])
        # hyperdrc checks the saved board, then KiCad checks the saved board with exclusions.
        self.assertIn("--threads", tools.calls[1])        # hyperdrc runs on one thread
        self.assertIn("--creepage-kicad", tools.calls[1]) # creepage as KiCad measures it
        self.assertEqual(tools.calls[2][1:3], ["pcb", "drc"])
        self.assertNotIn("--refill-zones", tools.calls[2])
        self.assertNotIn("--save-board", tools.calls[2])
        self.assertEqual(tools.calls[2][-1], self.board)
        self.assertEqual(len(tools.calls), 3)

    def test_only_the_refill_uses_one_kicad_worker(self):
        case = pf.generate(104093288)
        self.assertTrue(case.zones)
        self.assertTrue(any("hasComponentClass('Gamma')" in rule for rule in case.dru))
        board = case.write(self.tmp)
        tools = FakeTools()
        homes = []

        def runner(cmd, **kw):
            if "--refill-zones" in cmd:
                home = kw["env"]["KICAD_CONFIG_HOME"]
                homes.append(home)
                with open(os.path.join(home, "10.0", "kicad_advanced"), encoding="utf-8") as f:
                    self.assertEqual(f.read(), "MaximumThreads=1\n")
            else:
                self.assertNotIn("env", kw)
            return tools(cmd, **kw)

        self.assertEqual(pf.check_board(board, "hd", "kicad-cli", case.zones, runner)["status"], "ok")
        self.assertEqual(len(homes), 1)
        self.assertFalse(os.path.exists(homes[0]))

    def test_a_groove_width_turns_on_kicads_option(self):
        seed = next(s for s in range(50) if "min_groove_width" in pf.generate(s).rules)
        board = pf.generate(seed).write(os.path.join(self.tmp, "g"))
        seen = []

        def runner(cmd, **kw):
            if cmd[0] == "kicad-cli" and cmd[1] == "pcb":
                home = kw["env"]["KICAD_CONFIG_HOME"]
                with open(os.path.join(home, "10.0", "kicad_advanced"), encoding="utf-8") as f:
                    seen.append((home, f.read(), kw["env"].get("GLIBC_TUNABLES")))
            return tools(cmd, **kw)
        tools = FakeTools()
        self.assertEqual(pf.check_board(board, "hd", "kicad-cli", True, runner)["status"], "ok")
        hd_call = next(c for c in tools.calls if c[0] == "hd")
        self.assertIn("--creepage-kicad-groove", hd_call)
        self.assertNotIn("--creepage-kicad", hd_call)
        # KiCad's reruns have the option too, with the allocator's setting.
        self.assertIsNotNone(pf.kicad_variant(board, {"violations": []}, "kicad-cli", runner))
        self.assertEqual(seen[0][1], "EnableCreepageSlot=1\nMaximumThreads=1\n")
        self.assertEqual([s[1] for s in seen[1:]], ["EnableCreepageSlot=1\n"] * 2)
        self.assertEqual(seen[2][2], "glibc.malloc.tcache_count=0:glibc.malloc.mxfast=0")
        self.assertFalse(any(os.path.exists(s[0]) for s in seen))       # removed after

    def test_kicads_report_from_before_the_save_is_not_used(self):
        # Seed 104042263: KiCad's finding on the board in memory is not one on the saved file.
        class InMemory(FakeTools):
            def __call__(self, cmd, capture_output=True, text=True, env=None):
                self.kicad_extra = [self.finding] if "--save-board" in cmd else []
                return super().__call__(cmd, capture_output, text)
        tools = InMemory()
        tools.finding = {"type": "shorting_items", "severity": "error",
                         "items": [{"uuid": self.segs[0]}, {"uuid": self.segs[1]}]}
        self.assertEqual(pf.check_board(self.board, "hd", "kicad-cli", True, tools)["status"], "ok")

    def test_schematic_reaches_both(self):
        c = pf.Case(3, 0)
        c.symbols = [{"reference": "R1", "pins": [("1", "A")]}]
        tools = FakeTools(missing="R1")
        r = pf.check_board(c.write(self.tmp), "hd", "kicad-cli", False, tools)
        export, ours, kicad = tools.calls
        netlist = export[export.index("--output") + 1]
        self.assertEqual(export[1:4], ["sch", "export", "netlist"])
        self.assertIn("--schematic-parity", kicad)
        self.assertEqual(ours[ours.index("--netlist") + 1], netlist)
        self.assertEqual((r["status"], r["signature"]), ("mismatch", [["missed", "missing_footprint"]]))
        # with zones KiCad fills and saves the board first, and both then read that file
        tools = FakeTools()
        pf.check_board(c.write(self.tmp), "hd", "kicad-cli", True, tools)
        self.assertEqual([("--save-board" in cmd, "--schematic-parity" in cmd) for cmd in tools.calls],
                         [(True, False), (False, False), (False, False), (False, True)])
        # without a schematic neither checks it
        tools = FakeTools()
        pf.check_board(c.write(self.tmp, symbols=None), "hd", "kicad-cli", False, tools)
        self.assertEqual(len(tools.calls), 2)
        self.assertNotIn("--netlist", tools.calls[0])
        self.assertNotIn("--schematic-parity", tools.calls[1])

    def test_outline_findings_are_compared_with_their_place(self):
        seg = self.segs[0]
        t = {"type": "text_on_edge_cuts", "severity": "error", "items": [{"uuid": seg}], "pos": [1, 2], "description": ""}
        project = os.path.splitext(self.board)[0] + ".kicad_pro"
        with open(project, "rb") as f:
            before = f.read()
        existing = json.loads(before)["board"]["design_settings"].get("drc_exclusions", [])
        for excluded, want in ((True, "ok"), (False, "mismatch")):
            tools, given = FakeTools(kicad_extra=[dict(t, excluded=excluded)], ours=[t], hd_rc=2), []

            def run(cmd, **kw):
                if cmd[1:3] == ["pcb", "drc"]:
                    with open(os.path.splitext(cmd[-1])[0] + ".kicad_pro", encoding="utf-8") as f:
                        given.append(json.load(f)["board"]["design_settings"]["drc_exclusions"])
                return tools(cmd, **kw)
            r = pf.check_board(self.board, "hd", "kicad-cli", False, run)
            self.assertEqual(r["status"], want)
            self.assertEqual(given, [existing + ["text_on_edge_cuts|1000000|2000000|%s|%s" % (seg, bench.NO_UUID)]])
            self.assertEqual(len(tools.calls), 2)
            variant = pf.kicad_variant(self.board, {"violations": [t]}, "kicad-cli", run)
            self.assertEqual(variant is not None, excluded)
            self.assertEqual(given[1:], [given[0]] * (1 if excluded else len(pf.VARIANTS)))
        with open(project, "rb") as f:
            self.assertEqual(f.read(), before)            # as it was written

    def test_round_cornered_outlines_come_both_ways(self):
        boards = [pf.generate(s).pcb() for s in range(40)]
        rects = [b for b in boards if re.search(r'gr_rect \(start 0 0\) \(end \S+ \S+\) \(radius [23]\)', b)]
        arcs = [b for b in boards if re.search(r'gr_arc \(start (?:0 [23]|[23] 0)\)', b)]
        self.assertGreater(len(rects), 3)
        self.assertGreater(len(arcs), 3)
        self.assertFalse(set(rects) & set(arcs))

    def test_creepage_is_compared(self):
        # KiCad reports a creepage finding hyperdrc lacks: a mismatch like any other.
        seg = self.segs[0]
        kicad = [{"type": "creepage", "severity": "error",
                  "description": "Creepage violation (rule 'c1' creepage 1.0000 mm; actual 2.000e-01 mm)",
                  "items": [{"uuid": seg, "description": "Track [N1] on F.Cu"}, {"uuid": seg, "description": "Track [N2] on F.Cu"}]}]
        r = pf.check_board(self.board, "hd", "kicad-cli", False, FakeTools(kicad_extra=kicad))
        self.assertEqual(r["status"], "mismatch")
        self.assertEqual(r["signature"], [["missed", "creepage"]])
        ours = [{"type": "creepage", "rule": "c1", "actual": 0.2, "severity": "error",
                 "items": [{"uuid": seg, "net": "N1"}, {"uuid": seg, "net": "N2"}]}]
        r = pf.check_board(self.board, "hd", "kicad-cli", False, FakeTools(kicad_extra=kicad, ours=ours))
        self.assertEqual(r["status"], "ok")

    def test_kicad_error(self):
        r = pf.check_board(self.board, "hd", "kicad-cli", False, FakeTools(kicad_writes=False))
        self.assertEqual(r["status"], "error")
        self.assertIn("kicad", r["error"])

    def test_hyperdrc_error_and_missing_report(self):
        r = pf.check_board(self.board, "hd", "kicad-cli", False, FakeTools(hd_rc=1))
        self.assertEqual(r["status"], "error")
        self.assertIn("exit 1: boom", r["error"])
        r = pf.check_board(self.board, "hd", "kicad-cli", False, FakeTools(hd_writes=False))
        self.assertEqual(r["status"], "error")

    def test_incomplete_with_findings(self):
        # hyperdrc exits 2 when it found something, even if it couldn't check everything: the
        # report's fields count too.
        for report in ({"stats": {"zones_not_checked": 1}}, {"stats": {"courtyards_not_checked": 1}},
                       {"custom_rules": {"complete": False}},
                       {"stats": {"items_not_checked": 1}}, {"stats": {"parity_unchecked": 1}},
                       {"stats": {"mask_faces_unchecked": 1}},
                       {"stats": {"track_joints_unchecked": 1}}, {"stats": {"track_lengths_unchecked": 1}},
                       {"stats": {"annular_widths_unchecked": 1}}, {"stats": {"net_lengths_unchecked": 1}},
                       {"stats": {"pads_not_checked": 1}}, {"stats": {"net_ties_not_checked": 1}},
                       {"stats": {"zone_pairs_unchecked": 1}},
                       {"stats": {"connection_width_unchecked": 1}},
                       {"stats": {"sliver_layers_unchecked": 1}},
                       {"stats": {"text_thickness_unchecked": 1}}, {"stats": {"text_variables_unchecked": 1}},
                       {"stats": {"disallow_unchecked": 1}}, {"stats": {"physical_unchecked": 1}},
                       {"stats": {"outline_unchecked": 1}},
                       {"complete": False, "notes": ["outline graphic 'gr_curve' skipped: missing points"]},
                       {"complete": False}, {"complete": None}, {"complete": "false"}):
            tools = FakeTools(hd_rc=2)
            orig = tools.__call__

            def call(cmd, capture_output=True, text=True, _orig=orig, _extra=report):
                p = _orig(cmd, capture_output, text)
                if "--report" in cmd:
                    path = cmd[cmd.index("--report") + 1]
                    with open(path) as f:
                        data = json.load(f)
                    data.update(_extra)
                    with open(path, "w") as f:
                        json.dump(data, f)
                return p
            r = pf.check_board(self.board, "hd", "kicad-cli", False, call)
            self.assertEqual(r["status"], "incomplete", report)
        r = pf.check_board(self.board, "hd", "kicad-cli", False,
                           FakeTools(hd_rc=2, ours=[]))
        self.assertEqual(r["status"], "ok")

    def test_incomplete(self):
        r = pf.check_board(self.board, "hd", "kicad-cli", False, FakeTools(hd_rc=3))
        self.assertEqual(r["status"], "incomplete")
        self.assertIn(["incomplete", "hyperdrc"], r["signature"])
        self.assertEqual(r["notes"], ["n"])


class ShrinkTests(unittest.TestCase):
    def test_ddmin_finds_the_pair(self):
        seq = list(range(40))
        out = pf.ddmin(seq, lambda c: 7 in c and 31 in c)
        self.assertEqual(out, [7, 31])

    def test_ddmin_single_and_empty(self):
        self.assertEqual(pf.ddmin([1, 2, 3], lambda c: True), [])
        self.assertEqual(pf.ddmin([], lambda c: True), [])
        self.assertEqual(pf.ddmin([4], lambda c: 4 in c), [4])

    def test_shrink_keeps_the_head_and_counts_checks(self):
        items = ["outline"] + ["i%d" % k for k in range(20)]
        rules = ["r1", "r2", "r3"]
        items2, rules2, n = pf.shrink(items, rules, lambda it, ru: "i3" in it and "r2" in ru, keep=1)
        self.assertEqual(items2, ["outline", "i3"])
        self.assertEqual(rules2, ["r2"])
        self.assertGreater(n, 0)


class RunSeedTests(Tmp):
    def planted(self, seed=1):
        return segment_uuids(pf.generate(seed).pcb())[:2]

    def test_ok(self):
        r = pf.run_seed(1, "hd", "kicad-cli", self.tmp, [], runner=FakeTools())
        self.assertEqual(r["status"], "ok")
        self.assertFalse(os.path.exists(os.path.join(self.tmp, "seed-1")))

    def test_planted_mismatch_shrinks_to_three_items_at_most(self):
        pair = self.planted()
        r = pf.run_seed(1, "hd", "kicad-cli", self.tmp, [], runner=FakeTools(pair=pair))
        case = pf.generate(1)
        self.assertEqual(r["status"], "mismatch")
        self.assertLessEqual(r["shrunk"]["items"] - case.fixed, 3)
        self.assertEqual(r["shrunk"]["rules"], 0)
        self.assertEqual(r["minimal"]["signature"], [["missed", "clearance"]])
        dest = os.path.join(self.tmp, "seed-1")
        for f in ("original/fuzz1.kicad_pcb", "minimal/fuzz1.kicad_pcb", "result.json"):
            self.assertTrue(os.path.exists(os.path.join(dest, f)), f)
        with open(os.path.join(dest, "minimal", "fuzz1.kicad_pcb")) as f:
            text = f.read()
        for u in pair:
            self.assertIn(u, text)
        self.assertEqual(text.count("(segment "), 2)

    def seed_with_schematic(self):
        return next(s for s in range(50) if len(pf.generate(s).symbols or []) > 2)

    def test_shrinks_the_schematic(self):
        seed = self.seed_with_schematic()
        case = pf.generate(seed)
        ref = case.symbols[1]["reference"]
        r = pf.run_seed(seed, "hd", "kicad-cli", self.tmp, [], True, FakeTools(missing=ref))
        self.assertEqual((r["shrunk"]["symbols"], r["shrunk"]["from_symbols"]), (1, len(case.symbols)))
        self.assertEqual(r["minimal"]["signature"], [["missed", "missing_footprint"]])
        with open(os.path.join(self.tmp, "seed-%d" % seed, "minimal", case.name + ".kicad_sch"), encoding="utf-8") as f:
            self.assertIn('(reference "%s")' % ref, f.read())

    def test_drops_a_schematic_that_does_not_matter(self):
        seed = self.seed_with_schematic()
        case = pf.generate(seed)
        extra = {"type": "clearance", "severity": "error", "items": [
            {"uuid": u} for u in sorted(bench.checked_uuids(case.pcb(case.items[:case.fixed])))[:1] * 2]}
        r = pf.run_seed(seed, "hd", "kicad-cli", self.tmp, [], True, FakeTools(kicad_extra=[extra]))
        self.assertEqual(r["shrunk"]["symbols"], 0)
        self.assertFalse(os.path.exists(os.path.join(self.tmp, "seed-%d" % seed, "minimal", case.name + ".kicad_sch")))

    def test_no_shrink(self):
        r = pf.run_seed(1, "hd", "kicad-cli", self.tmp, [], do_shrink=False, runner=FakeTools(pair=self.planted()))
        self.assertNotIn("shrunk", r)
        self.assertTrue(os.path.exists(os.path.join(self.tmp, "seed-1", "result.json")))

    def test_ignored(self):
        ignore = [{"side": "missed", "type": "clearance", "reason": "documented"}]
        r = pf.run_seed(1, "hd", "kicad-cli", self.tmp, ignore, runner=FakeTools(pair=self.planted()))
        self.assertEqual(r["status"], "ignored")
        self.assertEqual(r["ignored"], [["missed", "clearance"]])

    def test_shrinks_towards_the_unexplained_part(self):
        pair = self.planted()
        extra = [{"type": "hole_to_hole", "severity": "error", "items": [{"uuid": pair[0]}, {"uuid": pair[1]}]}]
        ignore = [{"side": "missed", "type": "hole_to_hole", "reason": "documented"}]
        r = pf.run_seed(1, "hd", "kicad-cli", self.tmp, ignore, runner=FakeTools(pair=pair, kicad_extra=extra))
        self.assertEqual(r["status"], "mismatch")
        self.assertIn(["missed", "clearance"], r["minimal"]["signature"])


class PathTools(FakeTools):
    """KiCad's answer depends on the length of the board's folder name: it does not report the
    planted pair from folders whose name has one of the `quiet` lengths."""

    def __init__(self, pair, quiet):
        super().__init__(pair=pair)
        self.quiet, self.boards = quiet, []

    def __call__(self, cmd, capture_output=True, text=True, env=None):
        saved = self.pair
        if cmd[1:3] == ["pcb", "drc"]:
            if len(os.path.basename(os.path.dirname(cmd[-1]))) in self.quiet:
                self.pair = None
            with open(cmd[-1], encoding="utf-8") as f:
                self.boards.append(f.read())
        try:
            return super().__call__(cmd, capture_output, text)
        finally:
            self.pair = saved


class KicadVariesTests(Tmp):
    VARIES = [{"kind": "kicad_varies", "reason": "documented"}]
    NOTHING = {"violations": []}        # hyperdrc's report on the original file

    def test_schematic_retry_preserves_the_original_inputs(self):
        case = pf.Case(3, 0)
        case.symbols = [{"reference": "R1", "pins": [("1", "A")]}]
        board = case.write(self.tmp)
        for sub in ("child", "project-backups"):
            os.mkdir(os.path.join(self.tmp, sub))
            with open(os.path.join(self.tmp, sub, "sheet.kicad_sch"), "w") as f:
                f.write("(kicad_sch)")
        with open(bench.schematic_of(board), "w") as f:
            root = case.schematic_text(case.symbols)
            f.write(root.replace('(sheet_instances', '(sheet (property "Sheetfile" "child/sheet.kicad_sch")) (sheet_instances'))
        tools = FakeTools()

        def retry(cmd, **kwargs):
            self.assertEqual(cmd[1:3], ["pcb", "drc"])
            self.assertIn("--schematic-parity", cmd)
            self.assertNotIn("--save-board", cmd)
            folder = os.path.dirname(cmd[-1])
            self.assertTrue(bench.schematic_of(cmd[-1]))
            self.assertTrue(os.path.isfile(os.path.splitext(cmd[-1])[0] + ".kicad_pro"))
            with open(os.path.join(folder, "child", "sheet.kicad_sch")) as f:
                self.assertEqual(f.read(), "(kicad_sch)")
            self.assertFalse(os.path.exists(os.path.join(folder, "project-backups")))
            return tools(cmd, **kwargs)

        def variant(fn):
            return pf.kicad_variant(board, self.NOTHING, "kicad-cli", fn, schematic=True)

        self.assertIsNotNone(variant(retry))
        self.assertEqual(len(tools.calls), 1)
        tools.missing = "R1"
        self.assertIsNone(variant(retry))
        tools.missing = None

        def unconfirmed(cmd, **kwargs):
            retry(cmd, **kwargs)
            return Proc(0)

        self.assertIsNone(variant(unconfirmed))
        os.remove(os.path.join(self.tmp, "child", "sheet.kicad_sch"))
        self.assertIsNone(variant(retry))
        self.assertEqual(pf.check_board(board, "hd", "kicad-cli", False, tools)["status"], "error")
        os.remove(bench.schematic_of(board))
        self.assertIsNone(variant(retry))

    def test_a_kicad_answer_that_matches_sets_the_seed_aside(self):
        pair = segment_uuids(pf.generate(1).pcb())[:2]
        for n, settings in ((1, {"tcache_count": 0, "mxfast": 0}), (2, {}),
                            (4, {"top_pad": 0, "trim_threshold": 0}), (12, {"tcache_count": 1, "mmap_threshold": 128}),
                            (110, {"tcache_count": 1})):
            tools = PathTools(pair, quiet=[n])
            r = pf.run_seed(1, "hd", "kicad-cli", self.tmp, self.VARIES, runner=tools)
            self.assertEqual(r["status"], "kicad_varies")
            self.assertEqual(r["kicad_varies"], {"folder_length": n, "tcache_count": None, **settings})
            self.assertEqual(len(set(tools.boards)), 1)      # one file, checked each time
        s = pf.run([1], "hd", "kicad-cli", self.tmp, ignore=self.VARIES, runner=PathTools(pair, [3]))
        self.assertEqual(s["failures"], [])
        self.assertEqual(s["counts"], {"kicad_varies": 1})
        self.assertEqual(s["ignored"][0]["status"], "kicad_varies")

    def test_a_hyperdrc_that_changes_does_not_set_a_seed_aside(self):
        # KiCad always reports the pair. HyperDRC would report it too, but only when it is run as
        # KiCad's reruns are: from another folder or with another environment.
        pair = segment_uuids(pf.generate(1).pcb())[:2]
        finding = {"type": "clearance", "severity": "error", "items": [{"uuid": u} for u in pair]}
        lengths = [n for n, _ in pf.VARIANTS]
        for changes in (lambda cmd, env: env is not None,
                        lambda cmd, env: len(os.path.basename(os.path.dirname(cmd[cmd.index("--input") + 1]))) in lengths):
            tools = FakeTools(pair=pair)

            def runner(cmd, **kw):
                if cmd[0] == "hd" and changes(cmd, kw.get("env")):
                    tools.ours = [finding]
                return tools(cmd, **kw)
            r = pf.run_seed(1, "hd", "kicad-cli", self.tmp, self.VARIES, do_shrink=False, runner=runner)
            self.assertEqual(r["status"], "mismatch")
            self.assertEqual(r["signature"], [["missed", "clearance"]])
            self.assertNotIn("kicad_varies", r)

    def test_only_kicad_is_run_again(self):
        pair = segment_uuids(pf.generate(1).pcb())[:2]
        for quiet, status in (([pf.VARIANTS[-1][0]], "kicad_varies"), ([], "mismatch")):
            tools, envs = PathTools(pair, quiet), []

            def runner(cmd, **kw):
                if cmd[0] == "hd":
                    envs.append(kw.get("env"))
                return tools(cmd, **kw)
            r = pf.run_seed(1, "hd", "kicad-cli", self.tmp, self.VARIES, do_shrink=False, runner=runner)
            self.assertEqual(r["status"], status)
            # Once, in the usual environment. (An environment is never printed: it can hold secrets.)
            self.assertEqual([env is None for env in envs], [True])
            checks = [c for c in tools.calls if c[1:3] == ["pcb", "drc"] and "--save-board" not in c]
            self.assertEqual(len(checks), 1 + len(pf.VARIANTS))
            self.assertEqual(len(set(tools.boards)), 1)

    def test_the_variant_folders_hold_the_board_with_its_project_and_rules(self):
        seed = next(n for n in range(50) if pf.generate(n).dru)
        board = pf.generate(seed).write(self.tmp)
        seen = []

        def runner(cmd, capture_output=True, text=True, env=None):
            if cmd[1:3] == ["pcb", "drc"]:
                seen.append((sorted(os.listdir(os.path.dirname(cmd[-1]))), cmd, env))
            return FakeTools()(cmd, capture_output, text)
        self.assertEqual(pf.kicad_variant(board, self.NOTHING, "kicad-cli", runner),
                         {"folder_length": 1, "tcache_count": 0, "mxfast": 0})
        self.assertTrue(seen[0][2] == dict(os.environ, GLIBC_TUNABLES="glibc.malloc.tcache_count=0:glibc.malloc.mxfast=0"))
        self.assertEqual(seen[0][0], ["fuzz%d.kicad_%s" % (seed, e) for e in ("dru", "pcb", "pro")])
        self.assertNotIn("--save-board", seen[0][1])
        self.assertFalse(os.path.exists(os.path.dirname(seen[0][1][-1])))      # removed after

    def test_the_variants_change_the_length_and_the_allocator(self):
        lengths = [n for n, _ in pf.VARIANTS]
        self.assertEqual(lengths, sorted(lengths))
        self.assertLess(lengths[-1], 255)                       # a name a file system takes
        self.assertEqual({s.get("tcache_count") for _, s in pf.VARIANTS}, {None, 0, 1, 2})
        self.assertEqual({s.get("mxfast") for _, s in pf.VARIANTS}, {None, 0})
        envs = []

        def runner(cmd, capture_output=True, text=True, env=None):
            envs.append(env)
            return FakeTools(kicad_writes=False)(cmd, capture_output, text)
        board = pf.generate(1).write(self.tmp)
        with mock.patch.dict(os.environ, {"GLIBC_TUNABLES": "set.outside=1"}):
            self.assertIsNone(pf.kicad_variant(board, self.NOTHING, "kicad-cli", runner))
            self.assertEqual(os.environ["GLIBC_TUNABLES"], "set.outside=1")
        self.assertEqual(len(envs), len(pf.VARIANTS))
        tunables = {}
        for length, env in zip(lengths, envs):
            tunables.setdefault(length, []).append(env["GLIBC_TUNABLES"])
        for values in tunables.values():
            self.assertEqual(len(values), len(set(values)))
        self.assertEqual(tunables[1][0], "glibc.malloc.tcache_count=0:glibc.malloc.mxfast=0")
        self.assertEqual(tunables[2][0], "set.outside=1")
        self.assertEqual(tunables[4][0], "glibc.malloc.top_pad=0:glibc.malloc.trim_threshold=0")
        self.assertEqual(tunables[5][0], "glibc.malloc.tcache_count=1:glibc.malloc.trim_threshold=0")
        self.assertEqual(tunables[6][0], "set.outside=1")
        self.assertEqual(tunables[8][0], "glibc.malloc.tcache_count=1:glibc.malloc.mmap_threshold=16384")
        self.assertEqual(tunables[10][0], "glibc.malloc.tcache_count=1")
        self.assertEqual(tunables[12][0], "glibc.malloc.tcache_count=1:glibc.malloc.mmap_threshold=128")
        self.assertEqual(tunables[49][0], "glibc.malloc.tcache_count=1:glibc.malloc.mmap_threshold=4096")
        self.assertEqual(tunables[15][0], "glibc.malloc.tcache_count=0")
        self.assertEqual(tunables[45][0], "glibc.malloc.tcache_count=0:glibc.malloc.mxfast=0")
        self.assertEqual(tunables[8][1], "set.outside=1")
        self.assertEqual(tunables[12][1], "set.outside=1")
        self.assertEqual(tunables[49][1], "glibc.malloc.tcache_count=2")

    def test_a_severity_difference_is_not_a_match(self):
        pair = segment_uuids(pf.generate(1).pcb())[:2]
        board = pf.generate(1).write(self.tmp)
        ours = [{"type": "clearance", "severity": "warning", "items": [{"uuid": u} for u in pair]}]
        tools = FakeTools(pair=pair, ours=ours)
        self.assertIsNone(pf.kicad_variant(board, {"violations": ours}, "kicad-cli", tools))
        result = pf.check_board(board, "hd", "kicad-cli", False, tools)
        self.assertEqual(result["status"], "mismatch")
        self.assertEqual(result["signature"], [["severity", "clearance"]])

    def test_a_report_from_a_failed_process_cannot_match(self):
        board = pf.generate(1).write(self.tmp)
        for code in (1, 5, -9):
            def failed(cmd, **kwargs):
                FakeTools()(cmd, **kwargs)  # writes a matching report before the failure
                return Proc(code, err="failed after writing")
            self.assertIsNone(pf.kicad_variant(board, self.NOTHING, "kicad-cli", failed))
            result = pf.check_board(board, "hd", "kicad-cli", False, failed)
            self.assertEqual(result["status"], "error")
            self.assertIn("failed after writing", result["error"])

    def test_invalid_items_cannot_hide_a_miss_on_the_first_check_or_retry(self):
        board = pf.generate(1).write(self.tmp)
        pair = segment_uuids(pf.generate(1).pcb())[:2]
        tools = FakeTools(pair=pair)
        self.assertEqual(pf.check_board(board, "hd", "kicad-cli", False, tools)["status"], "mismatch")
        first = {"uuid": pair[0]}
        for items in ([], [first], [first, {}], [first, {"uuid": "bad-uuid"}], [first] * 3):
            with self.subTest(items=items):
                bad = FakeTools(kicad_extra=[{"type": "clearance", "severity": "error", "items": items}])
                result = pf.check_board(board, "hd", "kicad-cli", False, bad)
                self.assertEqual(result["signature"], [["error", "kicad"]])
                self.assertIsNone(pf.kicad_variant(board, self.NOTHING, "kicad-cli", bad))

    def test_invalid_reports_do_not_clear_a_missed_finding(self):
        board = pf.generate(1).write(self.tmp)
        pair = segment_uuids(pf.generate(1).pcb())[:2]
        tools = FakeTools(pair=pair)
        for raw in ("{}", "{", "[]", '{"violations":[]}', '{"violations":null}', '{"violations":[{}]}'):
            def invalid(cmd, **kwargs):
                if kwargs.get("env") is None:
                    return tools(cmd, **kwargs)
                with open(cmd[cmd.index("--output") + 1], "w") as f:
                    f.write(raw)
                return Proc(0)
            result = pf.run_seed(1, "hd", "kicad-cli", self.tmp, self.VARIES, do_shrink=False, runner=invalid)
            self.assertEqual(result["status"], "mismatch", raw)
            self.assertEqual(result["signature"], [["missed", "clearance"]])
        for flag, checker in (("--output", "kicad"), ("--report", "hyperdrc")):
            def empty(cmd, **kwargs):
                if flag not in cmd:
                    return tools(cmd, **kwargs)
                with open(cmd[cmd.index(flag) + 1], "w") as f:
                    f.write("{}")
                return Proc(0)
            result = pf.check_board(board, "hd", "kicad-cli", False, empty)
            self.assertEqual(result["signature"], [["error", checker]])

    def test_a_kicad_that_fails_or_answers_in_part_does_not_set_a_seed_aside(self):
        pair = segment_uuids(pf.generate(1).pcb())[:2]
        board = pf.generate(1).write(self.tmp)
        self.assertIsNone(pf.kicad_variant(board, self.NOTHING, "kicad-cli", FakeTools(kicad_writes=False)))
        extra = [{"type": "hole_to_hole", "severity": "error", "items": [{"uuid": u} for u in pair]}]
        tools = PathTools(pair, quiet=[n for n, _ in pf.VARIANTS])
        tools.kicad_extra = extra       # one difference goes away, another stays
        self.assertIsNone(pf.kicad_variant(board, self.NOTHING, "kicad-cli", tools))

    def test_kicad_the_same_everywhere_is_a_mismatch(self):
        pair = segment_uuids(pf.generate(1).pcb())[:2]
        r = pf.run_seed(1, "hd", "kicad-cli", self.tmp, self.VARIES, do_shrink=False, runner=FakeTools(pair=pair))
        self.assertEqual(r["status"], "mismatch")

    def test_without_the_entry_kicad_is_not_rerun(self):
        pair = segment_uuids(pf.generate(1).pcb())[:2]
        tools = PathTools(pair, quiet=[n for n, _ in pf.VARIANTS])
        r = pf.run_seed(1, "hd", "kicad-cli", self.tmp, [], do_shrink=False, runner=tools)
        self.assertEqual(r["status"], "mismatch")
        self.assertEqual(sum(1 for c in tools.calls if c[1:3] == ["pcb", "drc"]),
                         2 if pf.generate(1).zones else 1)     # the fill, if any, and one check


class RunTests(Tmp):
    def test_parallel_counts(self):
        s = pf.run([1, 2, 3, 4], "hd", "kicad-cli", self.tmp, jobs=2, ignore=[], runner=FakeTools())
        self.assertEqual((s["seeds_asked"], s["seeds_run"], s["counts"], s["failures"]), (4, 4, {"ok": 4}, []))
        self.assertFalse(s["stopped_by_time_limit"])

    def test_time_limit_stops_and_is_reported(self):
        ticks = iter(range(0, 1000, 10))
        logged = []
        s = pf.run(list(range(20)), "hd", "kicad-cli", self.tmp, jobs=1, time_limit=15, ignore=[],
                   runner=FakeTools(), clock=lambda: next(ticks), log=logged.append)
        self.assertTrue(s["stopped_by_time_limit"])
        self.assertLess(s["seeds_run"], 20)

    def test_a_seed_that_raises_is_an_error_row(self):
        with mock.patch.object(pf, "run_seed", side_effect=ValueError("bad report")):
            s = pf.run([7], "hd", "kicad-cli", self.tmp, ignore=[], runner=FakeTools())
        self.assertEqual(s["failures"][0]["seed"], 7)
        self.assertEqual(s["failures"][0]["status"], "error")
        self.assertIn("ValueError: bad report", s["failures"][0]["error"])

    def test_failures_are_logged(self):
        pair = segment_uuids(pf.generate(1).pcb())[:2]
        logged = []
        s = pf.run([1], "hd", "kicad-cli", self.tmp, ignore=[], do_shrink=False, runner=FakeTools(pair=pair),
                   log=logged.append)
        self.assertEqual(s["counts"], {"mismatch": 1})
        self.assertIn("seed 1: mismatch", logged[0])

    def test_reads_the_repository_ignore_list_by_default(self):
        with mock.patch.object(pf, "load_ignore", return_value=[]) as li:
            pf.run([1], "hd", "kicad-cli", self.tmp, runner=FakeTools())
        li.assert_called_once()


class MarkdownTests(unittest.TestCase):
    def summary(self, failures, stopped=False):
        return {"seeds_asked": 10, "seeds_run": 8 if stopped else 10, "stopped_by_time_limit": stopped,
                "seconds": 1.5, "counts": {"ok": 9, "mismatch": 1}, "failures": failures, "ignored": []}

    def test_clean(self):
        md = pf.summary_markdown(self.summary([]))
        self.assertIn("10 of 10 seeds run in 1.5 s.", md)
        self.assertIn("| ok | 9 |", md)
        self.assertNotIn("| Seed |", md)

    def test_failures_and_run_url(self):
        f = [{"seed": 3, "status": "mismatch", "signature": [["missed", "clearance"]],
              "shrunk": {"items": 9, "from_items": 30, "rules": 0, "from_rules": 2}},
             {"seed": 4, "status": "error", "error": "kicad: x"}]
        md = pf.summary_markdown(self.summary(f, stopped=True), "https://run")
        self.assertIn("(stopped by the time limit)", md)
        self.assertIn("| 3 | mismatch | missed clearance | 9 of 30 items, 0 of 2 rules |", md)
        self.assertIn("| 4 | error | kicad: x | - |", md)
        self.assertIn("Run: https://run", md)

    def test_long_lists_are_cut(self):
        f = [{"seed": i, "status": "mismatch", "signature": [["extra", "clearance"]]} for i in range(60)]
        md = pf.summary_markdown(self.summary(f))
        self.assertIn("... and 10 more.", md)
        self.assertNotIn("| 55 |", md)


class FakeAPI:
    """A GitHub REST API holding issues in memory."""

    def __init__(self, issues=None):
        self.issues = issues or []
        self.calls = []

    def __call__(self, method, path, body=None):
        self.calls.append((method, path, body))
        if method == "GET":
            want = "labels=%s" % pf.ISSUE_LABEL in path
            return [i for i in self.issues if i["state"] == "open"
                    and (not want or pf.ISSUE_LABEL in i.get("labels", []))]
        if method == "POST" and path.endswith("/issues"):
            n = 1 + max([i["number"] for i in self.issues] or [0])
            self.issues.append({"number": n, "state": "open", "title": body["title"], "body": body["body"],
                                "labels": body["labels"], "comments": []})
            return {"number": n}
        n = int(path.split("/issues/")[1].split("/")[0])
        issue = next(i for i in self.issues if i["number"] == n)
        if method == "PATCH":
            issue.update(title=body["title"], body=body["body"])
        else:
            issue.setdefault("comments", []).append(body["body"])
        return {}


SUMMARY = {"seeds_asked": 5, "seeds_run": 5, "stopped_by_time_limit": False, "seconds": 2.0,
           "counts": {"ok": 4, "mismatch": 1}, "ignored": [],
           "failures": [{"seed": 2, "status": "mismatch", "signature": [["extra", "clearance"]]}]}


class IssueTests(unittest.TestCase):
    def test_nothing_when_clean(self):
        api = FakeAPI()
        self.assertEqual(pf.report_issue(dict(SUMMARY, failures=[]), "o/r", api), ("none", None))
        self.assertEqual(api.calls, [])

    def test_opens_one_then_updates_it(self):
        api = FakeAPI([{"number": 1, "state": "open", "title": "a pull request", "body": pf.ISSUE_MARKER,
                        "labels": [pf.ISSUE_LABEL], "pull_request": {}},
                       {"number": 2, "state": "closed", "title": "old", "body": pf.ISSUE_MARKER,
                        "labels": [pf.ISSUE_LABEL]}])
        self.assertEqual(pf.report_issue(SUMMARY, "o/r", api, "https://run/1"), ("opened", 3))
        self.assertEqual(pf.report_issue(SUMMARY, "o/r", api, "https://run/2"), ("updated", 3))
        open_ = [i for i in api.issues if i["state"] == "open" and "pull_request" not in i]
        self.assertEqual(len(open_), 1)
        issue = open_[0]
        self.assertEqual(issue["labels"], [pf.ISSUE_LABEL])
        self.assertIn("https://run/2", issue["body"])
        self.assertTrue(issue["body"].startswith(pf.ISSUE_MARKER))
        self.assertEqual(len(issue["comments"]), 2)
        self.assertIn("https://run/1", issue["comments"][0])
        self.assertIn("https://run/2", issue["comments"][1])
        for comment in issue["comments"]:
            record, = json.loads(comment.split("```json\n")[1].split("\n```")[0])
            self.assertEqual(record["seed"], 2)
            self.assertIn("extra clearance", record["cause"])
        self.assertEqual(issue["title"], "Randomised parity: 1 seed(s) differ from KiCad")

    def test_each_failed_seed_has_a_record_even_after_the_table_limit(self):
        failures = [{"seed": n, "status": "error"} for n in range(201)]
        summary = dict(SUMMARY, date="2026-12-23", failures=failures + failures[:1])
        api = FakeAPI()
        pf.report_issue(summary, "o/r", api)
        records = []
        for comment in api.issues[0]["comments"]:
            self.assertLess(len(comment), 65536)
            records.extend(json.loads(comment.split("```json\n")[1].split("\n```")[0]))
        self.assertEqual([r["seed"] for r in records], list(range(201)))
        self.assertTrue(all(r["date"] == "2026-12-23" and "error" in r["cause"] for r in records))

    def test_wide_signatures_and_invalid_seed(self):
        api = FakeAPI()
        with self.assertRaisesRegex(ValueError, "invalid failed seed"):
            pf.report_issue(dict(SUMMARY, failures=[{"seed": -1}]), "o/r", api)
        self.assertFalse(api.calls)
        sig = [(side, kind) for side in ("extra", "missed", "severity") for kind in bench.TYPES]
        failures = [{"seed": i, "status": "mismatch", "signature": sig} for i in range(100)]
        pf.report_issue(dict(SUMMARY, failures=failures), "o/r", api, "https://run")
        issue, = api.issues
        self.assertLess(len(issue["body"]), 65536)
        comment, = issue["comments"]
        self.assertLess(len(comment), 65536)
        records = json.loads(comment.split("json\n")[-1].rsplit("\n", 1)[0])
        self.assertEqual([r["seed"] for r in records], list(range(100)))

    def test_finds_the_issue_by_its_marker_without_the_label(self):
        api = FakeAPI([{"number": 9, "state": "open", "title": "t", "body": "x " + pf.ISSUE_MARKER, "labels": []},
                       {"number": 4, "state": "open", "title": "other", "body": "unrelated", "labels": []}])
        self.assertEqual(pf.report_issue(SUMMARY, "o/r", api), ("updated", 9))

    def test_github_api(self):
        seen = []

        class Resp:
            def __init__(self, text):
                self.text = text

            def __enter__(self):
                return self

            def __exit__(self, *a):
                return False

            def read(self):
                return self.text.encode()

        def opener(req):
            seen.append(req)
            return Resp('{"number": 5}' if req.get_method() == "POST" else "")

        call = pf.github_api("tok", base="https://api.example", opener=opener)
        self.assertEqual(call("POST", "/repos/o/r/issues", {"title": "t"}), {"number": 5})
        self.assertIsNone(call("GET", "/repos/o/r/issues"))
        self.assertEqual(seen[0].full_url, "https://api.example/repos/o/r/issues")
        self.assertEqual(seen[0].get_header("Authorization"), "Bearer tok")
        self.assertEqual(json.loads(seen[0].data), {"title": "t"})
        self.assertIsNone(seen[1].data)


class MainTests(Tmp):
    def main(self, argv, **kw):
        out, err = io.StringIO(), io.StringIO()
        with redirect_stdout(out), redirect_stderr(err):
            rc = pf.main(argv, **kw)
        return rc, out.getvalue(), err.getvalue()

    def test_gen(self):
        rc, out, _ = self.main(["gen", "4", "--out", self.tmp])
        self.assertEqual(rc, 0)
        self.assertTrue(out.strip().endswith("fuzz4.kicad_pcb"))
        self.assertTrue(os.path.exists(os.path.join(self.tmp, "fuzz4.kicad_pro")))

    def test_issue(self):
        path = os.path.join(self.tmp, "s.json")
        with open(path, "w") as f:
            json.dump(SUMMARY, f)
        api = FakeAPI()
        rc, out, _ = self.main(["issue", "--summary", path, "--repo", "o/r", "--run-url", "u"], api=api)
        self.assertEqual((rc, out), (0, "issue: opened #1\n"))
        with mock.patch.dict(os.environ, {}, clear=True):
            rc, _, err = self.main(["issue", "--summary", path, "--repo", "o/r"])
        self.assertEqual(rc, 1)
        self.assertIn("GITHUB_TOKEN", err)
        with mock.patch.dict(os.environ, {"GITHUB_TOKEN": "t"}), \
                mock.patch.object(pf, "github_api", return_value=FakeAPI()) as ga:
            rc, out, _ = self.main(["issue", "--summary", path, "--repo", "o/r"])
        ga.assert_called_once_with("t")
        self.assertEqual(out, "issue: opened #1\n")
        clean = os.path.join(self.tmp, "c.json")
        with open(clean, "w") as f:
            json.dump(dict(SUMMARY, failures=[]), f)
        rc, out, _ = self.main(["issue", "--summary", clean, "--repo", "o/r"], api=FakeAPI())
        self.assertEqual((rc, out), (0, "issue: none\n"))

    def test_run(self):
        js, md = os.path.join(self.tmp, "f.json"), os.path.join(self.tmp, "f.md")
        with mock.patch.object(bench, "find_kicad_cli", return_value="kicad-cli"):
            rc, out, _ = self.main(["run", "--hyperdrc", "hd", "--seeds", "0:3", "--jobs", "2", "--out",
                                    os.path.join(self.tmp, "o"), "--json", js, "--markdown", md], runner=FakeTools())
        self.assertEqual(rc, 0)
        self.assertIn("3 of 3 seeds", out)
        with open(js) as f:
            self.assertEqual(json.load(f)["counts"], {"ok": 3})
        with open(md) as f:
            self.assertIn("| ok | 3 |", f.read())

    def test_seed_file(self):
        path = os.path.join(self.tmp, "seeds.json")
        entry = {"seed": 0, "date": "2026-12-23", "cause": "A rounding error."}
        args = ["run", "--hyperdrc", "hd", "--seed-file", path, "--out", self.tmp]
        with mock.patch.object(bench, "find_kicad_cli", return_value="kicad-cli"):
            with open(path, "w") as f:
                json.dump([entry, dict(entry, seed=7)], f)
            with mock.patch.object(pf, "run_seed", wraps=pf.run_seed) as checked:
                rc, out, _ = self.main(args + ["--jobs", "1"], runner=FakeTools())
                self.assertEqual(rc, 0)
                self.assertIn("2 of 2 seeds", out)
                self.assertEqual([call.args[0] for call in checked.call_args_list], [0, 7])
            for options in (args + ["--seeds", "0:2"], ["run", "--hyperdrc", "hd", "--seeds", "4:4"],
                            ["run", "--hyperdrc", "hd", "--seeds=-1"], ["run", "--hyperdrc", "hd", "--seeds=-1:5"]):
                with self.assertRaises(SystemExit):
                    self.main(options)
            for invalid in ([], {}, [None], [{}], [entry, entry], [dict(entry, date="2025-02-29")],
                            [dict(entry, cause=" ")], [dict(entry, seed=True)], [dict(entry, seed=-1)],
                            [dict(entry, seed="2")], [dict(entry, date=4)], [dict(entry, extra=True)]):
                with open(path, "w") as f:
                    json.dump(invalid, f)
                with self.assertRaises(SystemExit):
                    self.main(args)

    def test_issue_22_seeds_and_ci_step(self):
        seeds = pf.load_seeds(os.path.join(ROOT, "tools", "parity_seeds.json"))
        # Include the first run in the edit history as well as the 52 seeds in comments.
        original = {
            103893554, 103898415, 103901753, 103902843, 103905608, 103906493, 103913726, 103915302,
            103915440, 103919167, 103920521, 103923973, 103925654, 103926406, 103927936, 103929510,
            103929539, 103931215, 103940785, 103941488, 103944290, 103946669, 103947560, 103947785,
            103948442, 103949106, 103961407, 103964370, 103965768, 103967820, 103968601, 103970095,
            103974012, 103978123, 103978434, 103978455, 103983290, 103983876, 103993726, 103997166,
            103999068, 104002009, 104003849, 104006079, 104013489, 104022306, 104023885, 104024188,
            104026356, 104035599, 104037302, 104042263, 104048837,
        }
        # The scheduled runs on 24 and 25 December added six cases to issue 22.
        later = {104056793, 104056804, 104058521, 104058549, 104061373, 104064934}
        # The scheduled runs on 28 and 29 December added nine cases.
        december_28 = {104075323, 104075687, 104076049, 104076777, 104078339, 104078831}
        december_29 = {104082728, 104084320, 104084936}
        december_30 = {104085100, 104085579, 104086574, 104086718, 104087070, 104087228,
                       104087252, 104087897, 104088804, 104088922, 104089145}
        december_31 = {104093288}
        self.assertEqual((original | later | december_28 | december_29 | december_30 | december_31).difference(seeds), set())
        self.assertTrue({502, 1884, 2470, 5319}.issubset(seeds))
        with open(os.path.join(ROOT, ".github", "workflows", "ci.yml"), encoding="utf-8") as f:
            job = f.read().split("  kicad-compare:", 1)[1].split("  mps-token:", 1)[0]
        self.assertLess(job.index("--seeds 0:200"), job.index("--seed-file tools/parity_seeds.json"))
        for name in ("regressions.json", "regressions.md", "regressions-out/"):
            self.assertIn("            " + name + "\n", job)

    def test_run_fails_on_a_mismatch(self):
        pair = segment_uuids(pf.generate(1).pcb())[:2]
        with mock.patch.object(bench, "find_kicad_cli", return_value="kicad-cli"):
            rc, _, err = self.main(["run", "--hyperdrc", "hd", "--seeds", "1", "--no-shrink", "--out", self.tmp],
                                   runner=FakeTools(pair=pair))
        self.assertEqual(rc, 1)
        self.assertIn("seed 1: mismatch", err)

    def test_run_fails_when_the_time_limit_stops_it(self):
        stopped = {"seeds_asked": 9, "seeds_run": 2, "stopped_by_time_limit": True, "seconds": 9.0,
                   "counts": {"ok": 2}, "failures": [], "ignored": []}
        with mock.patch.object(bench, "find_kicad_cli", return_value="kicad-cli"), \
                mock.patch.object(pf, "run", return_value=stopped):
            rc, _, err = self.main(["run", "--hyperdrc", "hd", "--time-limit", "1", "--out", self.tmp])
        self.assertEqual(rc, 1)
        self.assertIn("the time limit stopped the run after 2 of 9 seeds", err)

    def test_run_needs_kicad(self):
        with mock.patch.object(bench, "find_kicad_cli", return_value=None):
            with self.assertRaises(SystemExit):
                self.main(["run", "--hyperdrc", "hd"])


@unittest.skipUnless(os.environ.get("HD_BIN") and bench.find_kicad_cli(), "HD_BIN and kicad-cli needed")
class EndToEndTests(Tmp):
    def test_tertiary_bore_keeps_the_original_incomplete_check(self):
        stem = "bore_tertiary_ring"
        for ext in (".kicad_pcb", ".kicad_pro"):
            shutil.copyfile(os.path.join(ROOT, "tests", "kicad", stem + ext), os.path.join(self.tmp, stem + ext))
        result = pf.check_board(os.path.join(self.tmp, stem + ".kicad_pcb"), os.environ["HD_BIN"],
                                bench.find_kicad_cli(), False)
        self.assertEqual(result["status"], "incomplete", result)
        self.assertEqual(result["signature"], [["incomplete", "hyperdrc"]])
        self.assertNotEqual(result["exit"], 0)
        self.assertTrue(any("1 pair(s) closer" in note for note in result["notes"]))

    def test_unread_text_creepage_with_clearance(self):
        # A separate violation gives exit 2 even when creepage is incomplete.
        sys.path.insert(0, os.path.join(ROOT, "tests", "kicad"))
        try:
            import make_boards
        finally:
            sys.path.pop(0)
        b = make_boards.Board("graphic_creep", dru="(version 1)\n(rule c (constraint creepage (min 1mm)))\n")
        b.outline(0, 0, 40, 30)
        b.track(5, 5, 10, 5, 0.2, "F.Cu", "A")
        b.track(5, 5.3, 10, 5.3, 0.2, "F.Cu", "B")
        b.raw('(gr_text "X" (at 20 10) (layer "F.Cu" knockout) (uuid "%s") (effects (font (size 1 1) (thickness 0.15))))' % b.uuid())
        b.write(self.tmp)
        result = pf.check_board(os.path.join(self.tmp, b.name + ".kicad_pcb"), os.environ["HD_BIN"],
                                bench.find_kicad_cli(), False)
        self.assertEqual(result["status"], "incomplete", result)
        self.assertEqual(result["exit"], 2)
        self.assertTrue(any("creepage not fully checked" in n for n in result["notes"]))
        self.assertGreaterEqual(result["compare"]["both"], 1)

    def test_net_tie_zone(self):
        # BOARD::FillItemMap omits the footprint zone in KiCad 10.0.9.
        # Verify the named pads independently. The strict reader must
        # continue to reject a pair without its second identifier.
        sys.path.insert(0, os.path.join(ROOT, "tests", "kicad"))
        try:
            import make_boards
        finally:
            sys.path.pop(0)
        b = make_boards.Board("net_tie_zone")
        b.outline(0, 0, 30, 30)
        fill = "(pts (xy 9 9.8) (xy 11 9.8) (xy 11 10.2) (xy 9 10.2))"
        zone_id = b.uuid()
        zone = ('(zone (net 0) (net_name "") (layer "F.Cu") (uuid "%s") (hatch edge 0.5) '
                '(connect_pads yes (clearance 0)) (min_thickness 0.1) (fill yes) '
                '(filled_areas_thickness no) (polygon %s) (filled_polygon (layer "F.Cu") %s))' % (zone_id, fill, fill))
        pads = [(str(i), "smd", "rect", (x, 0), 0, '(size 0.6 0.6) (layers "F.Cu") (net %d "%s")' % (b.net(n), n))
                for i, x, n in [(1, -1, "A"), (2, 1, "B")]]
        b.footprint("NT1", 10, 10, 0, pads, extra='(net_tie_pad_groups "1") ' + zone)
        b.write(self.tmp)
        board = os.path.join(self.tmp, b.name + ".kicad_pcb")
        ref = os.path.join(self.tmp, "kicad.json")
        hd = os.path.join(self.tmp, "hyperdrc.json")
        bench.run_kicad(bench.find_kicad_cli(), board, ref)
        bench.run_hyperdrc(os.environ["HD_BIN"], board, hd)
        with self.assertRaisesRegex(ValueError, "wrong item count"):
            bench.read_report(ref, kicad_board=board)
        with open(ref, encoding="utf-8") as f:
            findings = [v for v in json.load(f)["violations"] if v["type"] in bench.TYPES]
        self.assertCountEqual([v["type"] for v in findings], ["clearance", "clearance", "shorting_items"])
        self.assertTrue(all(len(v["items"]) == 1 for v in findings))
        expected = [(v["type"], v["severity"], v["items"][0]["uuid"]) for v in findings]
        result = bench.read_report(hd)
        self.assertTrue(result["complete"])
        actual = []
        pad_ids = re.findall(r'\(pad [^\n]*?\(uuid "([^"]+)"', b.pcb())
        self.assertEqual(len(pad_ids), 2)
        for v in result["violations"]:
            items = v["items"]
            ids = {i["kind"]: i["uuid"] for i in items}
            self.assertEqual(ids["zone"], zone_id)
            pads = [i["uuid"] for i in items if i["kind"] == "pad"]
            if v["type"] == "shorting_items":
                # The CLI lists only the first pad. The checker also names
                # the second pad and the footprint zone that joined them.
                self.assertEqual(pads, pad_ids)
            else:
                self.assertEqual(len(pads), 1)
            actual.append((v["type"], v["severity"], pads[0]))
        self.assertCountEqual(actual, expected)

        # Stop the fill 0.04 mm before the second pad. KiCad expands the
        # old fill by 0.05 mm, which brings the second pad into the group.
        for legacy in (False, True):
            text = b.pcb().replace("(xy 11 ", "(xy 10.66 ")
            if legacy:
                text = text.replace("(filled_areas_thickness no)", "")
            with open(board, "w", encoding="utf-8") as f:
                f.write(text)
            bench.run_kicad(bench.find_kicad_cli(), board, ref)
            bench.run_hyperdrc(os.environ["HD_BIN"], board, hd)
            with open(ref, encoding="utf-8") as f:
                shorts = [v for v in json.load(f)["violations"] if v["type"] == "shorting_items"]
            self.assertEqual(len(shorts), int(legacy))
            result = bench.read_report(hd)
            self.assertEqual(result["complete"], not legacy)
            if legacy:
                self.assertTrue(any("net-tie pad groups not fully checked" in n for n in result["notes"]))
            else:
                self.assertFalse(any(v["type"] == "shorting_items" for v in result["violations"]))

    def test_a_few_real_seeds(self):
        # KiCad 10.0.9 can give two different assertion results on seed 0.
        # Retry only KiCad. One full answer must match the original HyperDRC report.
        variants = [entry for entry in pf.load_ignore() if entry.get("kind") == "kicad_varies"]
        s = pf.run([0, 1, 2], os.environ["HD_BIN"], bench.find_kicad_cli(), self.tmp, ignore=variants, do_shrink=False)
        self.assertEqual(s["failures"], [])
        self.assertEqual(s["seeds_run"], 3)
        self.assertLessEqual(set(s["counts"]), {"ok", "kicad_varies"})


if __name__ == "__main__":
    unittest.main()
