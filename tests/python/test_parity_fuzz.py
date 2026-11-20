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
import shutil
import sys
import tempfile
import unittest
from contextlib import redirect_stderr, redirect_stdout
from unittest import mock

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, os.path.join(ROOT, "tools"))
import bench  # noqa: E402
import parity_fuzz as pf  # noqa: E402


class Proc:
    def __init__(self, rc=0, out="", err=""):
        self.returncode, self.stdout, self.stderr = rc, out, err


def segment_uuids(text):
    """uuids of the segments in a board's text, in order."""
    root = bench.parse_sexpr(text)
    return [bench.child(c, "uuid")[1] for c in root[1:] if isinstance(c, list) and c and c[0] == "segment"]


class FakeTools:
    """kicad-cli and hyperdrc in one runner. KiCad reports a clearance finding between the
    planted pair of items whenever both are on the board; hyperdrc reports `ours` (by default
    nothing). Every call is recorded."""

    def __init__(self, pair=None, hd_rc=0, hd_writes=True, kicad_writes=True, ours=None, kicad_extra=None):
        self.pair, self.hd_rc, self.hd_writes, self.kicad_writes = pair, hd_rc, hd_writes, kicad_writes
        self.ours = ours
        self.kicad_extra = kicad_extra or []
        self.calls = []

    def __call__(self, cmd, capture_output=True, text=True):
        self.calls.append(cmd)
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
            with open(report, "w", encoding="utf-8") as f:
                json.dump({"violations": found}, f)
            return Proc(5)
        report = cmd[cmd.index("--report") + 1]
        if self.hd_writes:
            with open(report, "w", encoding="utf-8") as f:
                json.dump({"violations": self.ours or [], "notes": ["n"]}, f)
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


class GeneratorTests(Tmp):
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

    def test_creepage_rules(self):
        # About a third of the boards have creepage rules, with and without conditions, layers
        # and severities; arc tracks are on boards with them and without them (KiCad's creepage
        # from an arc track is reproduced).
        with_rules, arcs_without, arcs_with, words = 0, 0, 0, set()
        for seed in range(150):
            case = pf.generate(seed)
            rules = [r for r in case.dru if "constraint creepage" in r]
            if not rules:
                arcs_without += "\n\t(arc (start" in case.pcb()
                continue
            with_rules += 1
            arcs_with += "\n\t(arc (start" in case.pcb()                    # an arc track (pads may have arcs)
            self.assertLessEqual(len(rules), 2)
            self.assertEqual(case.dru[-len(rules):], rules)       # after the other rules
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

    def test_inexact_gaps_keep_off_ties(self):
        g = pf.Gen(5)
        g.project()
        targets = set()
        for t in g.targets.values():
            targets.update(t)
        for _ in range(3000):
            v = g.gap(exact=False)
            self.assertNotIn(v, targets)
            self.assertFalse(-2 <= v <= 2, v)
        exact = [g.gap() for _ in range(3000)]
        self.assertIn(0, exact)                           # axis-aligned geometry may touch exactly
        self.assertTrue(any(v in targets for v in exact))

    def test_turned_ties(self):
        # Turned straight shapes sit exactly at ties (the checker decides them with KiCad's
        # integers) except on boards with creepage rules; on the axes always.
        g = pf.Gen(5)
        g.creepage = False
        self.assertTrue(g.turned_ties(False))
        self.assertTrue(g.turned_ties(True))
        g.creepage = True
        self.assertFalse(g.turned_ties(False))
        self.assertTrue(g.turned_ties(True))

    def test_axis(self):
        self.assertTrue(pf.Gen.axis(0.0))
        self.assertTrue(pf.Gen.axis(-math.pi / 2))
        self.assertFalse(pf.Gen.axis(0.3))

    def test_write_without_rules_removes_the_file(self):
        case = next(pf.generate(s) for s in range(50) if pf.generate(s).dru)
        path = case.write(self.tmp)
        dru = path[:-len(".kicad_pcb")] + ".kicad_dru"
        self.assertTrue(os.path.exists(dru))
        case.write(self.tmp, rules=[])
        self.assertFalse(os.path.exists(dru))
        case.write(self.tmp, rules=[])                    # nothing to remove: fine
        self.assertEqual(case.dru_text([]), "")

    def test_project_has_classes_and_patterns(self):
        pro = pf.generate(2).project()
        names = [c["name"] for c in pro["net_settings"]["classes"]]
        self.assertEqual(names, ["Default", "HV", "LV"])
        self.assertEqual(pro["net_settings"]["netclass_patterns"][0]["pattern"], "HV*")
        case = pf.Case(1, 0)
        self.assertNotIn("netclass_patterns", case.project()["net_settings"])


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
        self.assertIn("--threads", tools.calls[1])        # hyperdrc runs on one thread
        self.assertIn("--creepage-kicad", tools.calls[1]) # creepage as KiCad measures it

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
        for report in ({"stats": {"zones_not_checked": 1}}, {"custom_rules": {"complete": False}}):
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
    """KiCad's answer depends on the board's folder: it reports the planted pair only from
    folders whose name doesn't start with one of `quiet`."""

    def __init__(self, pair, quiet):
        super().__init__(pair=pair)
        self.quiet = quiet

    def __call__(self, cmd, capture_output=True, text=True):
        if cmd[1:3] == ["pcb", "drc"]:
            folder = os.path.basename(os.path.dirname(cmd[-1]))
            self.pair_on = not any(folder.startswith(q) for q in self.quiet)
        saved, self.pair = self.pair, (self.pair if getattr(self, "pair_on", True) else None)
        try:
            return super().__call__(cmd, capture_output, text)
        finally:
            self.pair = saved


