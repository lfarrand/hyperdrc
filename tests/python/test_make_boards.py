#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 Lee Farrand
"""Tests for tests/kicad/make_boards.py. They do not run KiCad, also when it is installed.

KiCad fills the pours of three boards (zones, keepouts and creep_zones). For these, a fake
kicad-cli gives back what KiCad saved: the committed board without the items that the script adds
after KiCad, and with new uuids where KiCad makes them."""
import glob
import io
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
import unittest
import uuid
from contextlib import redirect_stdout
from unittest import mock

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
KICAD = os.path.join(ROOT, "tests", "kicad")
sys.path.insert(0, KICAD)
import make_boards as mb  # noqa: E402

EXTENSIONS = (".kicad_pcb", ".kicad_pro", ".kicad_dru")
FILLED = ["creep_zones", "keepouts", "zones"]  # KiCad fills their pours
UUID = re.compile(r'\(uuid "([^"]+)"\)')


def read(path):
    with open(path, "rb") as f:
        return f.read()


def files_of(folder, name):
    """{extension: bytes} of a board's files in the folder."""
    paths = {e: os.path.join(folder, name + e) for e in EXTENSIONS}
    return {e: read(p) for e, p in paths.items() if os.path.exists(p)}


def every_board():
    """Each board that the script can make without KiCad, those that are not committed included."""
    return [make() for make in mb.BOARDS] + [mb.area_rules(), mb.many_shorts()]


def parse(text):
    """The s-expression as nested lists. A string keeps its quotes. Raises ValueError if the
    parentheses do not agree."""
    stack = [[]]
    # A rule file can have a full-line comment. Leave '#' in a string intact.
    for token in re.findall(r'^[ \t]*#.*|"(?:[^"\\]|\\.)*"|[()]|[^\s()"]+', text, re.MULTILINE):
        if token.lstrip().startswith("#"):
            continue
        if token == "(":
            stack.append([])
        elif token == ")":
            if len(stack) == 1:
                raise ValueError("a closing parenthesis too many")
            stack[-2].append(stack.pop())
        else:
            stack[-1].append(token)
    if len(stack) != 1:
        raise ValueError("%d parentheses not closed" % (len(stack) - 1))
    return stack[0]


def walk(node):
    yield node
    for child in node:
        if isinstance(child, list):
            yield from walk(child)


class Folder(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, self.tmp)

    def patch_folder(self):
        """The script writes to the temporary folder, not to tests/kicad."""
        for p in (mock.patch.object(mb, "HERE", self.tmp),
                  mock.patch.object(mb.Board.write, "__defaults__", (self.tmp,)),
                  mock.patch.object(mb.creep_zones_board, "__defaults__", (self.tmp,))):
            p.start()
            self.addCleanup(p.stop)


