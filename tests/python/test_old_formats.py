#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 Lee Farrand
"""Tests for tools/old_formats.py, with one small board in the format of each KiCad version. A
fake kicad-cli writes the KiCad 10 text of the board. With HD_BIN set, HyperDRC reads the boards,
and with kicad-cli 10.0.9 on the PATH, KiCad upgrades them too."""
import io
import json
import os
import subprocess
import sys
import tempfile
import unittest
from contextlib import redirect_stderr, redirect_stdout
from pathlib import Path
from unittest import mock

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, os.path.join(ROOT, "tools"))
import bench  # noqa: E402
import kicad_version  # noqa: E402
import old_formats as of  # noqa: E402

HD_BIN = os.environ.get("HD_BIN")
FORMATS = {6: 20211014, 7: 20221018, 8: 20240108, 9: 20241229, 10: 20260206}


def uid(n):
    return "86e98949-1b38-4f6f-8aae-%012x" % n


def board(kicad, time=False):
    """The same board as each KiCad version writes it: a pad, two tracks, a via and a filled zone,
    all too near to each other or to the outline for STRICT_RULES, and the tracks for 0.2 mm too.
    With "time", one track has the id that KiCad 5 gave it."""
    old = kicad < 10

    def ident(n):
        return '(uuid "%s")' % uid(n) if kicad >= 8 else "(tstamp %s)" % uid(n)

    def net(code, name, pad=False):
        return ('(net %d "%s")' % (code, name) if pad else "(net %d)" % code) if old else '(net "%s")' % name

    stroke = "(width 0.1)" if kicad == 6 else "(stroke (width 0.1) (type default))"
    reference = ('(property "Reference" "R1" (at 0 -2 0) (layer "F.SilkS") %s (effects (font (size 1 1) (thickness 0.15))))'
                 if kicad >= 8 else '(fp_text reference "R1" (at 0 -2) (layer "F.SilkS") (effects (font (size 1 1) (thickness 0.15))) %s)') % ident(2)
    teardrops = {9: "(teardrops (best_length_ratio 0.5) (max_length 1) (best_width_ratio 1) (max_width 2) (curved_edges no)filter_ratio 0.9)"
                    " (enabled yes) (allow_two_segments yes) (prefer_zone_connections yes))",
                 10: "(teardrops (best_length_ratio 0.5) (max_length 1) (best_width_ratio 1) (max_width 2) (curved_edges no) (filter_ratio 0.9)"
                     " (enabled yes) (allow_two_segments yes) (prefer_zone_connections yes))"}.get(kicad, "")
    first = ident(4)
    if time:
        first = "(tstamp 5A3BC0D1)" if kicad < 8 else '(uuid "00000000-0000-0000-0000-00005a3bc0d1")'
    layers = '(0 "F.Cu" signal) (%d "B.Cu" signal) (%d "F.SilkS" user) (%d "Edge.Cuts" user)' % ((2, 5, 25) if kicad >= 9 else (31, 37, 44))
    return "\n".join([
        "(kicad_pcb (version %d) (generator %s)" % (FORMATS[kicad], '"pcbnew"' if kicad >= 8 else "pcbnew"),
        '  (general (thickness 1.6)) (paper "A4") (layers %s)' % layers,
        '  (setup (pad_to_mask_clearance 0))',
        '  (net 0 "") (net 1 "GND") (net 2 "SIG") (net 3 "/~{RESET}")' if old else "",
        '  (footprint "L:R" (layer "F.Cu") %s (at 5 5) %s (attr smd)' % (ident(1), reference),
        '    (pad "1" smd rect (at 0 0) (size 1 1) (layers "F.Cu") %s %s %s))' % (net(2, "SIG", True), teardrops, ident(3)),
        '  (gr_rect (start 0 0) (end 20 12) %s (fill %s) (layer "Edge.Cuts") %s)' % (stroke, "none" if kicad < 9 else "no", ident(9)),
        '  (segment (start 5 5) (end 15 5) (width 0.3) (layer "F.Cu") %s %s)' % (net(2, "SIG"), first),
        '  (segment (start 7 5.45) (end 15 5.45) (width 0.3) (layer "F.Cu") %s %s)' % (net(3, "/~{RESET}"), ident(5)),
        '  (via (at 15 5.45) (size 0.6) (drill 0.3) (layers "F.Cu" "B.Cu") %s %s)' % (net(3, "/~{RESET}"), ident(6)),
        '  (zone %s %s (layer "B.Cu") %s (hatch edge 0.5) (connect_pads (clearance 0.2)) (min_thickness 0.25) %s'
        % (net(1, "GND"), '(net_name "GND")' if old else "", ident(7), "(filled_areas_thickness no)" if old else ""),
        "    (fill yes (thermal_gap 0.5) (thermal_bridge_width 0.5))",
        "    (polygon (pts (xy 0.5 0.5) (xy 14.4 0.5) (xy 14.4 11.5) (xy 0.5 11.5)))",
        '    (filled_polygon (layer "B.Cu") (pts (xy 0.5 0.5) (xy 14.4 0.5) (xy 14.4 11.5) (xy 0.5 11.5)))))', ""])


