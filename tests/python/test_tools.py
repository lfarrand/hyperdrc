#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 Lee Farrand
"""Tests for tools/bench.py. Runs without KiCad: kicad-cli is replaced by a fake runner.
Set HD_BIN to the hyperdrc binary to include the end-to-end cases."""
import io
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

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, os.path.join(ROOT, "tools"))
import bench  # noqa: E402
import creepage_summary  # noqa: E402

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

    def test_severities_and_limits(self):
        rep = {"violations": [{"type": "clearance", "severity": "warning", "items": [{"uuid": "b"}, {"uuid": "a"}]},
                              {"type": "x", "items": []}]}
        self.assertEqual(bench.severities(rep), {("clearance", ("a", "b")): "warning", ("x", ()): None})
        self.assertEqual(bench.severities({}), {})
        drill = [{"type": "drill_out_of_range"}] * 199
        self.assertEqual(bench.kicad_capped({"violations": drill}), {"drill_out_of_range"})
        self.assertEqual(bench.kicad_capped({"violations": drill[:198]}), set())
        clr = [{"type": "clearance"}] * 499
        self.assertEqual(bench.kicad_capped({"violations": clr[:498]}), set())
        self.assertEqual(bench.kicad_capped({"violations": clr}), {"clearance"})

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
        with open(self.board, "w") as f:
            f.write(BOARD)
        self.out = os.path.join(self.tmp, "out")
        os.makedirs(self.out)

    def tearDown(self):
        shutil.rmtree(self.tmp)

    def fake_runner(self, ours, kicad, hd_rc=2, kicad_writes=True):
        def run(cmd, capture_output=True, text=True):
            self.assertIn("--all-track-errors", cmd)  # both checkers, always
            if cmd[1:3] != ["pcb", "drc"]:
                self.assertIn("--timing", cmd)        # hyperdrc's stage times, always
            if cmd[1:3] == ["pcb", "drc"]:
                if kicad_writes:
                    with open(cmd[cmd.index("--output") + 1], "w") as f:
                        json.dump(kicad, f)
                return Proc(5, err="kicad said no" if not kicad_writes else "")
            if hd_rc in (0, 2):
                with open(cmd[cmd.index("--report") + 1], "w") as f:
                    json.dump(ours, f)
            return Proc(hd_rc, err="bad board")
        return run

    def test_bench_board_with_fake_checkers(self):
        ours = {"seconds": 0.001, "counts": {"clearance": 1}, "timing": {"total": 0.002, "parse": 0.001},
                "violations": [{"type": "clearance", "items": [{"uuid": "t1"}, {"uuid": "t2"}]}]}
        kicad = {"violations": [{"type": "clearance", "items": [{"uuid": "t1"}, {"uuid": "t2"}]},
                                {"type": "hole_clearance", "items": [{"uuid": "v1"}, {"uuid": "t1"}]},
                                {"type": "silk_overlap", "severity": "warning", "items": [{"uuid": "silk"}]}],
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
        kicad = {"violations": [{"type": "clearance", "items": [{"uuid": "t1"}, {"uuid": "t2"}]}]}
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
                {"type": "clearance", "severity": "error", "items": [{"uuid": "t1"}, {"uuid": "v1"}]}]}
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

    def test_kicad_reports_made_earlier(self):
        ours = {"seconds": 0.001, "counts": {}, "violations": [
            {"type": "clearance", "severity": "error", "items": [{"uuid": "t1"}, {"uuid": "t2"}]}]}
        reports = os.path.join(self.tmp, "kicad")
        os.makedirs(reports)
        with open(os.path.join(reports, "b.kicad.json"), "w") as f:
            json.dump({"violations": [{"type": "clearance", "severity": "error",
                                       "items": [{"uuid": "t1"}, {"uuid": "t2"}]}]}, f)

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
            ours["violations"].append({"type": "clearance", "items": [{"uuid": "t1"}, {"uuid": "a1"}]})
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
        self.assertIn(("clearance", ("t1", "t2")), found)
        # the stage times came through, every stage
        self.assertEqual(set(row["hyperdrc_timing"]), {"total", "map_file", "scan", "parse", "build_board",
                                                       "read_fills", "read_rules", "connectivity", "area_classes",
                                                       "build_shapes", "broad_phase", "narrow_phase", "zones",
                                                       "single_item_checks", "keepouts", "creepage", "sort", "write"})



class CreepageSummaryTests(unittest.TestCase):
    REPORT = {"counts": {"creepage": 3, "clearance": 9}, "stats": {"creepage_pairs": 12, "creepage_searches": 20},
              "timing": {"creepage": 0.25}, "custom_rules": {"rules": [{"status": "applied"}, {"status": "not applied"},
                                                                        {"status": "not checked"}]}}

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
                         "| pinned | physical | 3 | 12 | 20 | 0.25 | 1.23 | 50 | 1 applied, 1 not applied |")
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
