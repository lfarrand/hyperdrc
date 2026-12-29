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

    def __call__(self, cmd, capture_output=True, text=True, env=None):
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
                json.dump(kicad_report(board, violations=found), f)
            return Proc(0)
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


class GeneratorTests(Tmp):
    @mock.patch.object(pf.Gen, "skew_rule", lambda self: None)
    @mock.patch.object(pf.Gen, "tuning", lambda self: None)
    @mock.patch.object(pf.Gen, "diff_pair", lambda self: None)
    @mock.patch.object(pf.Gen, "graphics", lambda self: None)
    @mock.patch.object(pf.Gen, "texts", lambda self: None)
    @mock.patch.object(pf.Gen, "property_rules", lambda self: None)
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
            return [re.sub(r"\b([PQ])(\d+)\b", lambda m: "%s%d" % (m[1], int(m[2]) - c.fixed), i) for i in c.items[c.fixed:] + c.dru]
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

    @mock.patch.object(pf.Gen, "thermal_zone", lambda self: None)
    @mock.patch.object(pf.Gen, "property_rules", lambda self: None)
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
    def test_shape_rules(self):
        # Two boards in five have track_angle and track_segment_length rules, after every other
        # rule, with motifs drawn after every other item: the rest of the board is as before.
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

    def test_dangling_severities_and_rules(self):
        severities, actions = set(), set()
        for seed in range(80):
            c = pf.generate(seed)
            settings = c.project()["board"]["design_settings"]
            self.assertEqual(settings["rule_severities"], {"track_not_centered_on_via": "error", **c.severities})
            self.assertLessEqual(set(c.severities), {"track_dangling", "via_dangling", "unconnected_items",
                                                     "isolated_copper", "starved_thermal", "skew_out_of_range",
                                                     "diff_pair_gap_out_of_range", "tuning_profile_track_geometries",
                                                     bench.UNCOUPLED, "courtyards_overlap", "missing_courtyard", "malformed_courtyard",
                                                     "pth_inside_courtyard", "npth_inside_courtyard"})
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
    @mock.patch.object(pf.Gen, "graphics", lambda self: None)
    @mock.patch.object(pf.Gen, "texts", lambda self: None)
    @mock.patch.object(pf.Gen, "property_rules", lambda self: None)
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

    @mock.patch.object(pf.Gen, "graphics", lambda self: None)
    @mock.patch.object(pf.Gen, "texts", lambda self: None)
    @mock.patch.object(pf.Gen, "property_rules", lambda self: None)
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
                                          "render_cache")
                        if word in extra)
        self.assertEqual(len(seen), 11, seen)

    @mock.patch.object(pf.Gen, "texts", lambda self: None)
    @mock.patch.object(pf.Gen, "property_rules", lambda self: None)
    @mock.patch.object(pf.Gen, "courtyards", lambda self: None)
    @mock.patch.object(pf.Gen, "m_bored", lambda self: None)
    @mock.patch.object(pf.Gen, "m_via_centre", lambda self: None)
    def test_graphics(self):
        """Copper graphics of every shape on the board and in footprints, filled and not, net ties
        and rules about graphics; none on a board with creepage rules; the rest of the board is
        the same with them and without them."""
        seen, boards = set(), 0
        for seed in range(150):
            case = pf.generate(seed)
            graphics = []
            for item in case.items[case.fixed:]:
                node = bench.parse_sexpr(item)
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
    @mock.patch.object(pf.Gen, "texts", lambda self: None)
    @mock.patch.object(pf.Gen, "property_rules", lambda self: None)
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
                    if drill[1] != "oval":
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
        # KiCad then checks the file it saved, as hyperdrc does.
        self.assertEqual(tools.calls[1][1:3], ["pcb", "drc"])
        self.assertNotIn("--refill-zones", tools.calls[1])
        self.assertNotIn("--save-board", tools.calls[1])
        self.assertEqual(tools.calls[1][-1], self.board)
        self.assertIn("--threads", tools.calls[2])        # hyperdrc runs on one thread
        self.assertIn("--creepage-kicad", tools.calls[2]) # creepage as KiCad measures it
        self.assertEqual(len(tools.calls), 3)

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
                       {"stats": {"track_joints_unchecked": 1}}, {"stats": {"track_lengths_unchecked": 1}},
                       {"stats": {"annular_widths_unchecked": 1}},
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

    def test_a_kicad_answer_that_matches_sets_the_seed_aside(self):
        pair = segment_uuids(pf.generate(1).pcb())[:2]
        for n, tcache, mxfast in (pf.VARIANTS[0], pf.VARIANTS[2], pf.VARIANTS[-1]):
            tools = PathTools(pair, quiet=[n])
            r = pf.run_seed(1, "hd", "kicad-cli", self.tmp, self.VARIES, runner=tools)
            self.assertEqual(r["status"], "kicad_varies")
            want = {"folder_length": n, "tcache_count": tcache}
            if mxfast is not None:
                want["mxfast"] = mxfast
            self.assertEqual(r["kicad_varies"], want)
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
        lengths = [n for n, _, _ in pf.VARIANTS]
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
        lengths = [n for n, _, _ in pf.VARIANTS]
        self.assertEqual(lengths, sorted(set(lengths)))
        self.assertLess(lengths[-1], 255)                       # a name a file system takes
        self.assertEqual({t for _, t, _ in pf.VARIANTS}, {None, 0, 1, 2})
        self.assertEqual({m for _, _, m in pf.VARIANTS}, {None, 0})
        envs = []

        def runner(cmd, capture_output=True, text=True, env=None):
            envs.append(env)
            return FakeTools(kicad_writes=False)(cmd, capture_output, text)
        board = pf.generate(1).write(self.tmp)
        with mock.patch.dict(os.environ, {"GLIBC_TUNABLES": "set.outside=1"}):
            self.assertIsNone(pf.kicad_variant(board, self.NOTHING, "kicad-cli", runner))
        self.assertEqual(len(envs), len(pf.VARIANTS))
        self.assertEqual(envs[0]["GLIBC_TUNABLES"], "glibc.malloc.tcache_count=0:glibc.malloc.mxfast=0")
        self.assertEqual(envs[2]["GLIBC_TUNABLES"], "set.outside=1")      # None: as it is
        self.assertEqual(envs[3]["GLIBC_TUNABLES"], "glibc.malloc.tcache_count=1")
        self.assertEqual(envs[4]["GLIBC_TUNABLES"], "glibc.malloc.tcache_count=0")
        self.assertEqual(envs[8]["GLIBC_TUNABLES"], "glibc.malloc.tcache_count=0:glibc.malloc.mxfast=0")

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
        tools = PathTools(pair, quiet=[n for n, _, _ in pf.VARIANTS])
        tools.kicad_extra = extra       # one difference goes away, another stays
        self.assertIsNone(pf.kicad_variant(board, self.NOTHING, "kicad-cli", tools))

    def test_kicad_the_same_everywhere_is_a_mismatch(self):
        pair = segment_uuids(pf.generate(1).pcb())[:2]
        r = pf.run_seed(1, "hd", "kicad-cli", self.tmp, self.VARIES, do_shrink=False, runner=FakeTools(pair=pair))
        self.assertEqual(r["status"], "mismatch")

    def test_without_the_entry_kicad_is_not_rerun(self):
        pair = segment_uuids(pf.generate(1).pcb())[:2]
        tools = PathTools(pair, quiet=[n for n, _, _ in pf.VARIANTS])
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
        self.assertEqual((original | later).difference(seeds), set())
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
    def test_graphic_creepage_with_clearance(self):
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
        b.raw('(gr_line (start 20 10) (end 22 10) (stroke (width 0.2) (type solid)) (uuid "%s"))' % b.uuid())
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
        for v in result["violations"]:
            ids = {i["kind"]: i["uuid"] for i in v["items"]}
            self.assertEqual(ids["zone"], zone_id)
            actual.append((v["type"], v["severity"], ids["pad"]))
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
        s = pf.run([0, 1, 2], os.environ["HD_BIN"], bench.find_kicad_cli(), self.tmp, jobs=2, ignore=[])
        self.assertEqual(s["failures"], [])
        self.assertEqual(s["seeds_run"], 3)


if __name__ == "__main__":
    unittest.main()