class Proc:
    def __init__(self, rc=0, out="", err=""):
        self.returncode, self.stdout, self.stderr = rc, out, err


class FakeKicad:
    """kicad-cli, with "upgraded" as the text of each board that it upgrades. All other programs
    run as usual."""

    def __init__(self, upgraded, version=None, rc=0):
        self.upgraded, self.version, self.rc = upgraded, version or kicad_version.recorded(), rc

    def __call__(self, command, **kwargs):
        if command[0] != "kicad-cli":
            return subprocess.run(command, **kwargs)
        if command[1:] == ["version"]:
            return Proc(out=self.version + "\n")
        assert command[1:3] == ["pcb", "upgrade"], command
        if self.rc == 0:
            with open(command[3], "w", encoding="utf-8") as f:
                f.write(self.upgraded)
        return Proc(self.rc, err="can't load")


def finding(type="clearance", items=(("track", "A", "a", "F.Cu"), ("track", "B", "b", "F.Cu")), **more):
    return dict({"type": type, "severity": "error", "rule": "", "required": 0.2, "actual": 0.1, "layer": "F.Cu",
                 "items": [dict(zip(("kind", "net", "uuid", "layer"), i)) for i in items]}, **more)


def report(*violations, complete=True):
    return {"complete": complete, "violations": list(violations)}


class Base(unittest.TestCase):
    def setUp(self):
        self.dir = tempfile.TemporaryDirectory()
        self.addCleanup(self.dir.cleanup)
        self.tmp = self.dir.name

    def write(self, name, text):
        path = os.path.join(self.tmp, name)
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with open(path, "w", encoding="utf-8") as f:
            f.write(text)
        return path

    def main(self, args, runner, cli="kicad-cli", hyperdrc=None):
        out, err = io.StringIO(), io.StringIO()
        with mock.patch.object(bench, "find_kicad_cli", return_value=cli), redirect_stdout(out), redirect_stderr(err):
            rc = of.main(["--hyperdrc", hyperdrc or HD_BIN or "no-hyperdrc"] + args, runner)
        return rc, out.getvalue(), err.getvalue()