class KicadVariesTests(Tmp):
    VARIES = [{"kind": "kicad_varies", "reason": "documented"}]

    def test_a_kicad_answer_that_matches_sets_the_seed_aside(self):
        pair = segment_uuids(pf.generate(1).pcb())[:2]
        tools = PathTools(pair, quiet=["kicad-variant-two-"])
        r = pf.run_seed(1, "hd", "kicad-cli", self.tmp, self.VARIES, runner=tools)
        self.assertEqual(r["status"], "kicad_varies")
        self.assertEqual(r["kicad_varies"], {"matched_from": "kicad-variant-two-"})
        s = pf.run([1], "hd", "kicad-cli", self.tmp, ignore=self.VARIES, runner=PathTools(pair, ["v-"]))
        self.assertEqual(s["failures"], [])
        self.assertEqual(s["counts"], {"kicad_varies": 1})
        self.assertEqual(s["ignored"][0]["status"], "kicad_varies")

    def test_kicad_the_same_everywhere_is_a_mismatch(self):
        pair = segment_uuids(pf.generate(1).pcb())[:2]
        r = pf.run_seed(1, "hd", "kicad-cli", self.tmp, self.VARIES, do_shrink=False, runner=FakeTools(pair=pair))
        self.assertEqual(r["status"], "mismatch")

    def test_without_the_entry_kicad_is_not_rerun(self):
        pair = segment_uuids(pf.generate(1).pcb())[:2]
        tools = PathTools(pair, quiet=["v-"])
        r = pf.run_seed(1, "hd", "kicad-cli", self.tmp, [], do_shrink=False, runner=tools)
        self.assertEqual(r["status"], "mismatch")
        self.assertEqual(sum(1 for c in tools.calls if c[1:3] == ["pcb", "drc"]), 1)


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
        self.assertEqual(len(issue["comments"]), 1)
        self.assertIn("https://run/2", issue["comments"][0])
        self.assertEqual(issue["title"], "Randomised parity: 1 seed(s) differ from KiCad")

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
    def test_a_few_real_seeds(self):
        s = pf.run([0, 1, 2], os.environ["HD_BIN"], bench.find_kicad_cli(), self.tmp, jobs=2, ignore=[])
        self.assertEqual(s["failures"], [])
        self.assertEqual(s["seeds_run"], 3)


if __name__ == "__main__":
    unittest.main()