class BoardTests(Folder):
    def ids(self, name, n):
        return str(uuid.uuid5(mb.NAMESPACE, "%s/%d" % (name, n)))

    def test_uuids_come_from_the_name_and_a_counter(self):
        b = mb.Board("x")
        self.assertEqual([b.uuid(), b.uuid()], [self.ids("x", 1), self.ids("x", 2)])
        self.assertEqual(b.uuid("given"), "given")
        self.assertEqual(b.uuid(), self.ids("x", 3))  # a given uuid does not move the counter
        self.assertNotEqual(mb.Board("y").uuid(), self.ids("x", 1))

    def test_nets(self):
        b = mb.Board("x")
        self.assertEqual([b.net(""), b.net(None), b.net("A"), b.net("B"), b.net("A")], [0, 0, 1, 2, 1])
        self.assertEqual(b.nets, ["", "A", "B"])

    def test_copper_layers(self):
        self.assertEqual(mb.Board("x").copper(), ["F.Cu", "B.Cu"])
        self.assertEqual(mb.Board("x", inner=2).copper(), ["F.Cu", "In1.Cu", "In2.Cu", "B.Cu"])

    def test_items(self):
        b = mb.Board("x")
        same = [b.track(0, 1, 2.5, 3, 0.2, "F.Cu", "A"),
                b.arc((0, 0), (1, 1), (2, 0), 0.25, "B.Cu", "B", uid="arc"),
                b.via(1, 2, 0.6, 0.3, "A"),
                b.via(3, 4, 0.5, 0.2, "", ("F.Cu", "In1.Cu"), extra=" blind", uid="via"),
                b.outline(-1, -2, 3, 4),
                b.raw("\t(anything)")]
        self.assertTrue(all(s is b for s in same))  # each call can be followed by another
        self.assertEqual(b.items, [
            '\t(segment (start 0 1) (end 2.5 3) (width 0.2) (layer "F.Cu") (net 1) (uuid "%s"))' % self.ids("x", 1),
            '\t(arc (start 0 0) (mid 1 1) (end 2 0) (width 0.25) (layer "B.Cu") (net 2) (uuid "arc"))',
            '\t(via (at 1 2) (size 0.6) (drill 0.3) (layers "F.Cu" "B.Cu") (net 1) (uuid "%s"))' % self.ids("x", 2),
            '\t(via blind (at 3 4) (size 0.5) (drill 0.2) (layers "F.Cu" "In1.Cu") (net 0) (uuid "via"))',
            '\t(gr_rect (start -1 -2) (end 3 4) (stroke (width 0.05) (type default)) (fill no) '
            '(layer "Edge.Cuts") (uuid "%s"))' % self.ids("x", 3),
            "\t(anything)"])

    def test_footprint(self):
        b = mb.Board("x")
        pads = [("1", "smd", "rect", (1, 0), 0, '(layers "$S.Cu" "$S.Mask")'),
                ("2", "smd", "oval", (-1, 0.5), 300, '(layers "$S.Cu")')]
        self.assertIs(b.footprint("U1", 10, 20, 90, pads), b)
        b.footprint("U2", 0, 0, 0, pads[:1], back=True, extra="(attr smd)")
        i = [self.ids("x", n) for n in range(1, 8)]
        self.assertEqual(b.items[0].split("\n"), [
            '\t(footprint "hyperdrc:U1" (layer "F.Cu") (uuid "%s") (at 10 20 90)' % i[0],
            '\t\t(property "Reference" "U1" (at 0 -3 90) (layer "F.SilkS") (uuid "%s") (effects (font (size 1 1))))' % i[1],
            '\t\t(pad "1" smd rect (at 1 0 90) (layers "F.Cu" "F.Mask") (uuid "%s"))' % i[2],
            '\t\t(pad "2" smd oval (at -1 0.5 30) (layers "F.Cu") (uuid "%s"))' % i[3],  # 90 + 300, less a turn
            "\t)"])
        self.assertEqual(b.items[1].split("\n"), [
            '\t(footprint "hyperdrc:U2" (layer "B.Cu") (uuid "%s") (at 0 0 0)' % i[4],
            '\t\t(property "Reference" "U2" (at 0 -3 0) (layer "B.SilkS") (uuid "%s") (effects (font (size 1 1))))' % i[5],
            "\t\t(attr smd)",
            '\t\t(pad "1" smd rect (at 1 0 0) (layers "B.Cu" "B.Mask") (uuid "%s"))' % i[6],
            "\t)"])

    def test_group(self):
        b = mb.Board("x")
        b.footprint("U1", 0, 0, 0, [], uid="part")
        self.assertIn('(layer "F.Cu") (uuid "part") (at 0 0 0)', b.items[0])
        self.assertIn('(uuid "%s")' % self.ids("x", 1), b.items[0])  # the reference has the first one made
        self.assertEqual(mb.group(b, "G", ["part", "other"]), self.ids("x", 2))
        self.assertEqual(mb.group(b, "", [], uid="given"), "given")
        self.assertEqual(b.items[1:], ['\t(group "G" (uuid "%s") (members "part" "other"))' % self.ids("x", 2),
                                       '\t(group "" (uuid "given") (members ))'])

    def test_pcb(self):
        b = mb.Board("x", inner=2).track(0, 0, 1, 0, 0.2, "In2.Cu", "A")
        root, = parse(b.pcb())
        self.assertEqual(root[0], "kicad_pcb")
        self.assertIn(["version", "20241229"], root)
        layers = next(n for n in root if n[0] == "layers")
        self.assertEqual([n[:2] for n in layers[1:5]],  # KiCad's numbers: 0, then 4, 6, ..., and 2 for the back
                         [["0", '"F.Cu"'], ["4", '"In1.Cu"'], ["6", '"In2.Cu"'], ["2", '"B.Cu"']])
        self.assertIn(["25", '"Edge.Cuts"', "user"], layers)
        self.assertEqual([n for n in root if n[0] == "net"], [["net", "0", '""'], ["net", "1", '"A"']])
        self.assertEqual(root[-1][0], "segment")
        self.assertTrue(b.pcb().endswith(")\n"))

    def test_project_defaults(self):
        p = mb.Board("x").project()
        self.assertEqual(p["meta"], {"filename": "x.kicad_pro", "version": 3})
        self.assertEqual(set(p["board"]["design_settings"]), {"rules"})  # no severities: KiCad's own apply
        self.assertEqual(set(p["board"]["design_settings"]["rules"].values()), {0.0})
        self.assertEqual(set(p["net_settings"]), {"classes", "meta"})
        default, = p["net_settings"]["classes"]
        self.assertEqual((default["name"], default["clearance"], default["priority"]), ("Default", 0.2, 2147483647))

    def test_project_with_everything(self):
        b = mb.Board("x", rules={"min_clearance": 0.1, "max_error": 0.01}, severities={"clearance": "ignore"},
                     classes=[{"name": "HV"}], default_class={"clearance": 0.5})
        b.project_patterns = [{"netclass": "HV", "pattern": "HV*"}]
        p = b.project()
        settings = p["board"]["design_settings"]
        self.assertEqual((settings["rules"]["min_clearance"], settings["rules"]["max_error"]), (0.1, 0.01))
        self.assertEqual(settings["rules"]["min_track_width"], 0.0)
        self.assertEqual(settings["rule_severities"], {"clearance": "ignore"})
        self.assertEqual([c["name"] for c in p["net_settings"]["classes"]], ["Default", "HV"])
        self.assertEqual(p["net_settings"]["classes"][0]["clearance"], 0.5)
        self.assertEqual(p["net_settings"]["netclass_patterns"], [{"netclass": "HV", "pattern": "HV*"}])
        # An empty list of severities is not the same as none.
        self.assertEqual(mb.Board("x", severities={}).project()["board"]["design_settings"]["rule_severities"], {})

    def test_boards_do_not_share_their_rules(self):
        a, b = mb.Board("a"), mb.Board("b")
        a.rules["min_clearance"] = 1
        a.classes.append({"name": "HV"})
        self.assertEqual((b.rules["min_clearance"], b.classes), (0.0, []))

    def test_write(self):
        b = mb.Board("x", dru="(version 1)\n").track(0, 0, 1, 0, 0.2, "F.Cu", "\u00b5")
        b.write(self.tmp)
        self.assertEqual(sorted(os.listdir(self.tmp)), ["x.kicad_dru", "x.kicad_pcb", "x.kicad_pro"])
        written = files_of(self.tmp, "x")
        self.assertEqual(written[".kicad_pcb"], b.pcb().encode("utf-8"))
        self.assertEqual(json.loads(written[".kicad_pro"]), b.project())
        self.assertEqual(written[".kicad_dru"], b"(version 1)\n")
        for text in written.values():
            self.assertNotIn(b"\r", text)  # LF on each platform
            self.assertTrue(text.endswith(b"\n"))
        # Without rules, an old rule file goes away. KiCad would apply it.
        b.dru = None
        b.write(self.tmp)
        self.assertEqual(sorted(os.listdir(self.tmp)), ["x.kicad_pcb", "x.kicad_pro"])
        b.write(self.tmp)  # and there is nothing to remove
        self.assertEqual(sorted(os.listdir(self.tmp)), ["x.kicad_pcb", "x.kicad_pro"])
        # write_project=False removes an old project file and omits it on subsequent writes.
        b.write_project = False
        b.write(self.tmp)
        self.assertEqual(sorted(os.listdir(self.tmp)), ["x.kicad_pcb"])
        b.write(self.tmp)
        self.assertEqual(sorted(os.listdir(self.tmp)), ["x.kicad_pcb"])