class CompareTests(Base):
    ids = {"a", "b"}

    def test_same_findings(self):
        one, other = finding(line=1, pos=[1, 1]), finding(line=2, pos=[2, 2])
        self.assertEqual(of.compare(report(one), report(other), self.ids, 20211014), [])
        other["items"].reverse()
        self.assertEqual(of.compare(report(one), report(other), self.ids, 20211014), [])

    def test_each_field_counts(self):
        for change in ({"type": "hole_clearance"}, {"severity": "warning"}, {"rule": "r"}, {"required": 0.3}, {"actual": 0.11}, {"layer": "B.Cu"},
                       {"items": finding(items=(("track", "A", "a", "F.Cu"), ("via", "B", "b", "F.Cu-B.Cu")))["items"]},
                       {"items": finding(items=(("track", "A", "a", "F.Cu"), ("track", "C", "b", "F.Cu")))["items"]},
                       {"items": finding(items=(("track", "A", "a", "F.Cu"), ("track", "B", "a", "F.Cu")))["items"]}):
            with self.subTest(change=change):
                out = of.compare(report(finding()), report(finding(**change)), self.ids, 20211014)
                self.assertEqual([d.split(" board")[0] for d in out], ["only in the old", "only in the upgraded"])
        out = of.compare(report(finding(), finding(), finding()), report(finding()), self.ids, 20211014)
        self.assertEqual(len(out), 1)
        self.assertIn("2 times", out[0])

    def test_what_the_file_does_not_fix(self):
        def same(one, other):
            return of.compare(report(one), report(other), self.ids, 20211014) == []

        # The id of a teardrop: KiCad 10 writes none.
        drop = [finding(items=(("track", "A", "a", "F.Cu"), ("zone", "B", u, "F.Cu"))) for u in ("t", "")]
        self.assertTrue(same(*drop))
        # The layer of a via and a zone, but not of a pad on one layer.
        for kind, layer, equal in (("via", "F.Cu-B.Cu", True), ("pad", "F.Cu-B.Cu", True), ("pad", "F.Cu", False)):
            pair = [finding(items=((kind, "A", "a", layer), ("zone", "B", "b", at)), layer=at) for at in ("F.Cu", "In1.Cu")]
            self.assertEqual(same(*pair), equal, kind)
        # The layer of a finding on one item.
        self.assertFalse(same(*[finding("annular_width", (("via", "A", "a", "F.Cu-B.Cu"),), layer=at) for at in ("F.Cu", "In1.Cu")]))
        # The piece of outline.
        edge = [finding("copper_edge_clearance", (("edge", "", u, "Edge.Cuts"), ("track", "A", "a", "F.Cu"))) for u in ("b", "a")]
        self.assertTrue(same(*edge))
        silk = [finding("silk_edge_clearance", (("edge", "", u, "Edge.Cuts"), ("graphic", "", "g", "F.SilkS"))) for u in ("b", "a")]
        self.assertTrue(same(*silk))

    def test_kicad5_item_ids(self):
        def same(one, other, version=20171130):
            return of.compare(report(one), report(other), self.ids, version) == []

        # KiCad 5 omits ids on items inside a footprint, and the upgrade invents new ones.
        for kind in ("text", "pad", "graphic"):
            pair = [finding("text_height" if kind == "text" else "clearance",
                            ((kind, "", u, "F.SilkS" if kind == "text" else "F.Cu"),), required=0.8, actual=0.1) for u in ("", "new")]
            self.assertTrue(same(*pair, 20171130), kind)
            self.assertFalse(same(*pair, 20211014), kind)
            self.assertFalse(same(*pair, 20210424), kind)
            self.assertFalse(same(*reversed(pair)), kind)  # lost an original id
        # Keep track ids even if the original board did not have them.
        self.assertFalse(same(*[finding(items=(("track", "A", u, "F.Cu"),)) for u in ("", "new")]))
        # A shared id still identifies the item.
        self.assertFalse(same(*[finding(items=(("pad", "", u, "F.Cu"),)) for u in ("a", "b")]))

    def test_kicad5_contacts(self):
        def same(one, other, version=20171130):
            return of.compare(report(one), report(other), self.ids, version) == []

        old = (("graphic", "", "", "F.Cu"), ("pad", "", "", "F.Cu"))
        new = (("graphic", "", "g", "F.Cu"), ("pad", "", "p", "F.Cu"))
        clr = finding("clearance", old, rule="strict", actual=0)
        shr = finding("shorting_items", new, actual=0)
        self.assertTrue(same(clr, shr))
        self.assertTrue(same(finding("shorting_items", old, actual=0), finding("clearance", new, rule="strict", actual=0)))
        self.assertFalse(same(clr, shr, 20211014))
        # The type can change, but the severity, distances, layer and count must agree.
        for change in ({"severity": "warning"}, {"required": 0.4}, {"actual": 0.01}, {"layer": "B.Cu"}, {"rule": "r"}):
            self.assertFalse(same(clr, dict(shr, **change)), change)
        self.assertFalse(same(clr, finding("clearance", new, rule="other", actual=0)))
        self.assertFalse(same(dict(clr, actual=0.01), dict(shr, actual=0.01)))
        self.assertEqual(len(of.compare(report(clr, clr), report(shr), self.ids, 20171130)), 1)
        # A graphic fixes the layer, even against a via.
        via = (("graphic", "", "", "F.Cu"), ("via", "A", "a", "F.Cu-B.Cu"))
        self.assertFalse(same(finding("clearance", via, actual=0), finding("shorting_items", via, actual=0, layer="B.Cu")))
        # The graphic must have neither a net nor an id. A track keeps its id.
        for graphic, other, equal in [
                (("graphic", "", "a", "F.Cu"), old[1], False),
                (("graphic", "A", "", "F.Cu"), old[1], False),
                (("track", "", "", "F.Cu"), old[1], False),
                (old[0], ("zone", "", "", "F.Cu"), False),
                (old[0], ("track", "A", "a", "F.Cu"), True)]:
            items = (graphic, other)
            self.assertEqual(same(finding("clearance", items, actual=0), finding("shorting_items", items, actual=0)), equal)

    def test_completeness(self):
        def out(old, new, version):
            return of.compare(report(complete=old), report(complete=new), set(), version)

        self.assertEqual(out(False, False, 20241229), [])
        self.assertEqual(out(False, True, 20171130), [])  # older than KiCad 6: permitted, and shown in the table
        for case in ((True, False, 20171130), (False, True, 20211014), (True, False, 20211014)):
            with self.subTest(case=case):
                self.assertEqual(len(out(*case)), 1)

    def test_table(self):
        rows = [{"board": "b%d" % i, "version": v, "own": 1, "strict": 2, "complete": i != 0, "differences": ["d"] * 30 * (i == 2)}
                for i, v in enumerate((20241229, 20211014, 20211014))]
        text = of.table(rows)
        self.assertIn("| 20211014 | 2 | 2 | 4 | 0 | 1 |\n| 20241229 | 1 | 1 | 2 | 1 | 0 |", text)
        self.assertIn("b2 (format 20211014), 30 differences:", text)
        self.assertEqual(text.count("\n- d"), 20)

    def test_undo_empty_zone_connections(self):
        p = self.write("u.kicad_pcb",
                       '(via\n\t(remove_unused_layers yes)\n\t(zone_layer_connections)\n\t(net "A"))\n'
                       '(via (remove_unused_layers yes) (zone_layer_connections) (net "B"))\n'
                       '(via (remove_unused_layers yes) (zone_layer_connections "In1.Cu") (net "C"))\n')
        of.undo_empty_zone_connections(p)
        with open(p, encoding="utf-8") as f:
            out = f.read()
        self.assertEqual(out,
                         '(via\n\t(remove_unused_layers yes)\n\t(net "A"))\n'
                         '(via (remove_unused_layers yes) (net "B"))\n'
                         '(via (remove_unused_layers yes) (zone_layer_connections "In1.Cu") (net "C"))\n')
        # A second call makes no change.
        of.undo_empty_zone_connections(p)
        with open(p, encoding="utf-8") as f:
            self.assertEqual(f.read(), out)


