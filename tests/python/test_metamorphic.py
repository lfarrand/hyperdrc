#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 Lee Farrand
"""Tests for tools/metamorphic.py. A fake runner writes the reports of a checker. With HD_BIN set,
the planted faults run with the real hyperdrc: a runner damages the board before hyperdrc reads it,
as a checker with that fault would."""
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

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, os.path.join(ROOT, "tools"))
import metamorphic as mm  # noqa: E402
import parity_fuzz as pf  # noqa: E402

HD_BIN = os.environ.get("HD_BIN")


class Proc:
    def __init__(self, rc=0, out="", err=""):
        self.returncode, self.stdout, self.stderr = rc, out, err


def case_of(*items, dru=(), seed=1, fixed=0):
    c = pf.Case(seed, 0)
    c.items, c.dru, c.fixed = list(items), list(dru), fixed
    c.net("A"), c.net("B")
    return c


def segment(x0, y0, x1, y1, uid="s1", net=1, width=0.2):
    return ('(segment (start %s %s) (end %s %s) (width %s) (layer "F.Cu") (net %d) (uuid "%s"))'
            % (x0, y0, x1, y1, width, net, uid))


def via(x, y, uid="v1", net=2):
    return '(via (at %s %s) (size 0.6) (drill 0.3) (layers "F.Cu" "B.Cu") (net %d) (uuid "%s"))' % (x, y, net, uid)


def pad_fp(pad, x=10, y=20, angle="", uid="f1"):
    return '(footprint "x" (layer "F.Cu") (uuid "%s") (at %s %s%s) %s)' % (uid, x, y, angle and " %s" % angle, pad)


def finding(typ="clearance", items=(("s1", "A"), ("v1", "B")), actual=0.1, required=0.2, pos=(1.0, 2.0), rule="",
            layer="F.Cu", gap=None):
    return {"type": typ, "severity": "error", "rule": rule, "layer": layer, "actual": actual, "required": required,
            "gap": actual if gap is None else gap, "pos": list(pos), "items": [{"uuid": u, "net": n} for u, n in items]}


def report(*violations, **more):
    return dict({"violations": list(violations), "notes": ["a note"], "stats": {"zones_not_checked": 0},
                 "custom_rules": {"complete": True}}, **more)


class Fake:
    """A checker: make(text of the board) gives its report (None: it writes none)."""

    def __init__(self, make, rc=0):
        self.make, self.rc, self.calls = make, rc, []

    def __call__(self, cmd, capture_output=True, text=True):
        self.calls.append(cmd)
        with open(cmd[cmd.index("--input") + 1], encoding="utf-8") as f:
            out = self.make(f.read())
        if out is not None:
            with open(cmd[cmd.index("--report") + 1], "w", encoding="utf-8") as f:
                json.dump(out, f)
        return Proc(self.rc, err="boom")