class HelperTests(unittest.TestCase):
    def test_nm_keeps_each_nanometre(self):
        self.assertEqual(mb.nm(1, -2500001, 80019902), ("0.000001", "-2.500001", "80.019902"))
        self.assertEqual(mb.nm(), ())

    def test_c_ring(self):
        ring = parse(mb.c_ring(10, 5, 1, 2))[0]
        self.assertEqual(ring, ["pts", ["xy", "12", "5"],
                                ["arc", ["start", "12", "5"], ["mid", "10", "3"], ["end", "8", "5"]], ["xy", "9", "5"],
                                ["arc", ["start", "9", "5"], ["mid", "10", "4"], ["end", "11", "5"]]])
        # The other way round: the same arcs, each from its end to its start.
        back = parse(mb.c_ring(10, 5, 1, 2, reverse=True))[0]
        turned = [["arc", ["start"] + a[3][1:], a[2], ["end"] + a[1][1:]] for a in (ring[4], ring[2])]
        self.assertEqual([back[2], back[4]], turned)
        self.assertEqual([back[1], back[3]], [["xy", "11", "5"], ["xy", "8", "5"]])

    def test_creep_board(self):
        b = mb.creep_board("c", "(rule r)\n", inner=2)
        self.assertEqual((b.dru, b.inner, len(b.items)), ("(version 1)\n(rule r)\n", 2, 1))
        self.assertIn("(start 0 0) (end 40 30)", b.items[0])
        self.assertEqual(mb.creep_board("c", "", outline=None).items, [])

    def test_smd_pad(self):
        b = mb.Board("x")
        mb.smd_pad(b, "P1", 1, 2, 0.5, 0.6, "A")
        mb.smd_pad(b, "P2", 1, 2, 0.5, 0.6, "B", shape="roundrect", angle=45, extra=" (roundrect_rratio 0.5)", layer="B")
        self.assertIn('smd rect (at 0 0 0) (size 0.5 0.6) (layers "F.Cu" "F.Mask") (net 1 "A")', b.items[0])
        self.assertIn('smd roundrect (at 0 0 45) (size 0.5 0.6) (layers "B.Cu" "B.Mask") (roundrect_rratio 0.5) '
                      '(net 2 "B")', b.items[1])
        self.assertIn('(layer "B.Cu")', b.items[1])  # the footprint is on the back too

    def test_edges(self):
        b = mb.Board("x")
        mb.edge_rect(b, 1, 2, 3, 4)
        mb.edge_circle(b, 5, 6, 0.5)
        self.assertIn('(gr_rect (start 1 2) (end 3 4)', b.items[0])
        self.assertIn('(gr_circle (center 5 6) (end 5.5 6)', b.items[1])
        self.assertTrue(all('(layer "Edge.Cuts")' in i for i in b.items))

    def test_courtyard(self):
        b = mb.Board("x")
        self.assertIn('(fp_rect (start -1 -2) (end 1 2)', mb.courtyard(b, -1, -2, 1, 2))
        self.assertIn('(layer "F.CrtYd")', mb.courtyard(b, 0, 0, 1, 1))
        self.assertIn('(layer "B.CrtYd")', mb.courtyard(b, 0, 0, 1, 1, "B"))

    def test_zone(self):
        b = mb.Board("x")
        square = [(0, 0), (1, 0), (1, 1)]
        mb.zone(b, "GND", "F.Cu", square)
        mb.zone(b, "", "B.Cu", square, priority=3, clearance=0.5, name="pour")
        self.assertIn('(zone (net 1) (net_name "GND") (layer "F.Cu")', b.items[0])
        self.assertIn("(priority 0) (connect_pads (clearance 0.2))", b.items[0])
        self.assertNotIn("(name ", b.items[0])
        self.assertIn('(zone (net 0) (net_name "") (layer "B.Cu")', b.items[1])
        self.assertIn('(name "pour") (hatch edge 0.5) (priority 3) (connect_pads (clearance 0.5))', b.items[1])
        self.assertTrue(all("(polygon (pts (xy 0 0) (xy 1 0) (xy 1 1)))" in i for i in b.items))

    def test_rule_area(self):
        kinds = {"tracks": "tracks", "vias": "vias", "pads": "pads", "pours": "copperpour", "footprints": "footprints"}

        def barred(**kw):
            b = mb.Board("x")
            mb.rule_area(b, "area", ["F.Cu", "In1.Cu"], [(0, 0), (1, 0), (1, 1)], **kw)
            tree, = parse(b.items[0])
            self.assertIn(["layers", '"F.Cu"', '"In1.Cu"'], tree)
            self.assertIn(["name", '"area"'], tree)
            keepout = next(n for n in tree if n[0] == "keepout")
            self.assertEqual([k for k, _ in keepout[1:]], list(kinds.values()))
            return {k for k, v in keepout[1:] if v == "not_allowed"}

        self.assertEqual(barred(), set(kinds.values()))
        self.assertEqual(barred(keepout=False), set())  # an area that only a rule names
        for given, word in kinds.items():
            self.assertEqual(barred(**{given: False}), set(kinds.values()) - {word})

    def test_stable_uuids_do_not_depend_on_other_text(self):
        given = '(uuid "a")'
        out = mb.stable_uuids('(uuid "a") (id "z") (uuid "z") (uuid z)', given, "n")
        made = str(uuid.uuid5(mb.NAMESPACE, "n/kicad/1"))
        self.assertEqual(out, '(uuid "a") (id "z") (uuid "%s") (uuid z)' % made)
        self.assertNotEqual(mb.stable_uuids('(uuid "z")', given, "other"), '(uuid "%s")' % made)

    def test_parse_finds_wrong_parentheses(self):
        # The checks below depend on this function.
        self.assertEqual(parse('(a "(" (b))'), [["a", '"("', ["b"]]])
        for text in ("(a", "(a))"):
            with self.assertRaises(ValueError):
                parse(text)