class NotCompleteTests(Base):
    def check(self, message, args, runner=None, **kwargs):
        rc, _, err = self.main(args, runner or FakeKicad(board(10)), **kwargs)
        self.assertEqual(rc, 2, err)
        self.assertIn(message, err)

    def test_kicad(self):
        path = self.write("b.kicad_pcb", board(6))
        self.check("kicad-cli not found", [path], cli=None)
        self.check("KiCad 10.0.8 is installed", [path], FakeKicad("", version="10.0.8"))
        self.check("can't load", [path], FakeKicad("", rc=3))
        self.check("in format 20241229, not 20260206", [path], FakeKicad(board(9)))

    def test_boards(self):
        self.check("no boards: give some", [])
        self.check("no boards in", [self.tmp])
        self.check("No such file", [os.path.join(self.tmp, "none.kicad_pcb")])
        self.check("no format version", [self.write("v.kicad_pcb", "(kicad_pcb)")])
        self.check("in the format of KiCad 10 already", [self.write("new.kicad_pcb", board(10))])

    def test_hyperdrc(self):
        path = self.write("b.kicad_pcb", board(6))

        class Hyperdrc(FakeKicad):
            def __init__(self, rc, text):
                super().__init__(board(10))
                self.hd = rc, text

            def __call__(self, command, **kwargs):
                if command[0] == "kicad-cli":
                    return super().__call__(command, **kwargs)
                with open(command[command.index("--report") + 1], "w", encoding="utf-8") as f:
                    f.write(self.hd[1])
                return Proc(self.hd[0], err="line 1: bad")

        self.check("line 1: bad", [path], Hyperdrc(1, "{}"))
        self.check("no complete report", [path], Hyperdrc(0, "{}"))
        self.check("Expecting value", [path], Hyperdrc(0, ""))
        rc, out, err = self.main([path], Hyperdrc(0, json.dumps(report())))
        self.assertEqual((rc, err), (0, ""))
        self.assertIn("| 20211014 | 1 | 0 | 0 | 0 | 0 |", out)


