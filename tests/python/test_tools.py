#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 Lee Farrand
"""Tests for tools/bench.py. Set HD_BIN to include the end-to-end cases.
The short-limit test also needs KiCad. Other tests use a fake KiCad runner."""
import io
import itertools
import json
import os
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
    def test_tokens_and_parse(self):
        self.assertEqual(list(bench.tokens('(a "b \\" c" d)')), ["(", "a", ("str", 'b " c'), "d", ")"])
        self.assertEqual(bench.parse_sexpr('(a (b "c") d)'), ["a", ["b", "c"], "d"])
        with self.assertRaises(ValueError):
            bench.parse_sexpr("(a))")
        with self.assertRaises(ValueError):
            bench.parse_sexpr("(a) (b)")
        with self.assertRaises(ValueError):
            bench.parse_sexpr("(a")

    def test_checked_uuids(self):
        self.assertEqual(bench.checked_uuids(BOARD), {"t1", "t2", "a1", "v1", "e1", "pad", "fp"})
        self.assertEqual(bench.checked_uuids('(kicad_pcb x (segment (start 0 0)) (gr_line (layer)))'), set())
        self.assertEqual(bench.checked_uuids('(kicad_pcb (via (tstamp "old")))'), {"old"})
        # empty lists, stray atoms, nested lists inside skipped and kept items, odd strings
        text = '(kicad_pcb () stray (zone (a (b "c)"))) (via blind (at 1 2) (net "x\\"y") (uuid "v2")) (gr_rect (uuid "r")))'
        self.assertEqual(bench.checked_uuids(text), {"v2"})
        # footprints: pads and outline graphics count, the rest doesn't; stray ")" is ignored
        fp = ('(kicad_pcb (footprint "R" (uuid "f") (property "Reference" "R1" (uuid "p0"))'
              ' (pad "1" smd rect (uuid "p1")) (fp_line (layer "Edge.Cuts") (uuid "e2"))'
              ' (fp_line (layer "F.SilkS") (uuid "s")) (fp_arc (uuid "nolayer")) (pad "2" (tstamp "p2")))) )')
        self.assertEqual(bench.checked_uuids(fp), {"f", "p1", "e2", "p2"})
        self.assertEqual(list(bench.tokens('"open')), [("str", "open")])
        # KiCad 9 wrote some teardrop values without their "(". A text that says the same is a text.
        broken = '(kicad_pcb (footprint "R" (pad "1" smd rect (teardrops (curved_edges no)filter_ratio 0.9) (enabled yes)) (uuid "p1"))) (via (uuid "v")))'
        self.assertEqual(bench.checked_uuids(broken), {"p1", "v"})
        self.assertEqual(bench.parse_sexpr('(a (b)"filter_ratio" (c)max_width 1))'), ["a", ["b"], "filter_ratio", ["c"], ["max_width", "1"]])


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
            {"type": "silk_overlap", "items": [{"uuid": "t1"}]},                   # not a hyperdrc type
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
        self.assertEqual(scope, {"old", "f", "p"})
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
             "items": [{"uuid": "t1", "description": "Track [<no net>] on F.Cu"}, {"uuid": "p1", "description": "Pad"}]},
            {"type": "creepage", "severity": "error",                  # an unplated pad: no net, none named
             "description": "Creepage violation (rule 'hv' creepage 6.0000 mm; actual 0.0006 mm)",
             "items": [{"uuid": "t1", "description": "Track [HV2] on F.Cu"}, {"uuid": "p1", "description": "NPTH pad of P38"}]},
            {"type": "clearance", "items": [{"uuid": "t1"}]}]}
        scope = {"t1", "p1"}
        self.assertEqual(bench.kicad_creepage(kicad, scope), [
            (("HV", "LV"), "hv", 4.8, "error"), (("HV2", "LV"), "hv", 1e-06, "error"), (("<no net>", "?"), "w", 3.0, "warning"),
            (("<no net>", "HV2"), "hv", 0.0006, "error")])
        # a creepage finding that can't be read is an error, not a finding left out
        unreadable = {"violations": [{"type": "creepage", "description": "Creepage violation", "items": [{"uuid": "t1"}]}]}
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
        # touching copper: ours is exactly 0, KiCad's some small number: matched by rule and nets
        kk, ok, _, _ = bench.creepage_keys([(("A", "B"), "r", 0.0315, None), (("A", "B"), "r", 2.0, None)],
                                           [(("A", "B"), "r", 0.0, None), (("A", "B"), "r", 2.0, None)])
        self.assertEqual((len(kk & ok), len(kk - ok), len(ok - kk)), (2, 0, 0))
        # only at exactly 0, only once each, and an exact match is used first
        kk, ok, _, _ = bench.creepage_keys([(("A", "B"), "r", 0.0315, None), (("A", "B"), "r", 0.5, None)],
                                           [(("A", "B"), "r", 0.0, None), (("A", "B"), "r", 0.002, None)])
        self.assertEqual((len(kk & ok), len(kk - ok), len(ok - kk)), (1, 1, 1))
        kk, ok, _, _ = bench.creepage_keys([(("A", "B"), "r", 0.0, None), (("A", "B"), "r", 0.3, None)],
                                           [(("A", "B"), "r", 0.0, None), (("A", "B"), "r", 0.0, None)])
        self.assertEqual((len(kk & ok), len(kk - ok), len(ok - kk)), (2, 0, 0))
        kk, ok, _, _ = bench.creepage_keys([(("A", "B"), "r", 0.3, None)], [(("A", "C"), "r", 0.0, None)])
        self.assertEqual((len(kk & ok), len(kk - ok), len(ok - kk)), (0, 1, 1))

    def test_compare_reports_creepage(self):
        kicad = {"violations": [{"type": "creepage", "severity": "error",
                                 "description": "Creepage violation (rule 'hv' creepage 6.0000 mm; actual 4.8000 mm)",
                                 "items": [{"uuid": "a", "description": "Track [HV]"}, {"uuid": "b", "description": "Track [LV]"}]}]}
        ours = {"violations": [{"type": "creepage", "rule": "hv", "actual": 4.8, "severity": "error",
                                "items": [{"uuid": "c", "net": "HV"}, {"uuid": "b", "net": "LV"}]}]}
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
                                          {"type": "via_dangling", "severity": "warning"}]}, f)
            self.assertEqual(check_kicad.counts({"violations": [{"type": "clearance", "severity": "error"}]}),
                             {"clearance/error": 1})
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
        # Only the outline checks read them: a clearance finding that names one is out of scope.
        s = bench.checked_uuids(self.BOARD)
        self.assertEqual(s, {"l1", "fp"})
        self.assertEqual(s.edge, {"c1", "t1", "d2", "d4", "p1", "u1"})
        self.assertTrue(s.covers("invalid_outline", ("c1", "l1")))
        self.assertFalse(s.covers("clearance", ("c1", "l1")))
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
                self.assertEqual(json.load(f)["board"]["design_settings"], {"rules": {"min_clearance": 1}, "drc_exclusions": want})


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
                {"type": "via_dangling", "severity": "warning", "items": [{"uuid": "v1"}]},
                {"type": "via_dangling", "severity": "error", "items": [{"uuid": "v1"}]},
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

    def test_ledger_is_the_complement_of_the_comparison(self):
        k = self.kicad()
        led = bench.ledger(k, self.SCOPE)
        self.assertEqual(led["by_type"], {
            "clearance": {"error": 1}, "hole_clearance": {"warning": 1}, "made_up_type": {"unknown": 1},
            "silk_overlap": {"warning": 1}, "unconnected_items": {"error": 2}, "unknown": {"error": 1},
            "via_dangling": {"warning": 1, "error": 1}})
        self.assertEqual(list(led["by_type"]), sorted(led["by_type"]))   # stable order
        self.assertEqual(led["total"], 9)
        self.assertEqual(led["floor_types"], [])
        compared = len(bench.kicad_findings(k, self.SCOPE))
        self.assertEqual(compared + led["total"], len(k["violations"]) + len(k["unconnected_items"]))
        self.assertEqual(bench.ledger({}, set()), {"total": 0, "by_type": {}, "floor_types": []})

    def test_ledger_marks_counts_at_kicads_limit(self):
        dangling = [{"type": "via_dangling", "severity": "warning", "items": [{"uuid": "v%d" % i}]}
                    for i in range(bench.KICAD_LIMIT)]
        # 498 unconnected items is under the extended limit; clearance counts every finding,
        # in scope or not, toward its limit of 499.
        unconnected = [{"type": "unconnected_items", "severity": "error", "items": []}] * 498
        clearance = [{"type": "clearance", "severity": "error", "items": [{"uuid": "t1"}, {"uuid": "t2"}]}] * 498
        clearance.append({"type": "clearance", "severity": "error", "items": [{"uuid": "t1"}, {"uuid": "out"}]})
        led = bench.ledger({"violations": dangling + clearance, "unconnected_items": unconnected}, self.SCOPE)
        self.assertEqual(led["floor_types"], ["clearance", "via_dangling"])
        self.assertEqual(led["by_type"]["clearance"], {"error": 1})
        self.assertEqual(led["by_type"]["unconnected_items"], {"error": 498})
        led = bench.ledger({"violations": dangling[:-1]}, self.SCOPE)
        self.assertEqual(led["floor_types"], [])

    def test_ledger_table(self):
        rows = [
            {"board": "a", "ledger": bench.ledger(self.kicad(), self.SCOPE)},
            {"board": "b", "ledger": {"total": 1300, "by_type": {"lib_footprint_issues": {"warning": 1100},
                                                                   "via_dangling": {"warning": 200}},
                                      "floor_types": ["via_dangling"]}},
            {"board": "c"},                                 # hyperdrc only: no ledger
            {"board": "d", "error": "failed"},
        ]
        t = bench.ledger_table(rows).splitlines()
        self.assertEqual(t[0], "| Family | KiCad types (count) | Total | Boards |")
        self.assertEqual(t[2], "| Library parity | `lib_footprint_issues` 1,100 | 1,100 | 1 |")
        self.assertEqual(t[3], "| Connectivity | `via_dangling` ≥202, `unconnected_items` 2 | ≥204 | 2 |")
        # families of equal total in name order; unknown types under Other
        self.assertEqual(t[4], "| Other | `clearance` 1, `hole_clearance` 1, `made_up_type` 1, `unknown` 1 | 4 | 1 |")
        self.assertEqual(t[5], "| Silkscreen | `silk_overlap` 1 | 1 | 1 |")
        self.assertEqual(len(t), 6)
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
        for i, name in enumerate(("t1", "t2", "v1", "a1", "silk", "e1"), 1):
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
                                {"type": "silk_overlap", "severity": "warning", "items": self.items("silk")}],
                 "unconnected_items": [{"type": "unconnected_items", "severity": "error", "items": []}]}
        row = bench.bench_board(self.board, "hd", self.out, "kicad-cli", ["-v"], self.fake_runner(ours, kicad))
        self.assertEqual(row["board"], "b")
        self.assertEqual(row["hyperdrc_counts"], {"clearance": 1})
        self.assertEqual(row["hyperdrc_timing"], {"total": 0.002, "parse": 0.001})
        self.assertEqual((row["compare"]["both"], row["compare"]["missed"], row["compare"]["extra"]), (1, 1, 0))
        self.assertEqual(row["ledger"]["by_type"], {"silk_overlap": {"warning": 1}, "unconnected_items": {"error": 1}})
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

    def test_kicad_report_requires_all_lists_and_the_right_board(self):
        path = os.path.join(self.out, "b.kicad.json")

        def read(report):
            with open(path, "w") as f:
                json.dump(report, f)
            return bench.read_report(path, kicad_board=self.board)

        valid = kicad_report(self.board)
        self.assertEqual(read(valid), valid)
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

    def test_uuid_case_in_board_and_reports(self):
        a, b = self.ids["t1"], self.ids["t2"]
        board = '(kicad_pcb (footprint "R" (uuid "%s") (pad "1" smd rect (uuid "%s"))))'
        scope = bench.checked_uuids(board % (a.upper(), b))
        self.assertEqual(scope, {a, b})
        # A time of KiCad 5 is the end of the id in KiCad's report.
        time = "00000000-0000-0000-0000-00005a3bc0d1"
        self.assertEqual(bench.checked_uuids('(kicad_pcb (via (tstamp 5A3BC0D1)) (via (uuid "ABC")))'), {time, "ABC"})
        self.assertEqual(bench.checked_uuids('(kicad_pcb (module M (tstamp 5A3BC0D1)))'), {time})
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
    def test_incomplete_arcs(self):
        with mock.patch.object(sys, "path", [os.path.join(ROOT, "tests", "kicad")] + sys.path):
            import make_boards
        edge, large = make_boards.incomplete_arcs()
        cases = [(edge, ["copper_edge_clearance"], "arc in an Edge.Cuts polygon"),
                 (large, ["shorting_items"], "large-radius arc"),
                 (make_boards.large_circle(), ["copper_edge_clearance"], "large-radius arc"),
                 (make_boards.outline_curve(), ["copper_edge_clearance"], "outline graphic 'gr_curve' skipped")]
        for kind in ("polygon", "graphic", "track", "pad"):
            finding = "shorting_items" if kind in ("track", "pad") else "copper_edge_clearance"
            cases.append((make_boards.full_circle_arc(kind), [finding] * (2 if kind == "polygon" else 1),
                          "full-circle arc"))
        for b, expected, note in cases:
            b.write(self.tmp)
            pcb = os.path.join(self.tmp, b.name + ".kicad_pcb")
            cli = bench.find_kicad_cli()
            if cli:
                report = os.path.join(self.out, "arc.kicad.json")
                bench.run_kicad(cli, pcb, report)
                ki = bench.read_report(report, kicad_board=pcb)
                found = [v for v in ki["violations"] if v["type"] in bench.TYPES]
                self.assertEqual([v["type"] for v in found], expected, b.name)
                if b is edge:
                    self.assertIn("actual 0.1992 mm", found[0]["description"])
            for extra, code in (([], 3), (["--min-track-width-um", "300"], 2)):
                result = subprocess.run([os.environ["HD_BIN"], "--input", pcb, "--report", "-", "-q"] + extra,
                                        capture_output=True, text=True)
                self.assertEqual(result.returncode, code, result.stderr)
                data = json.loads(result.stdout)
                self.assertIs(data["complete"], False)
                self.assertTrue(any(note in n for n in data["notes"]))
        # A gr_circle is supported even when a three-point full circle is not.
        circle = make_boards.full_circle_arc("circle")
        circle.write(self.tmp)
        row = bench.bench_board(os.path.join(self.tmp, circle.name + ".kicad_pcb"), os.environ["HD_BIN"], self.out)
        self.assertEqual(row["hyperdrc_counts"], {"copper_edge_clearance": 1})
        self.assertTrue(bench.read_report(os.path.join(self.out, circle.name + ".hyperdrc.json"))["complete"])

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
        self.assertEqual((c["both"], c["capped"], c["missed"], c["extra"], c["severity_diff"]),
                         (199, 31, 0, 0, 0))
        self.assertEqual(row["hyperdrc_counts"], {"shorting_items": 230})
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
                                                       "single_item_checks", "keepouts", "creepage", "sort", "write"})