class CommittedBoardTests(Folder):
    def test_each_board_is_the_committed_one(self):
        makers = mb.BOARDS + [mb.copper_graphics, mb.copper_graphics_parity, mb.area_rules]
        for make in makers:
            with self.subTest(board=make.__name__):
                b = make()
                self.assertEqual(b.name, make.__name__)
                b.write(self.tmp)
                self.assertEqual(files_of(self.tmp, b.name), files_of(KICAD, b.name))

    def test_no_board_is_forgotten(self):
        names = [make.__name__ for make in mb.BOARDS] + ["copper_graphics", "copper_graphics_parity", "area_rules"] + FILLED
        self.assertEqual(len(names), len(set(names)))
        on_disk = [os.path.basename(p)[:-len(".kicad_pcb")] for p in glob.glob(os.path.join(KICAD, "*.kicad_pcb"))]
        self.assertEqual(sorted(names), sorted(on_disk))

        # A merge can add the same board twice. The default JSON decoder keeps only the last entry.
        def unique_keys(pairs):
            result = {}
            for key, value in pairs:
                if key in result:
                    self.fail("Duplicate key in expect.json: %r" % key)
                result[key] = value
            return result

        with open(os.path.join(KICAD, "expect.json"), encoding="utf-8") as f:
            expect = json.load(f, object_pairs_hook=unique_keys)["boards"]
        self.assertEqual(sorted(expect), sorted(on_disk))  # KiCad's answer is recorded for each one
        self.assertEqual([b for b, e in expect.items() if not e["why"].strip()], [])
        # A project or a rule file belongs to a board.
        for extension in EXTENSIONS[1:]:
            for path in glob.glob(os.path.join(KICAD, "*" + extension)):
                self.assertIn(os.path.basename(path)[:-len(extension)], names)

    def test_boards_are_consistent(self):
        boards = every_board()
        self.assertEqual(len({b.name for b in boards}), len(boards))
        for b in boards:
            with self.subTest(board=b.name):
                pcb = b.pcb()
                if b.name == "legacy_teardrop":
                    # Pin the KiCad 9 writer defect, then check the structure it intended.
                    self.assertEqual(pcb.count(")filter_ratio "), 1)
                    with self.assertRaises(ValueError):
                        parse(pcb)
                    pcb = pcb.replace(")filter_ratio ", ")(filter_ratio ")
                root, = parse(pcb)
                ids = UUID.findall(b.pcb())
                self.assertEqual(len(ids), len(set(ids)))  # findings are compared by uuid
                layers = {'"%s"' % c for c in b.copper()} | {'"F.Mask"', '"B.Mask"'}
                if b.name == "disabled_layer":
                    layers |= {'"In5.Cu"', '"In7.Cu"'}
                for node in walk(root):
                    if node and node[0] == "net" and node[1].isdigit():
                        self.assertLess(int(node[1]), len(b.nets))
                        if len(node) == 3:  # with its name, as in a pad (quoted or unquoted legacy atom)
                            expected = b.nets[int(node[1])]
                            self.assertIn(node[2], (expected, '"%s"' % expected))
                    if b.name != "escaped_layers" and node and node[0] in ("segment", "arc", "via"):
                        for part in node:
                            if part[0] in ("layer", "layers"):
                                # D2 keeps the old endpoint after removal of In3.Cu.
                                if b.name == "via_drill_order" and node[0] == "via" and ["net", "3"] in node:
                                    self.assertEqual(part, ["layers", '"F.Cu"', '"In3.Cu"'])
                                    self.assertNotIn('"In3.Cu"', layers)
                                elif b.name == "connection_via_span" and node[:2] == ["via", "micro"]:
                                    self.assertEqual(part, ["layers", '"In17.Cu"', '"B.Cu"'])
                                    self.assertNotIn('"In17.Cu"', layers)
                                elif b.name == "neck_disabled_via" and node[0] == "via" and "micro" in node:
                                    self.assertEqual(part, ["layers", '"In14.Cu"', '"B.Cu"'])
                                    self.assertEqual(b.copper(), ["F.Cu", "B.Cu"])
                                elif b.name == "mask_disabled_via" and node[0] == "via" and "buried" in node:
                                    self.assertEqual(part, ["layers", '"F.Cu"', '"In7.Cu"'])
                                    self.assertEqual(b.copper(), ["F.Cu", "B.Cu"])
                                elif b.name == "arc_markers" and node[0] == "arc":
                                    self.assertEqual(part, ["layer", '"In1.Cu"'])
                                    self.assertEqual(b.copper(), ["F.Cu", "B.Cu"])
                                elif b.name == "disabled_copper_checks":
                                    self.assertLessEqual(set(part[1:]), layers | {'"In3.Cu"', '"In5.Cu"'})
                                    self.assertNotIn('"In3.Cu"', layers)
                                    self.assertNotIn('"In5.Cu"', layers)
                                else:
                                    self.assertLessEqual(set(part[1:]), layers)
                if b.dru:
                    version = "1.5" if b.name == "rule_file_accept" else "1"
                    rules = parse(b.dru)
                    if b.name == "rule_file_incomplete":
                        self.assertEqual(rules[0][:2], ["rule", "width"])
                        self.assertEqual(rules[1], ["version", version])
                    else:
                        self.assertEqual(rules[0], ["version", version])