class FetchTests(Base):
    def git(self, *args):
        p = subprocess.run(["git", "-C", self.repository, "-c", "user.name=t", "-c", "user.email=t@example.com", "-c", "commit.gpgsign=false"]
                           + list(args), capture_output=True, text=True, check=True, env=of.git_env())
        return p.stdout.strip()

    def test_fetch(self):
        self.check_fetch()

    def test_fetch_with_inherited_git_paths(self):
        outer = Path(self.tmp, "outer")
        self.repository = str(outer)
        self.write("outer/staged", "keep this index entry")
        self.git("init", "-q")
        self.git("add", "staged")
        git = outer / ".git"

        def snapshot():
            return {p: p.read_bytes() for p in outer.rglob("*") if p.is_file()}

        before = snapshot()
        inherited = {"GIT_DIR": str(git), "GIT_COMMON_DIR": str(git), "GIT_WORK_TREE": str(outer),
                     "GIT_INDEX_FILE": str(git / "index"), "GIT_OBJECT_DIRECTORY": str(git / "objects"),
                     "GIT_CONFIG_COUNT": "1", "GIT_CONFIG_KEY_0": "core.worktree", "GIT_CONFIG_VALUE_0": str(outer)}
        with mock.patch.dict(os.environ, inherited):
            self.check_fetch()
            self.assertEqual(os.environ["GIT_DIR"], str(git))
        self.assertEqual(snapshot(), before)

    def check_fetch(self):
        self.repository = os.path.join(self.tmp, "kicad")
        self.write("kicad/demos/a/a.kicad_pcb", board(6))
        self.write("kicad/pcbnew/b.kicad_pcb", board(6))
        self.git("init", "-q")
        self.git("add", ".")
        self.git("commit", "-q", "-m", "demos")
        commit = self.git("rev-parse", "HEAD")
        folder = os.path.join(self.tmp, "old")
        source = "file://" + self.repository
        roots = of.fetch(folder, {"6.0.11": commit}, source)
        self.assertEqual(roots, [os.path.join(folder, "6.0.11")])
        self.assertEqual(of.find_boards(roots), [os.path.join(roots[0], "demos", "a", "a.kicad_pcb")])

        def never(command, **kwargs):
            raise AssertionError(command)

        self.assertEqual(of.fetch(folder, {"6.0.11": commit}, source, never), roots)  # it is there already
        with self.assertRaisesRegex(of.NotComplete, "git"):
            of.fetch(folder, {"6.0.11": commit, "7.0.11": "0" * 40}, source)
        self.assertEqual(os.listdir(folder), ["6.0.11"])  # nothing of a release that failed

    def test_releases(self):
        self.assertEqual([r.split(".")[0] for r in of.RELEASES], ["6", "7", "8", "9"])
        for commit in of.RELEASES.values():
            self.assertRegex(commit, "^[0-9a-f]{40}$")
        with mock.patch.object(of, "fetch", return_value=[self.tmp]) as fetch:
            self.assertEqual(self.main(["--fetch", "demos-old"], FakeKicad(""))[0], 2)
        self.assertEqual(fetch.call_args.args, ("demos-old",))