class Tmp(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.mkdtemp(prefix="mm-test-")
        self.addCleanup(shutil.rmtree, self.tmp, True)


class ParseTests(unittest.TestCase):
    def test_round_trip(self):
        text = '(via (at 1 -2.5) (layers "F.Cu" "a (b) \\" c"))'
        self.assertEqual(mm.dump(mm.parse(text)), text)

    def test_bad_text(self):
        for bad in ("(a", "a", "(a) (b)", ")", ""):
            with self.assertRaises(ValueError, msg=bad):
                mm.parse(bad)

    def test_all_generator_items_are_known(self):
        for seed in range(40):
            for text in pf.generate(seed).items:
                # A groove stadium groups its four outline lines and arcs into one shrinkable item.
                parts = text.splitlines() if text.lstrip().startswith("(gr_") and "\n" in text else [text]
                for part in parts:
                    mm.Placement(1, 2, 1, True).item(mm.parse(part))


class PlacementTests(unittest.TestCase):
    def test_move(self):
        p = mm.Placement(5, -7)
        self.assertEqual(p.point(1, 2), (6, -5))
        self.assertEqual(p.angle(30), 30)

    def test_turn_agrees_with_the_angle(self):
        # A pad at `a` has its +x direction at (cos a, -sin a) on the board: y points down.
        for q in range(4):
            p = mm.Placement(quarters=q)
            for a in (0, 30, 90, 200):
                want = math.radians(p.angle(a))
                x, y = p.point(math.cos(math.radians(a)), -math.sin(math.radians(a)))
                self.assertAlmostEqual(x, math.cos(want))
                self.assertAlmostEqual(y, -math.sin(want))
        self.assertEqual(mm.Placement(quarters=1).point(1, 0), (0, -1))
        self.assertEqual(mm.Placement(quarters=4).point(3, 4), (3, 4))

    def test_mirror_comes_before_the_turn(self):
        p = mm.Placement(10, 0, 1, True)
        self.assertEqual(p.point(1, 2), (12, 1))
        self.assertEqual(p.angle(30), 60)

    def test_all_points_of_an_item(self):
        arc = mm.parse('(arc (start 1 2) (mid 3 4) (end 5 6) (width 0.2) (layer "F.Cu") (net 1) (uuid "a"))')
        out = mm.Placement(1000000, 0).item(arc)
        self.assertEqual([p for p in mm.walk_points(out)], [(2000000, 2000000), (4000000, 4000000), (6000000, 6000000)])
        self.assertEqual(mm.first(out, "width"), ["width", "0.2"])
        self.assertEqual(mm.first(arc, "start"), ["start", "1", "2"])        # the original stays

    def test_footprint_turn(self):
        fp = mm.parse(pad_fp('(pad "1" smd rect (at 1 2 30) (size 1 2) (uuid "p"))', angle="30"))
        out = mm.Placement(quarters=1).item(fp)
        self.assertEqual(mm.first(out, "at"), ["at", "20", "-10", "120"])
        self.assertEqual(mm.first(mm.first(out, "pad"), "at"), ["at", "1", "2", "120"])   # its place is local

    def test_footprint_mirror(self):
        pad = ('(pad "1" smd custom (at 1 2 30) (size 1 2) (chamfer top_left bottom_right) (rect_delta 0.1 0.2)'
               ' (drill 0.3 (offset 0.4 0.5)) (primitives (gr_poly (pts (xy 1 0) (xy 0 1)))) (uuid "p"))')
        out = mm.first(mm.Placement(mirror=True).item(mm.parse(pad_fp(pad))), "pad")
        self.assertEqual(mm.first(out, "at"), ["at", "-1", "2", "330"])
        self.assertEqual(mm.first(out, "chamfer"), ["chamfer", "top_right", "bottom_left"])
        self.assertEqual(mm.first(out, "rect_delta"), ["rect_delta", "-0.1", "0.2"])
        self.assertEqual(mm.first(mm.first(out, "drill"), "offset"), ["offset", "-0.4", "0.5"])
        self.assertEqual(list(mm.walk_points(mm.first(out, "primitives"))), [(-1000000, 0), (0, 1000000)])

    def test_two_mirrors_and_four_turns_give_the_board_back(self):
        case = pf.generate(3)
        parts = [part for t in case.items for part in (t.splitlines() if t.lstrip().startswith("(gr_") and "\n" in t else [t])]
        for place, n in ((mm.Placement(mirror=True), 2), (mm.Placement(quarters=1), 4)):
            nodes = [mm.parse(t) for t in parts]
            for _ in range(n):
                nodes = [place.item(node) for node in nodes]
            self.assertEqual([list(mm.walk_points(node)) for node in nodes],
                             [list(mm.walk_points(mm.parse(t))) for t in parts])

    def test_unknown_items_are_errors(self):
        with self.assertRaisesRegex(ValueError, "unknown item: target"):
            mm.Placement().item(["target"])
        with self.assertRaisesRegex(ValueError, "unknown item in a footprint: fp_unknown"):
            mm.Placement().item(mm.parse("(footprint (at 0 0) (fp_unknown (start 0 0)))"))


class CutTests(unittest.TestCase):
    def cut(self, *items, clear=True, dru=()):
        return mm.cut(case_of(*items, dru=dru), random.Random(1), clear)

    def test_two_pieces_on_the_same_line(self):
        case, pieces = self.cut(segment(0, 0, 10, 5), via(50, 50))
        a, b = (mm.parse(t) for t in case.items[:2])
        (new, old), = pieces.items()
        self.assertEqual((old, mm.item_uuid(a), mm.item_uuid(b)), ("s1", "s1", new))
        x, y = mm.point(mm.first(a, "end"))
        self.assertEqual((x, y), mm.point(mm.first(b, "start")))
        self.assertEqual(x, 2 * y)                                    # exactly on the line
        self.assertTrue(0 < x < 10000000)
        self.assertEqual((mm.point(mm.first(a, "start")), mm.point(mm.first(b, "end"))), ((0, 0), (10000000, 5000000)))
        self.assertEqual(mm.first(b, "width"), ["width", "0.2"])
        self.assertEqual(case.items[2], via(50, 50))

    def test_no_whole_nm_point_on_the_line(self):
        self.assertEqual(mm.cut_points(mm.parse(segment(0, 0, 0.000003, 0.000002)), random.Random(1)), [])
        self.assertEqual(self.cut(segment(0, 0, 0.000003, 0.000002)), (None, {}))
        self.assertEqual(self.cut(via(0, 0)), (None, {}))

    def test_clear_needs_a_free_point(self):
        cover = ('(zone (net 2) (net_name "B") (layer "F.Cu") (uuid "z") (fill (thermal_gap 0.5))'
                 ' (polygon (pts (xy -1 -1) (xy 11 -1) (xy 11 1) (xy -1 1))))')
        self.assertIsNone(self.cut(segment(0, 0, 10, 0), cover)[0])
        self.assertIsNotNone(self.cut(segment(0, 0, 10, 0), cover, clear=False)[0])

    def test_an_area_rule_keeps_its_tracks_whole(self):
        area = ('(zone (net 0) (layer "F.Cu") (uuid "z") (keepout (tracks allowed))'
                ' (polygon (pts (xy 0 -1) (xy 1 -1) (xy 1 1) (xy 0 1))))')
        rule = "(rule r (condition \"A.intersectsArea('k')\") (constraint clearance (min 1mm)))"
        self.assertIsNone(self.cut(segment(0, 0, 10, 0), area, clear=False, dru=[rule])[0])
        self.assertIsNotNone(self.cut(segment(0, 0, 10, 0), area, clear=False)[0])
        _, pieces = self.cut(segment(0, 0, 10, 0), segment(0, 5, 10, 5, "s2"), area, clear=False, dru=[rule])
        self.assertEqual(list(pieces.values()), ["s2"])

    def test_a_group_gets_the_new_piece(self):
        case, pieces = self.cut(segment(0, 0, 10, 0), '(group "g" (uuid "g1") (members "s1" "x"))')
        self.assertEqual(mm.first(mm.parse(case.items[2]), "members"), ["members", '"s1"', '"x"', '"%s"' % list(pieces)[0]])
        self.assertEqual(mm.add_member('(group "g" (members "x"))', "s1", "n"), '(group "g" (members "x"))')

    def test_boxes(self):
        box = lambda t: [round(v) for v in mm.box_of(mm.parse(t))]
        self.assertEqual(box(segment(0, 0, 1, 2)), [-100000, -100000, 1100000, 2100000])
        self.assertEqual(box(via(1, 1)), [700000, 700000, 1300000, 1300000])
        self.assertEqual(box("(gr_circle (center 1 1) (end 1 3))"), [-1000000, -1000000, 3000000, 3000000])
        # Half a circle of radius 1: the box holds it, whatever its side.
        x0, y0, x1, y1 = box("(arc (start 0 0) (mid 1 1) (end 2 0) (width 0.2))")
        self.assertTrue(x0 <= 0 and y0 <= -100000 and x1 >= 2100000 and y1 >= 1100000)
        self.assertEqual(mm.arc_radius((0, 0), (1, 0), (2, 0)), 2)       # three points on a line
        x0, y0, x1, y1 = box(pad_fp('(pad "1" smd custom (at 1 0) (size 1 1) (rect_delta 0 0.1) (drill 0.2 (offset 0.3 0))'
                                    ' (primitives (gr_poly (pts (xy 2 0) (xy 0 2)))))', 0, 0))
        self.assertTrue(x0 <= -3300000 and x1 >= 3300000)


class TransformTests(unittest.TestCase):
    def items(self, *a, **k):
        return mm.transform(*a, **k).case.items

    def test_equal_seeds_give_equal_changes(self):
        for name in mm.TRANSFORMS:
            a, b = (mm.transform(mm.filled(pf.generate(5)), name) for _ in range(2))
            self.assertEqual(a and a.case.pcb(), b and b.case.pcb(), name)
            if a:
                self.assertNotEqual(a.case.pcb(), mm.filled(pf.generate(5)).pcb(), name)

    def test_order_keeps_tracks_and_vias_in_theirs(self):
        case = mm.filled(pf.generate(8))
        head = lambda items: [t for t in items if mm.parse(t)[0] in ("segment", "arc", "via")]
        ordered, mixed = self.items(case, "order"), self.items(case, "shuffle")
        self.assertEqual(sorted(ordered), sorted(case.items))
        self.assertEqual(sorted(mixed), sorted(case.items))
        self.assertEqual(head(ordered), head(case.items))
        self.assertNotEqual(ordered, case.items)
        self.assertNotEqual(head(mixed), head(case.items))

    def test_arc_ties_stay_in_the_parity_generator(self):
        g = pf.Gen(7)
        g.targets["clearance"] = [150000]
        for gap, moved in [(-1, -2000), (0, 2000), (149500, 148000), (150001, 152000), (99000, 99000)]:
            with mock.patch.object(g, "boundary_gap", return_value=gap):
                g.arc_margin = 0
                self.assertEqual(g.arc_gap(), gap)
                g.arc_margin = 2000
                self.assertEqual(g.arc_gap(), moved)
        original = mm.generate(7, arc_margin=0)
        changed = mm.generate(7)
        self.assertNotEqual(original.pcb(), changed.pcb())
        self.assertEqual(original.dru, changed.dru)
        self.assertEqual([mm.item_uuid(mm.parse(i)) for i in original.items],
                         [mm.item_uuid(mm.parse(i)) for i in changed.items])
        self.assertEqual(original.pcb(), mm.filled(pf.generate(7, arc_margin=0, generate_exclusions=False, extended=False)).pcb())

    def test_transformations_preserve_the_original_project(self):
        # Regenerating a random set of exclusions after a change in item order
        # changed the severity of a length finding on 17 and of a drill on 93.
        for seed in (17, 93, 121):
            case = mm.generate(seed)
            self.assertNotIn("drc_exclusions", case.project()["board"]["design_settings"])
            for name in ("move", "turn", "mirror", "shuffle", "cut"):
                change = mm.transform(case, name)
                if change:
                    self.assertEqual(change.case.project(), case.project())
            self.assertTrue(pf.generate(seed).project()["board"]["design_settings"]["drc_exclusions"])

    def test_filled(self):
        zone = ('(zone (net 1) (net_name "A") (layer "F.Cu") (uuid "z") %s(fill (thermal_gap 0.5))'
                ' (polygon (pts (xy 0 0) (xy 1 0) (xy 1 1))))')
        plain, keepout = mm.filled(case_of(zone % "", zone % "(keepout (tracks allowed)) ")).items
        node = mm.parse(plain)
        self.assertEqual(mm.first(node, "fill")[1], "yes")
        self.assertEqual(mm.first(node, "filled_polygon")[1:], [["layer", '"F.Cu"'], mm.first(mm.first(node, "polygon"), "pts")])
        self.assertEqual(keepout, zone % "(keepout (tracks allowed)) ")
        self.assertEqual(mm.filled(case_of(plain)).items, [plain])


class CompareTests(unittest.TestCase):
    def diff(self, before, after, change=None):
        return mm.compare(report(*before), report(*after), change or mm.Change(None))

    def test_same(self):
        f = finding()
        self.assertEqual(self.diff([f], [f]), ([], 0))
        swapped = finding(items=(("v1", "B"), ("s1", "A")))
        self.assertEqual(self.diff([f], [swapped]), ([], 0))

    def test_shuffle_selects_another_edge_of_the_same_silk_item(self):
        def hit(edge, silk="s", required=0.2):
            return finding("silk_edge_clearance", items=((edge, ""), (silk, "")), required=required)
        change = mm.Change(None, reordered=True)
        self.assertEqual(self.diff([hit("e")], [hit("f")], change), ([], 1))
        self.assertTrue(self.diff([hit("e")], [hit("f")])[0])
        for after in ([], [hit("f", "t")], [hit("f", required=0.1)], [hit("f"), hit("f")]):
            self.assertTrue(self.diff([hit("e")], after, change)[0])

    def test_overlapping_mask_openings_have_more_than_one_contact(self):
        a = finding("solder_mask_bridge", actual=0, gap=-0.05)
        b = dict(a, pos=[-2, 2])
        for place in (mm.Placement(mirror=True), mm.Placement(quarters=1)):
            change = mm.Change(None, place)
            self.assertEqual(self.diff([a], [b], change), ([], 1))
            self.assertTrue(self.diff([a], [dict(b, gap=-0.06)], change)[0])
            self.assertTrue(self.diff([dict(a, gap=0.05)], [dict(b, gap=0.05)], change)[0])
        self.assertTrue(self.diff([a], [b])[0])

    def test_each_part_of_a_finding_counts(self):
        for other in (finding("shorting_items"), finding(actual=0.10001), finding(required=0.21), finding(gap=0.05),
                      finding(rule="r"), finding(layer="B.Cu"), finding(pos=(1.0, 2.00001)),
                      finding(items=(("s1", "A"), ("v1", "A"))), finding(items=(("s1", "A"), ("v2", "B")))):
            self.assertTrue(self.diff([finding()], [other])[0], other)
        self.assertTrue(self.diff([finding()], [])[0])
        self.assertTrue(self.diff([], [finding()])[0])
        self.assertTrue(self.diff([finding()], [finding(), finding()])[0])
        warning = dict(finding(), severity="warning")
        self.assertTrue(self.diff([finding()], [warning])[0])

    def test_rounding(self):
        self.assertEqual(self.diff([finding()], [finding(actual=0.100001, pos=(1.000001, 2.0))]), ([], 0))

    def test_the_place_moves_with_the_board(self):
        change = mm.Change(None, mm.Placement(1000000, 0, 1))
        self.assertEqual(self.diff([finding(pos=(1, 2))], [finding(pos=(3, -1))], change), ([], 0))
        self.assertTrue(self.diff([finding(pos=(1, 2))], [finding(pos=(1, 2))], change)[0])

    def test_creepage_has_the_nets_only(self):
        a = finding("creepage", (("s1", "A"), ("v1", "B")), layer="F.Cu")
        b = finding("creepage", (("s7", "A"), ("v7", "B")), layer="B.Cu", pos=(9, 9))
        self.assertEqual(self.diff([a], [b]), ([], 0))
        self.assertTrue(self.diff([a], [finding("creepage", (("s7", "A"), ("v7", "C")))])[0])

    def mirrored(self, after, angle=30, typ="clearance", mirror=True, **more):
        pad = '(pad "1" smd rect (at 0 0 %s) (size 1 1) (uuid "p"))' % angle
        items = (("p", "A"), ("v1", "B"))
        return self.diff([finding(typ, items, pos=(0, 0))], [finding(typ, items, pos=after, **more)],
                         mm.Change(case_of(via(0, 0), pad_fp(pad)), mm.Placement(mirror=mirror)))

    def test_mirror_along_an_edge(self):
        x, y = math.cos(math.radians(30)), -math.sin(math.radians(30))
        self.assertEqual(self.mirrored((round(x, 6), round(y, 6))), ([], 1))
        self.assertEqual(self.mirrored((round(-y, 6), round(x, 6))), ([], 1))     # the other edge
        self.assertTrue(self.mirrored((round(x, 6), round(-y, 6)))[0])            # no edge has this direction
        self.assertTrue(self.mirrored((1, 0))[0])
        self.assertEqual(self.mirrored((1, 0), ""), ([], 1))
        self.assertTrue(self.mirrored((1, 0), "", mirror=False)[0])
        self.assertTrue(self.mirrored((1, 0), "", "hole_clearance")[0])
        self.assertTrue(self.mirrored((1, 0), "", actual=0.11)[0])

    def arcs(self, before, after, place=None):
        arc = '(arc (start 0 0) (mid 1 1) (end 2 0) (width 0.2) (layer "F.Cu") (net 1) (uuid "%s"))'
        pad = ('(pad "1" smd custom (at 0 0) (size 1 1) (primitives (gr_arc (start 0 0) (mid 1 1) (end 2 0) (width 0)))'
               ' (uuid "p"))')
        return self.diff(before, after, mm.Change(case_of(arc % "a1", arc % "a2", segment(0, 0, 1, 0), pad_fp(pad)), place))

    def test_a_small_change_of_an_arc(self):
        moved = mm.Placement()
        for arc in ("a1", "p"):
            f = lambda **k: finding(items=((arc, "A"), ("s1", "B")), **k)
            self.assertEqual(self.arcs([f()], [f(actual=0.1002, pos=(5, 5))], moved), ([], 1))
            self.assertTrue(self.arcs([f()], [f(actual=0.1006)], moved)[0])
            self.assertTrue(self.arcs([f()], [f(required=0.2002)], moved)[0])
            self.assertTrue(self.arcs([f()], [f(actual=0.1002)])[0])                         # the board did not move
            self.assertTrue(self.arcs([f()], [], moved)[0])
            for near in (f(actual=0.000005), f(actual=0.1998)):
                self.assertEqual(self.arcs([near], [], moved), ([], 1))
                self.assertEqual(self.arcs([], [near], moved), ([], 1))
                self.assertTrue(self.arcs([near], [])[0])
        line = lambda **k: finding(items=(("s1", "A"), ("v1", "B")), **k)
        self.assertTrue(self.arcs([line()], [line(actual=0.1002)], moved)[0])                # no arc
        self.assertTrue(self.arcs([line(actual=0.000005)], [], moved)[0])

    def test_two_arcs_have_many_nearest_points(self):
        f = lambda **k: finding(items=(("a1", "A"), ("a2", "B")), **k)
        self.assertEqual(self.arcs([f()], [f(pos=(5, 5))]), ([], 1))
        self.assertTrue(self.arcs([f()], [f(pos=(5, 5), actual=0.10001)])[0])
        one = lambda **k: finding(items=(("a1", "A"), ("s1", "B")), **k)
        self.assertTrue(self.arcs([one()], [one(pos=(5, 5))])[0])

    PIECES = mm.Change(None, pieces={"n1": "s1"})
    NEW = (("n1", "A"), ("v1", "B"))

    def test_a_piece_counts_as_its_track(self):
        self.assertEqual(self.diff([finding()], [finding(items=self.NEW, pos=(7, 7))], self.PIECES), ([], 0))
        self.assertEqual(self.diff([finding()], [finding(items=self.NEW, actual=0.15), finding()], self.PIECES), ([], 1))
        # The worst of the two must be the finding of the track.
        self.assertTrue(self.diff([finding()], [finding(items=self.NEW, actual=0.05), finding()], self.PIECES)[0])
        self.assertTrue(self.diff([finding()], [], self.PIECES)[0])
        self.assertTrue(self.diff([], [finding(items=self.NEW)], self.PIECES)[0])
        # The finding of another track has no such freedom.
        other = finding(items=(("s2", "A"), ("v1", "B")))
        self.assertTrue(self.diff([other], [other, other], self.PIECES)[0])
        self.assertTrue(self.diff([other], [dict(other, pos=[5, 5])], self.PIECES)[0])

    def test_a_short_of_the_track_and_a_clearance_of_a_piece(self):
        short = finding("shorting_items", actual=0)
        self.assertEqual(self.diff([short], [short, finding(items=self.NEW)], self.PIECES), ([], 1))
        self.assertTrue(self.diff([short], [finding(items=self.NEW)], self.PIECES)[0])       # the short is gone
        self.assertTrue(self.diff([finding()], [finding(), finding("shorting_items", self.NEW, 0)], self.PIECES)[0])
        away = finding("clearance", (("n1", "A"), ("v2", "B")))
        self.assertTrue(self.diff([short], [short, away], self.PIECES)[0])                   # another pair

    def test_edge_findings_of_the_pieces(self):
        edge = lambda track, line, actual, layer="F.Cu": finding(mm.EDGE, ((track, "A"), (line, "")), actual, layer=layer)
        whole = edge("s1", "e1", 0.1)
        self.assertEqual(self.diff([whole], [whole, edge("n1", "e2", 0.15)], self.PIECES), ([], 1))
        self.assertTrue(self.diff([whole], [whole, edge("n1", "e2", 0.05)], self.PIECES)[0])
        self.assertTrue(self.diff([whole], [whole, edge("n1", "e2", 0.15, "B.Cu")], self.PIECES)[0])
        self.assertTrue(self.diff([whole], [edge("n1", "e2", 0.15)], self.PIECES)[0])

    def test_length_and_angle_change_with_a_cut(self):
        length = finding("track_segment_length", (("s1", "A"),))
        self.assertEqual(self.diff([length], [finding("track_angle", self.NEW)], self.PIECES), ([], 2))
        self.assertTrue(self.diff([length], [])[0])                                          # not a cut
        other = finding("track_segment_length", (("s2", "A"),))
        self.assertTrue(self.diff([other], [], self.PIECES)[0])


class RunTests(Tmp):
    def run_tool(self, *args, runner):
        out = io.StringIO()
        with redirect_stdout(out), redirect_stderr(io.StringIO()):
            rc = mm.main(list(args), runner)
        return rc, out.getvalue()

    def test_clean_run(self):
        fake = Fake(lambda text: report())
        path = os.path.join(self.tmp, "s.json")
        rc, out = self.run_tool("run", "--hyperdrc", "hd", "--seeds", "0:4", "--jobs", "2", "--json", path, "--out", self.tmp, runner=fake)
        self.assertEqual(rc, 0, out)
        with open(path, encoding="utf-8") as f:
            s = json.load(f)
        self.assertEqual((s["seeds"], s["failures"], s["not_run"]), (4, [], []))
        for name in mm.TRANSFORMS:
            self.assertIn("| %s |" % name, out)
        self.assertTrue(all("--all-track-errors" in c for c in fake.calls))
        self.assertTrue(any("--keep-nets" in c for c in fake.calls) and not all("--keep-nets" in c for c in fake.calls))

    def test_a_difference_fails_and_the_board_is_made_smaller(self):
        # A checker whose finding depends on which via is the last in the file.
        def make(text):
            vias = re.findall(r'\(via .*?\(uuid "([^"]+)"\)\)', text)
            return report(finding("drill_out_of_range", ((vias[-1], "A"),)) if vias else finding())
        rc, out = self.run_tool("run", "--hyperdrc", "hd", "--seeds", "0:3", "--transform", "shuffle", "--out", self.tmp, runner=Fake(make))
        self.assertEqual(rc, 1)
        self.assertIn("shuffle: drill_out_of_range: ", out)
        folder = os.path.join(self.tmp, sorted(d for d in os.listdir(self.tmp) if d.startswith("seed-"))[0])
        self.assertEqual(sorted(os.listdir(folder)), ["after", "before", "result.json"])
        with open(os.path.join(folder, "result.json"), encoding="utf-8") as f:
            res = json.load(f)
        self.assertEqual(res["small"]["status"], "differs")
        self.assertLess(res["all"]["items"][0], res["all"]["items"][1])

    def test_errors_fail(self):
        for fake, why in ((Fake(lambda t: None), "hyperdrc exit 0: boom"),
                          (Fake(lambda t: report(), rc=1), "hyperdrc exit 1"),
                          (Fake(lambda t: report(), rc=3), "not fully checked: a note"),
                          (Fake(lambda t: report(complete=False)), "not fully checked"),
                          (Fake(lambda t: report(custom_rules={"complete": False})), "not fully checked"),
                          (Fake(lambda t: report(stats={"zones_not_checked": 1})), "not fully checked")):
            rc, out = self.run_tool("run", "--hyperdrc", "hd", "--seeds", "0", "--out", self.tmp, "--no-shrink", runner=fake)
            self.assertEqual(rc, 1)
            self.assertIn(why, out)

    def test_an_error_after_the_change(self):
        n = [0]

        def make(text):
            n[0] += 1
            return report() if n[0] == 1 else None
        rows = mm.run_seed(0, ["move"], "hd", self.tmp, False, Fake(make))
        self.assertEqual([r["status"] for r in rows], ["error"])
        self.assertTrue(os.path.exists(os.path.join(self.tmp, "seed-0-move", "after")))

    def test_an_unknown_item_is_an_error_not_a_pass(self):
        with mock.patch.object(mm, "generate", lambda seed: case_of(segment(0, 0, 1, 0), '(target (uuid "d"))')):
            rows = mm.run_seed(0, ["move"], "hd", self.tmp, False, Fake(lambda t: report()))
        self.assertEqual((rows[0]["status"], rows[0]["error"]), ("error", "unknown item: target"))

    def test_a_transformation_that_never_ran_fails(self):
        with mock.patch.object(mm, "generate", lambda seed: case_of(via(0, 0))):
            rc, out = self.run_tool("run", "--hyperdrc", "hd", "--seeds", "0:2", "--transform", "cut", "--out", self.tmp,
                                    runner=Fake(lambda t: report()))
        self.assertEqual(rc, 1)
        self.assertIn("cut ran on no board", out)

    def test_gen(self):
        rc, out = self.run_tool("gen", "5", "--transform", "mirror", "--out", self.tmp, runner=None)
        self.assertEqual(rc, 0)
        self.assertEqual(len([p for p in out.split() if os.path.exists(p)]), 2)
        with mock.patch.object(mm, "generate", lambda seed: case_of(via(0, 0))):
            self.assertEqual(self.run_tool("gen", "5", "--transform", "cut", "--out", self.tmp, runner=None)[0], 1)

    def test_parity(self):
        args = ("parity", "--hyperdrc", "hd", "--seeds", "0:2", "--transform", "turn")
        with mock.patch.object(mm.bench, "find_kicad_cli", lambda: "kicad-cli"):
            for status, want in (("ok", 0), ("mismatch", 1)):
                with mock.patch.object(pf, "check_board", lambda *a: {"status": status, "signature": [["x"]]}):
                    rc, out = self.run_tool(*args, runner=None)
                self.assertEqual(rc, want)
                self.assertIn("2 changed boards checked with KiCad, %d differ" % (2 * want), out)
        with mock.patch.object(mm.bench, "find_kicad_cli", lambda: None), self.assertRaises(SystemExit):
            self.run_tool(*args, runner=None)


# ---------------------------------------------------------------------------------------------
# Planted faults

def each_item(text, change):
    """The board's text after change(node) on each top-level item; None deletes the item."""
    board = mm.parse(text)
    out = [n if not isinstance(n, list) else change(n) for n in board]
    return mm.dump([n for n in out if n is not None])


def coarse_grid(text):
    """Reads places in steps of 10 um."""
    def fix(node):
        if node[0] in ("segment", "via"):
            for p in mm.children(node, "start") + mm.children(node, "end") + mm.children(node, "at"):
                p[1:3] = [pf.mm(round(mm.nm(v) / 10000) * 10000) for v in p[1:3]]
        return node
    return each_item(text, fix)


def no_quarter_turn(text):
    """Forgets to exchange the width and the height of a pad at 90 degrees."""
    def fix(node):
        for pad in mm.children(node, "pad"):
            at = mm.first(pad, "at")
            if len(at) > 3 and float(at[3]) == 90:
                at[3] = "0"
        return node
    return each_item(text, fix)


def left_tracks_lost(text):
    """Loses each track that goes to the left."""
    return each_item(text, lambda n: None if n[0] == "segment" and float(mm.first(n, "end")[1]) < float(mm.first(n, "start")[1]) else n)


def lost(text, head, which):
    """Loses one item: the first or the last of its kind in the file."""
    board = mm.parse(text)
    found = mm.children(board, head)
    if found:
        gone = found[which]
        board = [n for n in board if n is not gone]
    return mm.dump(board)


def joined_track_lost(text):
    """Loses a track that starts where the track before it ends."""
    ends = [None]

    def fix(node):
        if node[0] != "segment":
            return node
        start, before = mm.point(mm.first(node, "start")), ends[0]
        ends[0] = mm.point(mm.first(node, "end"))
        return None if start == before else node
    return each_item(text, fix)


FAULTS = {"move": coarse_grid, "turn": no_quarter_turn, "mirror": left_tracks_lost,
          "order": lambda t: lost(t, "footprint", -1), "shuffle": lambda t: lost(t, "segment", 0),
          "cut": joined_track_lost, "cut-nets": joined_track_lost}


@unittest.skipUnless(HD_BIN, "HD_BIN not set")
class PlantedFaultTests(Tmp):
    def test_ties_in_the_original_boards(self):
        # A change of graph order selected another face of a zero-length path (66).
        # The position of the witness used to select the rule for a barred track (122).
        # The other seeds exercise KiCad's last arc/segment candidate after a move.
        for seed, name in [(66, "shuffle"), (122, "turn"), (122, "mirror"),
                           (12, "move"), (18, "move"), (46, "move"), (49, "move")]:
            with self.subTest(seed=seed, transform=name):
                case = mm.generate(seed, arc_margin=0)
                row = mm.try_change(case, name, self.tmp, HD_BIN)
                self.assertEqual(row["status"], "ok", row)

    def faulty(self, damage):
        def runner(cmd, **more):
            board = cmd[cmd.index("--input") + 1]
            with open(board, encoding="utf-8") as f:
                text = f.read()
            with open(board, "w", encoding="utf-8") as f:
                f.write(damage(text))
            return subprocess.run(cmd, **more)
        return runner

    def test_each_transformation_finds_its_fault(self):
        self.assertEqual(set(FAULTS), set(mm.TRANSFORMS))
        for name, damage in FAULTS.items():
            with self.subTest(transform=name):
                found = None
                for seed in range(30):
                    row = mm.run_seed(seed, [name], HD_BIN, self.tmp, False, self.faulty(damage))[0]
                    self.assertNotEqual(row["status"], "error", row.get("error"))
                    if row["status"] == "differs":
                        found = seed
                        break
                self.assertIsNotNone(found, "the planted fault was not found")
                # The damage is the cause: the board passes when it is only read and written again.
                row = mm.run_seed(found, [name], HD_BIN, self.tmp, False, self.faulty(lambda t: mm.dump(mm.parse(t))))[0]
                self.assertEqual(row["status"], "ok", row)

    def test_the_command_fails_and_keeps_a_small_board(self):
        with redirect_stdout(io.StringIO()) as out:
            rc = mm.main(["run", "--hyperdrc", HD_BIN, "--seeds", "0:6", "--transform", "mirror", "--out", self.tmp],
                         self.faulty(left_tracks_lost))
        self.assertEqual(rc, 1, out.getvalue())
        self.assertTrue([d for d in os.listdir(self.tmp) if d.endswith("-mirror")])

    def test_unrelated_circle_does_not_hide_missing_via_dangling(self):
        for label, extra in [
            ("remote_silkscreen_circle",
             '(gr_circle (center 80 80) (end 81 80) (stroke (width 0.05) (type solid)) (fill no) (layer "F.SilkS") (uuid "%s"))'),
            ("remote_copper_circle",
             '(gr_circle (center 80 80) (end 81 80) (stroke (width 0.05) (type solid)) (fill no) (layer "F.Cu") (uuid "%s"))'),
            ("colocated_silkscreen_circle",
             '(gr_circle (center 10 10) (end 10.3 10) (stroke (width 0.05) (type solid)) (fill no) (layer "F.SilkS") (uuid "%s"))'),
        ]:
            with self.subTest(label):
                case = pf.Case(888, 0)
                case.net("V")
                case.add('(gr_rect (start 0 0) (end 100 100) (stroke (width 0.05) (type solid)) (fill no) (layer "Edge.Cuts") (uuid "%s"))' % case.uuid())
                case.add('(via (at 10 10) (size 0.6) (drill 0.3) (layers "F.Cu" "B.Cu") (net 1) (uuid "%s"))' % case.uuid())
                case.add(extra % case.uuid())
                change = mm.transform(case, "move")
                before = mm.check(case, os.path.join(self.tmp, label + "_a"), HD_BIN, False)
                after = mm.check(change.case, os.path.join(self.tmp, label + "_b"), HD_BIN, False)
                self.assertEqual(mm.compare(before, after, change)[0], [])
                after["violations"] = [v for v in after["violations"] if v["type"] != "via_dangling"]
                diffs, expected = mm.compare(before, after, change)
                self.assertEqual(len(diffs), 1)
                self.assertEqual(diffs[0]["type"], "via_dangling")
                self.assertEqual(expected, 0)

    def test_grazing_copper_arc_allows_via_dangling_tolerance(self):
        self.assertFalse(mm.via_near_copper_arc(set(), None))
        case = pf.Case(889, 0)
        case.net("V")
        via_u = case.uuid()
        case.add('(via (at 78 45) (size 0.8) (drill 0.25) (layers "F.Cu" "B.Cu") (net 1) (uuid "%s"))' % via_u)
        case.add('(arc (start 75.27692 45) (mid 76.413462 45.568271) (end 77.550005 45) (width 0.1) (layer "B.Cu") (net 1) (uuid "%s"))' % case.uuid())
        self.assertTrue(mm.via_near_copper_arc({via_u}, case))

        # Blind via on F.Cu..In1.Cu does not match a B.Cu arc or distant items.
        blind = pf.Case(890, 0)
        blind.net("V")
        bv = blind.uuid()
        blind.add('(via blind (at 10 10) (drill 0.25) (layers "F.Cu" "In1.Cu") (padstack (layer "F.Cu" (size 0.6))) (net 1) (uuid "%s"))' % bv)
        blind.add('(gr_arc (start 10.35 9) (mid 10.35 10) (end 10.35 11) (stroke (width 0.1)) (layer "B.Cu") (uuid "%s"))' % blind.uuid())
        self.assertFalse(mm.via_near_copper_arc({bv}, blind))

        # Filled copper circle, cubic Bezier, footprint fp_arc, and pad arc primitive grazing the via.
        for extra in [
            '(gr_circle (center 11.35 10) (end 10.35 10) (stroke (width 0.1)) (fill solid) (layer "F.Cu") (uuid "%s"))',
            '(gr_curve (pts (xy 10.35 8) (xy 10.35 9) (xy 10.35 11) (xy 10.35 12)) (stroke (width 0.1)) (layer "In1.Cu") (uuid "%s"))',
            '(footprint "L:A" (layer "F.Cu") (at 10 10 0) (fp_arc (start 0.35 -1) (mid 0.35 0) (end 0.35 1) (stroke (width 0.1)) (layer "F.Cu") (uuid "%s")))',
            '(footprint "L:B" (layer "F.Cu") (at 10 10 0) (pad "1" smd custom (at 0 0 0) (size 0.1 0.1) (layers "*.Cu") (primitives (gr_arc (start 0.35 -1) (mid 0.35 0) (end 0.35 1) (width 0.1))) (uuid "%s")))',
        ]:
            c = pf.Case(891, 0)
            c.net("V")
            u = c.uuid()
            c.add('(via blind (at 10 10) (size 0.6) (drill 0.25) (layers "F.Cu" "In1.Cu") (net 1) (uuid "%s"))' % u)
            c.add(extra % c.uuid())
            self.assertTrue(mm.via_near_copper_arc({u}, c), extra[:20])
        self.assertAlmostEqual(mm._point_to_segment_mm(1.0, 1.0, (1.0, 1.0), (1.0, 1.0)), 0.0)
        self.assertAlmostEqual(mm._point_to_arc_mm(0.0, 1.0, (0.0, 0.0), (1.0, 0.0), (2.0, 0.0)), 1.0)
        self.assertAlmostEqual(mm._point_to_arc_mm(0.0, 1.0, (0.0, 0.0), (0.0, -1.0), (1.0, 0.0)), math.hypot(0.0, 1.0))

    def test_via_padstack_diameter_uses_common_copper_layer(self):
        # A via with 0.6 mm on F.Cu and 1.2 mm on B.Cu must not use B.Cu's 1.2 mm diameter
        # to allow a missing via_dangling against an F.Cu arc 0.3 mm outside the F.Cu pad.
        for diam, x, want_near in [(0.6, 10.65, False), (1.2, 10.65, False), (1.2, 10.35, True)]:
            with self.subTest(diam=diam, x=x):
                case = pf.Case(888, 0)
                case.net("V")
                case.add('(gr_rect (start 0 0) (end 100 100) (stroke (width 0.05) (type solid)) (fill no) (layer "Edge.Cuts") (uuid "%s"))' % case.uuid())
                u = case.uuid()
                case.add('(via (at 10 10) (size 0.6) (drill 0.3) (padstack (mode custom) (layer "B.Cu" (size %g))) (layers "F.Cu" "B.Cu") (net 1) (uuid "%s"))' % (diam, u))
                case.add('(segment (start 10 10) (end 8 10) (width 0.1) (layer "B.Cu") (net 1) (uuid "%s"))' % case.uuid())
                case.add('(arc (start %.3f 9) (mid %.3f 10) (end %.3f 11) (width 0.1) (layer "F.Cu") (net 1) (uuid "%s"))' % (x + 1, x, x + 1, case.uuid()))
                change = mm.transform(case, "move")
                self.assertEqual(mm.via_near_copper_arc({u}, change.case), want_near)
                if not want_near:
                    before = mm.check(case, os.path.join(self.tmp, "l_%g_%g_a" % (diam, x)), HD_BIN, False)
                    after = mm.check(change.case, os.path.join(self.tmp, "l_%g_%g_b" % (diam, x)), HD_BIN, False)
                    self.assertEqual(mm.compare(before, after, change)[0], [])
                    after["violations"] = [v for v in after["violations"] if v["type"] != "via_dangling"]
                    diffs, expected = mm.compare(before, after, change)
                    self.assertEqual((len(diffs), expected), (1, 0))

    def test_via_padstack_inner_fallback_and_size_order(self):
        # Covers KiCad read_via_stack() semantics:
        # 1) "Inner" layer name in front_inner_back maps to In1.Cu..In30.Cu.
        # 2) Omitted B.Cu in front_inner_back inherits the grouped inner size.
        # 3) Later (size ...) after (padstack (mode custom) (layer "F.Cu" ...)) overwrites F.Cu.
        specs = [
            ("inner",
             '(via (at 10 10) (size 0.6) (drill 0.3) (padstack (mode front_inner_back) (layer "Inner" (size 0.4)) (layer "B.Cu" (size 0.6))) (layers "F.Cu" "B.Cu") (net 1) (uuid "%s"))',
             "B.Cu", "In2.Cu"),
            ("fallback",
             '(via (at 10 10) (size 0.6) (drill 0.3) (padstack (mode front_inner_back) (layer "In1.Cu" (size 0.4))) (layers "F.Cu" "B.Cu") (net 1) (uuid "%s"))',
             "F.Cu", "B.Cu"),
            ("order",
             '(via (at 10 10) (padstack (mode custom) (layer "F.Cu" (size 0.6))) (size 0.4) (drill 0.3) (layers "F.Cu" "B.Cu") (net 1) (uuid "%s"))',
             "B.Cu", "F.Cu"),
        ]
        for label, via_tpl, seg_layer, arc_layer in specs:
            for x, want_near in [(10.35, False), (10.25, True), (10.249, False)]:
                with self.subTest(label=label, x=x):
                    case = pf.Case(888, 2)
                    case.net("V")
                    case.add('(gr_rect (start 0 0) (end 100 100) (stroke (width 0.05) (type solid)) (fill no) (layer "Edge.Cuts") (uuid "%s"))' % case.uuid())
                    u = case.uuid()
                    case.add(via_tpl % u)
                    case.add('(segment (start 10 10) (end 8 10) (width 0.1) (layer "%s") (net 1) (uuid "%s"))' % (seg_layer, case.uuid()))
                    case.add('(arc (start %.3f 9) (mid %.3f 10) (end %.3f 11) (width 0.1) (layer "%s") (net 1) (uuid "%s"))' % (x + 1, x, x + 1, arc_layer, case.uuid()))
                    change = mm.transform(case, "move")
                    self.assertEqual(mm.via_near_copper_arc({u}, change.case), want_near)
                    if x == 10.35:
                        before = mm.check(case, os.path.join(self.tmp, "%s_%g_a" % (label, x)), HD_BIN, False)
                        after = mm.check(change.case, os.path.join(self.tmp, "%s_%g_b" % (label, x)), HD_BIN, False)
                        self.assertEqual(mm.compare(before, after, change)[0], [])
                        after["violations"] = [v for v in after["violations"] if v["type"] != "via_dangling"]
                        diffs, expected = mm.compare(before, after, change)
                        self.assertEqual((len(diffs), expected), (1, 0))
        # Unknown padstack mode falls back safely to F.Cu size; pre-mode layer writes F.Cu.
        self.assertEqual(mm._via_layer_radii(mm.parse('(via (size 0.6) (padstack (mode unknown) (layer "B.Cu" (size 1.2))))')), (0.3, {}))
        self.assertEqual(mm._via_layer_radii(mm.parse('(via (size 0.6) (padstack (layer "In1.Cu" (size 0.8)) (mode custom) (layer "In2.Cu" (size 1.0))))')), (0.4, {0: 0.4, 2: 0.5}))
        self.assertEqual(mm._via_layer_radii(mm.parse('(via (size 0.6) (padstack (mode front_inner_back) (layer "In2.Cu" (size 0.8)) (layer "F.SilkS" (size 2.0))))'))[1][31], 0.4)

    def test_via_repeated_layers_late_type_and_remove_unused_layers(self):
        # 1) Repeated (layers ...): last field wins (F.Cu..In1.Cu excludes In2.Cu).
        # 2) Late via type: (layers "F.Cu" "In1.Cu") before `blind` stays through-hole (F.Cu..B.Cu).
        # 3) remove_unused_layers: inner layer uses bare drill/2 (0.15 mm), not nominal pad (0.30 mm).
        specs = [
            ("repeat", "blind", '(layers "F.Cu" "In2.Cu") (layers "F.Cu" "In1.Cu")', [(10.35, False), (10.349, False)]),
            ("late", "", '(layers "F.Cu" "In1.Cu") blind', [(10.35, True), (10.349, False)]),
            ("unused", "", '(layers "F.Cu" "B.Cu") (remove_unused_layers yes)', [(10.35, False), (10.349, False), (10.20, True), (10.199, False)]),
            ("keep_ends", "", '(layers "F.Cu" "B.Cu") (remove_unused_layers yes) (keep_end_layers yes)', [(10.35, False), (10.20, True)]),
            ("start_end", "", '(layers "F.Cu" "B.Cu") (start_end_only yes)', [(10.35, False), (10.20, True)]),
        ]
        for label, word, layers, checks in specs:
            for x, want_near in checks:
                with self.subTest(label=label, x=x):
                    case = pf.Case(888, 2)
                    case.net("V")
                    case.add('(gr_rect (start 0 0) (end 100 100) (stroke (width 0.05) (type solid)) (fill no) (layer "Edge.Cuts") (uuid "%s"))' % case.uuid())
                    u = case.uuid()
                    case.add('(via %s (at 10 10) (size 0.6) (drill 0.3) %s (net 1) (uuid "%s"))' % (word, layers, u))
                    case.add('(segment (start 10 10) (end 8 10) (width 0.1) (layer "F.Cu") (net 1) (uuid "%s"))' % case.uuid())
                    case.add('(arc (start %.3f 9) (mid %.3f 10) (end %.3f 11) (width 0.1) (layer "In2.Cu") (net 1) (uuid "%s"))' % (x + 1, x, x + 1, case.uuid()))
                    change = mm.transform(case, "move")
                    self.assertEqual(mm.via_near_copper_arc({u}, change.case), want_near)
                    if label in ("repeat", "unused") and x == 10.35:
                        before = mm.check(case, os.path.join(self.tmp, "%s_%g_a" % (label, x)), HD_BIN, False)
                        after = mm.check(change.case, os.path.join(self.tmp, "%s_%g_b" % (label, x)), HD_BIN, False)
                        self.assertEqual(mm.compare(before, after, change)[0], [])
                        after["violations"] = [v for v in after["violations"] if v["type"] != "via_dangling"]
                        diffs, expected = mm.compare(before, after, change)
                        self.assertEqual((len(diffs), expected), (1, 0))


if __name__ == "__main__":
    unittest.main()