class OtherBoardTests(unittest.TestCase):
    """Boards that only the Python tests use. They are not in tests/kicad."""

    def test_arc_boards(self):
        edge, large = mb.polygon_arc(), mb.large_arc()
        self.assertEqual((edge.name, large.name), ("polygon_arc", "large_arc"))
        self.assertIn("(start 81.918927 2.851193)", edge.pcb())  # to the nanometre
        self.assertIn("(mid 30 10.1)", large.pcb())

    def test_full_circle_arc(self):
        word = {"polygon": "gr_poly", "graphic": "gr_arc", "track": "arc", "pad": "footprint", "circle": "gr_circle"}
        for kind, head in word.items():
            with self.subTest(kind=kind):
                b = mb.full_circle_arc(kind)
                self.assertEqual(b.name, "full_" + kind)
                heads = [parse(i)[0][0] for i in b.items]
                self.assertEqual(heads, ["gr_rect", head, "segment"])
        with self.assertRaises(ValueError):
            mb.full_circle_arc("square")

    def test_many_shorts(self):
        b = mb.many_shorts()
        self.assertEqual(b.nets, ["", "A", "B"])
        # 230 pairs of round 1 mm pads. The pads of a pair are 0.5 mm apart, and the pairs 4 mm.
        at = [tuple(map(float, re.search(r"\(at (\S+) (\S+) 0\)", i).groups())) for i in b.items if "(footprint" in i]
        a, other = at[::2], at[1::2]
        self.assertEqual((len(set(a)), len(at)), (230, 460))
        self.assertEqual(other, [(x + 0.5, y) for x, y in a])
        self.assertEqual((min(a), a[27], a[28]), ((3, 3), (111, 3), (3, 7)))

    def test_boards_without_the_pad_that_sets_the_net(self):
        for make in (mb.fuzz_found, mb.creep_renet):
            with self.subTest(board=make.__name__):
                full, less = make(), make(with_net_pad=False)
                self.assertEqual(full.name, less.name)
                self.assertEqual(full.items[:-1], less.items)  # the pad is the only difference
                self.assertIn('"hyperdrc:P1"', full.items[-1])

    def test_short_ignored(self):
        plain, ignored = mb.short_severity(), mb.short_ignored()
        self.assertIsNone(plain.severities)
        self.assertEqual(ignored.severities, {"shorting_items": "ignore"})
        self.assertEqual(len(plain.items), len(ignored.items))