@unittest.skipUnless(HD_BIN, "HD_BIN not set")
class FormatTests(Base):
    PROJECT = json.dumps({"board": {"design_settings": {"rules": {"min_clearance": 0.2}}}})

    def boards(self, time=False):
        out = []
        for kicad, version in sorted(FORMATS.items())[:-1]:
            out.append(self.write("kicad-%d/b.kicad_pcb" % kicad, board(kicad, time)))
            self.write("kicad-%d/b.kicad_pro" % kicad, self.PROJECT)
        return out

    def test_each_format(self):
        for time in (False, True):
            self.boards(time)
            files = [os.path.join(self.tmp, "out." + e) for e in ("json", "md")]
            rc, out, err = self.main([self.tmp, "--jobs", "2", "--json", files[0], "--markdown", files[1]], FakeKicad(board(10, time)))
            self.assertEqual((rc, err), (0, ""), out)
            with open(files[0], encoding="utf-8") as f:
                rows = json.load(f)
            self.assertEqual([r["version"] for r in rows], sorted(FORMATS.values())[:-1])
            for r in rows:
                # The rules of the project: the two tracks, the via with one of them (its copper
                # and its hole), plus the dangling tracks/via and isolated zone fill.
                self.assertEqual((r["own"], r["complete"]), (7, True), r)
                self.assertGreater(r["strict"], 5, r)
            with open(files[1], encoding="utf-8") as f:
                self.assertEqual(f.read(), out)

    def test_a_difference_fails(self):
        path = self.boards()[3]
        for change in (("(end 15 5.45) (width 0.3)", "(end 15 5.45) (width 0.31)"), (uid(5), uid(20)), ("/~{RESET}", "/RESET"), ("(drill 0.3)", "(drill 0.31)")):
            with self.subTest(change=change):
                text = board(10)
                self.assertIn(change[0], text)
                rc, out, _ = self.main([path], FakeKicad(text.replace(*change)))
                self.assertEqual(rc, 1, out)
                self.assertIn("only in the upgraded board", out)

    def test_custom_rules(self):
        path = self.boards()[0]
        self.write("kicad-6/b.kicad_dru", "(version 1)\n(rule wide (constraint track_width (min 0.4mm)))\n")
        with redirect_stdout(io.StringIO()):
            row = of.check_board(path, HD_BIN, "kicad-cli", FakeKicad(board(10)))
        self.assertEqual((row["own"], row["differences"]), (9, []))  # the two tracks are too narrow

    def test_pre_zone_layer_connections_upgrade(self):
        """A KiCad 6 via with remove_unused_layers connects to an inner zone. KiCad 10's upgrade
        writes empty (zone_layer_connections), which old_formats strips only below format 20221018."""
        def inner_board(kicad, zone_conn=""):
            old = kicad < 10
            ident = (lambda n: '(uuid "%s")' % uid(n)) if kicad >= 8 else (lambda n: "(tstamp %s)" % uid(n))
            net = (lambda c, nm, pad=False: ('(net %d "%s")' % (c, nm) if pad else "(net %d)" % c)) if old else (lambda c, nm, pad=False: '(net "%s")' % nm)
            layers = ('(0 "F.Cu" signal) (4 "In1.Cu" power) (6 "In2.Cu" power) (2 "B.Cu" signal) (25 "Edge.Cuts" user)'
                      if kicad >= 9 else '(0 "F.Cu" signal) (1 "In1.Cu" power) (2 "In2.Cu" power) (31 "B.Cu" signal) (44 "Edge.Cuts" user)')
            stroke = "(width 0.1)" if kicad == 6 else "(stroke (width 0.1) (type default))"
            remove = "(remove_unused_layers) (keep_end_layers)" if kicad < 8 else "(remove_unused_layers yes) (keep_end_layers yes)"
            return "\n".join([
                "(kicad_pcb (version %d) (generator %s)" % (FORMATS[kicad], '"pcbnew"' if kicad >= 8 else "pcbnew"),
                '  (general (thickness 1.6)) (paper "A4") (layers %s)' % layers,
                '  (setup (pad_to_mask_clearance 0))',
                '  (net 0 "") (net 1 "GND")' if old else "",
                '  (gr_rect (start 0 0) (end 20 12) %s (fill %s) (layer "Edge.Cuts") %s)' % (stroke, "none" if kicad < 9 else "no", ident(1)),
                '  (footprint "L:P" (layer "F.Cu") %s (at 4 6) (attr smd) (pad "1" smd rect (at 0 0) (size 1 1) (layers "F.Cu") %s %s))'
                % (ident(2), net(1, "GND", True), ident(3)),
                '  (footprint "L:P" (layer "F.Cu") %s (at 14 6) (attr smd) (pad "1" smd rect (at 0 0) (size 1 1) (layers "F.Cu") %s %s))'
                % (ident(4), net(1, "GND", True), ident(5)),
                '  (segment (start 4 6) (end 6 6) (width 0.3) (layer "F.Cu") %s %s)' % (net(1, "GND"), ident(6)),
                '  (segment (start 12 6) (end 14 6) (width 0.3) (layer "F.Cu") %s %s)' % (net(1, "GND"), ident(7)),
                '  (via (at 6 6) (size 0.6) (drill 0.3) (layers "F.Cu" "B.Cu") %s %s %s %s)' % (remove, zone_conn, net(1, "GND"), ident(8)),
                '  (via (at 12 6) (size 0.6) (drill 0.3) (layers "F.Cu" "B.Cu") %s %s %s %s)' % (remove, zone_conn, net(1, "GND"), ident(9)),
                '  (zone %s %s (layer "In1.Cu") %s (hatch edge 0.5) (connect_pads yes (clearance 0.2)) (min_thickness 0.25) %s'
                % (net(1, "GND"), '(net_name "GND")' if old else "", ident(10), "(filled_areas_thickness no)" if old else ""),
                "    (fill yes (thermal_gap 0.5) (thermal_bridge_width 0.5))",
                "    (polygon (pts (xy 2 2) (xy 16 2) (xy 16 10) (xy 2 10)))",
                '    (filled_polygon (layer "In1.Cu") (pts (xy 2 2) (xy 16 2) (xy 16 10) (xy 2 10)))))', ""])

        upgraded_empty = inner_board(10, "\n\t\t(zone_layer_connections)\n\t\t")
        p6 = self.write("k6-zlc/b.kicad_pcb", inner_board(6))
        row6 = of.check_board(p6, HD_BIN, "kicad-cli", FakeKicad(upgraded_empty))
        self.assertEqual((row6["own"], row6["differences"]), (0, []))
        # Format 20221018+ keeps empty (zone_layer_connections), so a mismatch is still reported.
        p7 = self.write("k7-zlc/b.kicad_pcb", inner_board(7, '(zone_layer_connections "In1.Cu")'))
        row7 = of.check_board(p7, HD_BIN, "kicad-cli", FakeKicad(upgraded_empty))
        self.assertTrue(any("unconnected_items" in d for d in row7["differences"]), row7["differences"])
        if bench.find_kicad_cli():
            row_live = of.check_board(p6, HD_BIN, bench.find_kicad_cli(), subprocess.run)
            self.assertEqual((row_live["own"], row_live["differences"]), (0, []))

    @unittest.skipUnless(bench.find_kicad_cli(), "kicad-cli not found")
    def test_with_kicad(self):
        self.boards(time=True)
        rc, out, err = self.main([self.tmp], subprocess.run, cli=bench.find_kicad_cli())
        self.assertEqual((rc, err), (0, ""), out)

    @unittest.skipUnless(bench.find_kicad_cli(), "kicad-cli not found")
    def test_zone_overbar_with_kicad(self):
        """Before 20210606, KiCad 10.0.9 converts "~SIG~" in the net table but not in a zone. The zone
        then has a net of its own, and is too near to the pad and to the track of its net."""
        text = board(6).replace("(version 20211014)", "(version 20210424)").replace('"SIG"', '"~SIG~"')
        text = text.replace('(net 1) (net_name "GND") (layer "B.Cu")', '(net 2) (net_name "%s") (layer "F.Cu")')
        text = text.replace('(filled_polygon (layer "B.Cu")', '(filled_polygon (layer "F.Cu")')
        found = {}
        for name in ("~SIG~", "~{SIG}"):
            path = self.write("zone/b.kicad_pcb", text % name)
            self.write("zone/b.kicad_pro", self.PROJECT)
            rc, out, err = self.main([path], subprocess.run, cli=bench.find_kicad_cli())
            self.assertEqual((rc, err), (0, ""), out)
            with redirect_stdout(io.StringIO()) as out:
                rc = bench.main(["--hyperdrc", HD_BIN, path, "--out", os.path.join(self.tmp, "out"), "--max-missed", "0", "--max-extra", "0",
                                 "--max-severity-diff", "0"])
            self.assertEqual(rc, 0, out.getvalue())
            with open(os.path.join(self.tmp, "out", "b.kicad.json"), encoding="utf-8") as f:
                pairs = [" ".join(i["description"] for i in v["items"]) for v in json.load(f)["violations"] if v["type"] == "clearance"]
            found[name] = sum("Zone [%s]" % name in p and "[~{SIG}]" in p.replace("Zone [%s]" % name, "") for p in pairs)
        self.assertEqual(found, {"~SIG~": 2, "~{SIG}": 0})  # the pad and the track

    @unittest.skipUnless(bench.find_kicad_cli(), "kicad-cli not found")
    def test_kicad5_footprint_items_with_kicad(self):
        """KiCad 5 gives no ids to the text, pad and graphic. The upgrade assigns ids.
        Their order determines whether KiCad reports clearance or a short."""
        text = "\n".join([
            "(kicad_pcb (version 20171130) (host pcbnew 5.0.0)",
            "  (general (thickness 1.6)) (page A4)",
            "  (layers (0 F.Cu signal) (31 B.Cu signal) (37 F.SilkS user) (44 Edge.Cuts user))",
            "  (setup (pad_to_mask_clearance 0))",
            '  (net 0 "")',
            '  (net_class Default "Default" (clearance 0.2) (trace_width 0.25))',
            "  (module MW (layer F.Cu) (tedit 5A3BC0D1) (tstamp 5A3BC0D2) (at 10 10)",
            "    (fp_text reference M1 (at 0 -2) (layer F.SilkS) (effects (font (size 0.5 0.5) (thickness 0.05))))",
            "    (pad 1 smd rect (at 0 0) (size 1 1) (layers F.Cu))",
            "    (fp_poly (pts (xy 0.5 -0.5) (xy 2 -0.5) (xy 2 0.5) (xy 0.5 0.5)) (layer F.Cu) (width 0))))", ""])
        path = self.write("kicad5/b.kicad_pcb", text)
        rc, out, err = self.main([path], subprocess.run, cli=bench.find_kicad_cli())
        self.assertEqual((rc, err), (0, ""), out)
        # The board also has no outline. Both versions must report that fault.
        self.assertIn("| 20171130 | 1 | 4 | 4 |", out)


if __name__ == "__main__":
    unittest.main()