class PrivateSummaryTests(unittest.TestCase):
    def test_only_numbers_leave_the_job(self):
        secret = "synthetic-rule-text"
        report = {"seconds": 0.015, "threads": 2, "complete": True,
                  "counts": {"creepage": 1},
                  "violations": [{"type": "creepage", "severity": "error", "items": [{"uuid": "a"}, {"uuid": "b"}]}],
                  "stats": {"pairs_tested": 17, "zones_not_checked": 0, "creepage_pairs": 0, "creepage_searches": 0},
                  "timing": {"creepage": 0.0},
                  "notes": [secret], "custom_rules": {"complete": True, "errors": [],
                                                     "rules": [{"name": secret, "status": "applied"}]}}
        counts = dict(both=3, missed=0, extra=0, severity_diff=0, capped=0, overlap=0, creepage_unchecked=4)

        def compare(*args, **kwargs):
            print(secret)
            print(secret, file=sys.stderr)
            return dict(compare=counts, hyperdrc_s=0.2, kicad_s=1.2, error=secret)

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
            self.assertIn("pairs tested 17", check("compare", 0))
            self.assertIn("1 applied", check("creepage", 0))
            with mock.patch.dict(report, custom_rules=None):
                self.assertIn("0 applied", check("creepage", 0))
            for rules in ({"complete": True, "rules": []}, {"complete": True, "rules": [], "errors": False},
                          {}, {"complete": True}, {"rules": []}, {"complete": True, "errors": [], "rules": [{"status": secret}]},
                          {"complete": True, "errors": [], "rules": [{"status": "not applied"}]}):
                with mock.patch.dict(report, custom_rules=rules):
                    self.assertIn("incomplete", check("creepage", 1))
            finding = report["violations"][0]
            for change in (dict(type=None), dict(type=secret), dict(severity=secret), dict(items=[]),
                           dict(items=[{"uuid": "a"}]), dict(items=None), dict(items=[{"uuid": "a"}, {}]),
                           dict(items=[{"uuid": ""}, {"uuid": "b"}])):
                with mock.patch.dict(finding, change):
                    self.assertIn("incomplete", check("creepage", 1))
            with mock.patch.dict(report["timing"], creepage=True):
                self.assertIn("check failed", check("creepage", 1))
            with mock.patch.dict(report, complete=False):
                self.assertIn("incomplete", check("compare", 1))
                self.assertIn("incomplete", check("creepage", 1))
            for key in ("items_not_checked", "parity_unchecked", "zones_not_checked"):
                with mock.patch.dict(report["stats"], {key: 1}):
                    self.assertIn("incomplete", check("compare", 1))
            for code, partial in ((0, {}), (2, None), (3, report), (0, report),
                                  (2, dict(report, counts={})), (0, {"complete": True})):
                with mock.patch.object(creepage_summary, "run", return_value=(code, partial, 1.0, 2.0)):
                    self.assertIn("incomplete", check("creepage", 1))
            with mock.patch.dict(report["stats"], creepage_pairs=None):
                self.assertIn("check failed", check("creepage", 1))
            with mock.patch.dict(report["timing"], creepage=-1):
                self.assertIn("check failed", check("creepage", 1))
            counts["both"] = secret
            self.assertIn("check failed", check("compare", 1))
            counts["both"] = 0
            report["seconds"] = secret
            self.assertIn("check failed", check("compare", 1))
            with mock.patch.object(bench, "bench_board", side_effect=RuntimeError(secret)):
                self.assertIn("check failed", check("compare", 1))