class FakeKicad:
    """kicad-cli pcb drc --refill-zones --save-board: saves what KiCad saved for the committed
    board. KiCad gives new uuids to what has none in the file it reads, other ones each time."""

    # The first item that the script adds after KiCad.
    ADDED = {"zones": "0000000000a1", "keepouts": "0000000000b1"}

    def __init__(self, fail=False):
        self.calls = []
        self.fail = fail

    def which(self, name):
        assert name == "kicad-cli", name
        return "/fake/kicad-cli"

    def saved(self, name, given):
        text = read(os.path.join(KICAD, name + ".kicad_pcb")).decode("utf-8")
        if name in self.ADDED:
            lines = text.split("\n")
            first = next(i for i, line in enumerate(lines) if self.ADDED[name] in line)
            assert lines[first - 1] == "", lines[first - 1]  # where the script opened KiCad's board
            text = "\n".join(lines[:first - 1]) + "\n)\n"
        keep, new = set(UUID.findall(given)), {}
        return UUID.sub(lambda m: m.group(0) if m.group(1) in keep else
                        '(uuid "%s")' % new.setdefault(m.group(1), str(uuid.uuid4())), text)

    def run(self, cmd, check=False, capture_output=False):
        self.calls.append(cmd)
        assert check, "a KiCad that fails must stop the script"
        if self.fail:
            raise subprocess.CalledProcessError(3, cmd)
        board = cmd[-1]
        with open(board, encoding="utf-8") as f:
            given = f.read()
        name = os.path.basename(board)[:-len(".kicad_pcb")]
        with open(board, "w", encoding="utf-8", newline="\n") as f:
            f.write(self.saved(name, given))
        return subprocess.CompletedProcess(cmd, 0, "", "")


class FilledBoardTests(Folder):
    MAKERS = {"zones": mb.zones_board, "keepouts": mb.keepouts_board, "creep_zones": mb.creep_zones_board}

    def setUp(self):
        super().setUp()
        self.patch_folder()

    def make(self, name, kicad):
        out = io.StringIO()
        with mock.patch.object(shutil, "which", kicad.which if kicad else lambda n: None), \
                mock.patch.object(subprocess, "run", kicad.run if kicad else self.fail), redirect_stdout(out):
            self.MAKERS[name]()
        return out.getvalue()

    def test_the_list_is_complete(self):
        self.assertEqual(sorted(self.MAKERS), FILLED)

    def test_each_board_is_the_committed_one(self):
        for name in FILLED:
            with self.subTest(board=name):
                kicad = FakeKicad()
                self.assertEqual(self.make(name, kicad), "")
                self.assertEqual(files_of(self.tmp, name), files_of(KICAD, name))
                cmd, = kicad.calls
                self.assertEqual(cmd[:6], ["/fake/kicad-cli", "pcb", "drc", "--refill-zones", "--save-board", "-o"])
                # KiCad works in a folder of its own, which is gone.
                self.assertNotEqual(os.path.dirname(cmd[-1]), self.tmp)
                self.assertFalse(os.path.exists(os.path.dirname(cmd[-1])))
                self.assertEqual(os.path.dirname(cmd[6]), os.path.dirname(cmd[-1]))

    def test_kicad_made_a_uuid_in_keepouts(self):
        # Without one, the test above does not show that such uuids become stable.
        made = str(uuid.uuid5(mb.NAMESPACE, "keepouts/kicad/1"))
        self.assertIn(made.encode(), read(os.path.join(KICAD, "keepouts.kicad_pcb")))

    def test_without_kicad_the_board_stays(self):
        for name in FILLED:
            with self.subTest(board=name):
                self.assertEqual(self.make(name, None), "kicad-cli not found: %s.kicad_pcb left as it is\n" % name)
                self.assertEqual(os.listdir(self.tmp), [])

    def test_when_kicad_fails_the_board_stays(self):
        for name in FILLED:
            with self.subTest(board=name):
                with self.assertRaises(subprocess.CalledProcessError):
                    self.make(name, FakeKicad(fail=True))
                self.assertEqual(os.listdir(self.tmp), [])