class CreepageSummaryTests(unittest.TestCase):
    REPORT = {"counts": {"creepage": 3, "clearance": 9}, "stats": {"creepage_pairs": 12, "creepage_searches": 20},
              "timing": {"creepage": 0.25}, "custom_rules": {"rules": [{"status": "applied"}, {"status": "not applied"},
                                                                        {"status": "not checked"}, {"status": "partly applied"}]}}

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
                         "| pinned | physical | 3 | 12 | 20 | 0.25 | 1.23 | 50 | 1 applied, 1 not applied, 1 partly applied |")
        # a failed run: no report, and the row says so
        code, rep, _, _ = creepage_summary.run("hd", "b", [], self.fake(code=1, write=False))
        self.assertEqual((code, rep), (1, None))
        self.assertEqual(creepage_summary.row("x", "m", 1, None, 0, 0), "| x | m | failed (exit 1) | | | | | | |")
        # the measuring process printed nothing usable
        code, rep, _, mb = creepage_summary.run("hd", "b", [], self.fake(out=""))
        self.assertEqual((code, rep, mb), (1, None, 0.0))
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
        # a report without the optional parts
        self.assertEqual(creepage_summary.row("y", "m", 0, {}, 0, 0), "| y | m | 0 | 0 | 0 | 0.00 | 0.00 | 0 | 0 applied, 0 not applied |")

    def test_main(self):
        out = io.StringIO()
        with redirect_stdout(out):
            rc = creepage_summary.main(["--hyperdrc", "hd", "pinned=a.kicad_pcb", "b.kicad_pcb"], self.fake())
        self.assertEqual(rc, 0)
        lines = out.getvalue().splitlines()
        self.assertEqual(len(lines), 2 + 4)
        self.assertIn("| pinned | KiCad's model | 3 |", lines[2])
        self.assertIn("| b.kicad_pcb | physical | 3 |", lines[5])
        with redirect_stdout(io.StringIO()):
            self.assertEqual(creepage_summary.main(["--hyperdrc", "hd", "a=b"], self.fake(code=1, write=False)), 1)

    # The measuring process uses the `resource` module and an address-space limit: Linux, where
    # the tool is run (CI's mps-board job). macOS doesn't enforce the limit and Windows has no
    # such module.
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