class MainTests(Folder):
    def committed(self):
        return {f: read(os.path.join(KICAD, f)) for f in os.listdir(KICAD) if f.endswith(EXTENSIONS)}

    def written(self):
        return {f: read(os.path.join(self.tmp, f)) for f in os.listdir(self.tmp) if f.endswith(EXTENSIONS)}

    def test_main_writes_every_committed_file(self):
        self.patch_folder()
        kicad = FakeKicad()
        with mock.patch.object(shutil, "which", kicad.which), mock.patch.object(subprocess, "run", kicad.run):
            mb.main()
        self.assertEqual(len(kicad.calls), 3)
        committed, written = self.committed(), self.written()
        self.assertEqual(sorted(written), sorted(committed))
        self.assertEqual([f for f in committed if written[f] != committed[f]], [])

    def test_script_without_kicad(self):
        # A copy of the script writes to its own folder. The PATH has no kicad-cli.
        script = shutil.copy(os.path.join(KICAD, "make_boards.py"), self.tmp)
        env = dict(os.environ, PATH=self.tmp, PYTHONPATH=os.path.join(ROOT, "tools"))
        p = subprocess.run([sys.executable, script], capture_output=True, text=True, env=env, cwd=self.tmp)
        self.assertEqual(p.returncode, 0, p.stderr)
        self.assertEqual(p.stdout.splitlines(), ["kicad-cli not found: %s.kicad_pcb left as it is" % n
                                                 for n in ("creep_zones", "zones", "keepouts")])
        want = {f: t for f, t in self.committed().items() if os.path.splitext(f)[0] not in FILLED}
        written = self.written()
        self.assertEqual(sorted(written), sorted(want))
        self.assertEqual([f for f in want if written[f] != want[f]], [])


if __name__ == "__main__":
    unittest.main()
