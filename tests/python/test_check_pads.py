#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 Lee Farrand
"""Tests for tests/kicad/check_pads.py. They do not use KiCad, also when it is installed: a fake
pcbnew module holds a board, and a fake hd_dump_pads prints the pads that HyperDRC reads."""
import io
import json
import math
import os
import subprocess
import sys
import types
import unittest
from contextlib import redirect_stderr, redirect_stdout
from unittest import mock

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
SCRIPT = os.path.join(ROOT, "tests", "kicad", "check_pads.py")
sys.path.insert(0, os.path.dirname(SCRIPT))
import check_pads as cp  # noqa: E402

SQUARE = [(0, 0), (10, 0), (10, 10), (0, 10)]


class GeometryTests(unittest.TestCase):
    def test_seg_dist(self):
        for p, want in (((5, 3), 3), ((5, -3), 3), ((-3, 4), 5), ((13, 4), 5), ((5, 0), 0), ((0, 0), 0)):
            self.assertAlmostEqual(cp.seg_dist(p, (0, 0), (10, 0)), want)
            self.assertAlmostEqual(cp.seg_dist(p, (10, 0), (0, 0)), want)
        self.assertAlmostEqual(cp.seg_dist((0, 10), (0, 0), (10, 10)), math.hypot(5, 5))
        self.assertEqual(cp.seg_dist((3, 4), (0, 0), (0, 0)), 5)  # a segment of no length

    def test_arc_dist(self):
        quarter = {"c": [100, 200], "ar": 10, "a0": 0, "sweep": math.pi / 2}
        at = lambda r, deg: (100 + r * math.cos(math.radians(deg)), 200 + r * math.sin(math.radians(deg)))
        self.assertAlmostEqual(cp.arc_dist(at(10, 45), quarter), 0)
        self.assertAlmostEqual(cp.arc_dist(at(13, 45), quarter), 3)
        self.assertAlmostEqual(cp.arc_dist(at(6, 45), quarter), 4)
        self.assertAlmostEqual(cp.arc_dist(at(10, 90), quarter), 0)  # an end is on the arc
        self.assertAlmostEqual(cp.arc_dist((110, 195), quarter), 5)  # past the start
        self.assertAlmostEqual(cp.arc_dist((95, 210), quarter), 5)   # past the end
        # Through the direction of 180 degrees, where atan2 changes sign.
        across = {"c": [0, 0], "ar": 10, "a0": math.radians(170), "sweep": math.radians(20)}
        self.assertAlmostEqual(cp.arc_dist((-12, 0), across), 2)
        self.assertAlmostEqual(cp.arc_dist((-12, -1e-9), across), 2)
        self.assertGreater(cp.arc_dist((10, 0), across), 19)
        ring = {"c": [0, 0], "ar": 10, "a0": 1, "sweep": 2 * math.pi}
        for deg in range(0, 360, 30):
            self.assertAlmostEqual(cp.arc_dist((7 * math.cos(math.radians(deg)), 7 * math.sin(math.radians(deg))), ring), 3)

    def test_inside_poly(self):
        notch = [(0, 0), (10, 0), (10, 10), (5, 2), (0, 10)]
        for points in (SQUARE, SQUARE[::-1]):
            self.assertTrue(cp.inside_poly((5, 5), points))
            for p in ((-1, 5), (11, 5), (5, -1), (5, 11)):
                self.assertFalse(cp.inside_poly(p, points))
        self.assertTrue(cp.inside_poly((5, 1), notch))
        self.assertTrue(cp.inside_poly((1, 7), notch))
        self.assertFalse(cp.inside_poly((5, 7), notch))
        # A corner at the height of the point counts once.
        diamond = [(0, 5), (5, 0), (10, 5), (5, 10)]
        for points in (diamond, diamond[::-1]):
            self.assertEqual([cp.inside_poly((x, 5), points) for x in (-1, 1, 9, 11)], [False, True, True, False])
            self.assertFalse(cp.inside_poly((1, 0), points))
            self.assertFalse(cp.inside_poly((1, 10), points))
        # On each side of a turned edge, away from the origin.
        for points in ([(20, 10), (40, 10), (20, 30)], [(20, 30), (40, 10), (20, 10)]):
            self.assertEqual([cp.inside_poly((x, 20), points) for x in (19, 21, 29, 31)], [False, True, True, False])
        self.assertFalse(cp.inside_poly((0, 0), []))

    def test_signed_dist(self):
        seg = {"t": "seg", "a": [0, 0], "b": [10, 0], "r": 2}
        arc = {"t": "arc", "c": [0, 0], "ar": 10, "a0": 0, "sweep": math.pi, "r": 1}
        poly = {"t": "poly", "pts": SQUARE, "r": 0}
        self.assertAlmostEqual(cp.signed_dist((5, 5), [seg]), 3)
        self.assertAlmostEqual(cp.signed_dist((5, 1), [seg]), -1)
        self.assertAlmostEqual(cp.signed_dist((0, 10), [arc]), -1)
        self.assertAlmostEqual(cp.signed_dist((0, 14), [arc]), 3)
        self.assertAlmostEqual(cp.signed_dist((5, 7), [poly]), -3)
        self.assertAlmostEqual(cp.signed_dist((5, 14), [poly]), 4)
        self.assertAlmostEqual(cp.signed_dist((5, 14), [dict(poly, r=5)]), -1)  # a round-rect's corners
        # The union: the smallest distance, in each order.
        for parts in ([seg, poly], [poly, seg]):
            self.assertAlmostEqual(cp.signed_dist((5, 1), parts), -1)
            self.assertAlmostEqual(cp.signed_dist((5, -5), parts), 3)
            self.assertAlmostEqual(cp.signed_dist((5, 5), parts), -5)
        # No copper: outside, however near.
        self.assertEqual(cp.signed_dist((0, 0), []), math.inf)
        self.assertEqual(cp.signed_dist((0, 0), [{"t": "poly", "pts": [], "r": 1}]), math.inf)


class Point:
    def __init__(self, x, y):
        self.x, self.y = x, y


class Rect:
    """A pad's shape in KiCad: a rectangle about (x, y)."""

    def __init__(self, x, y, half_x, half_y):
        self.box = (x - half_x, y - half_y, x + half_x, y + half_y)

    def BBox(self):
        x0, y0, x1, y1 = self.box
        return types.SimpleNamespace(GetLeft=lambda: x0, GetTop=lambda: y0, GetRight=lambda: x1, GetBottom=lambda: y1)

    def Collide(self, p, clearance):
        assert clearance == 0
        return self.box[0] <= p.x <= self.box[2] and self.box[1] <= p.y <= self.box[3]


LAYERS = {0: "F.Cu", 4: "In1.Cu", 6: "In2.Cu", 2: "B.Cu"}
PLAIN, CHAMFERED = 1, 6
NORMAL, CUSTOM = 0, 2
X, Y, HALF_X, HALF_Y = 5000000, 3000000, 500000, 250000


class Pad:
    def __init__(self, number="1", net="GND", layers=(0, 4, 2), hole=None, shape=PLAIN, mode=NORMAL):
        self.number, self.net, self.layers, self.hole, self.shape, self.mode = number, net, list(layers), hole, shape, mode
        self.asked = []

    def GetNumber(self):
        return self.number

    def GetNetname(self):
        return self.net

    def GetPosition(self):
        return Point(X, Y)

    def GetLayerSet(self):
        return types.SimpleNamespace(CuStack=lambda: self.layers)

    def HasHole(self):
        return self.hole is not None

    def GetEffectiveHoleShape(self):
        a, b, width = self.hole
        return types.SimpleNamespace(GetSeg=lambda: types.SimpleNamespace(A=Point(*a), B=Point(*b)), GetWidth=lambda: width)

    def GetShape(self, layer):
        return self.shape

    def Padstack(self):
        return types.SimpleNamespace(Mode=lambda: self.mode)

    def GetEffectiveShape(self, layer):
        self.asked.append(LAYERS[layer])
        return Rect(X, Y, HALF_X, HALF_Y)


def fake_pcbnew(footprints, enabled=(0, 4, 2)):
    """A pcbnew module whose board has these footprints: (reference, pads). None: it does not load."""
    board = None if footprints is None else types.SimpleNamespace(
        GetEnabledLayers=lambda: types.SimpleNamespace(Contains=lambda l: l in enabled),
        GetFootprints=lambda: [types.SimpleNamespace(GetReference=lambda r=r: r, Pads=lambda p=p: p) for r, p in footprints],
        GetStandardLayerName=LAYERS.get)
    module = types.ModuleType("pcbnew")
    module.LoadBoard = lambda path: board
    module.PAD_SHAPE_CHAMFERED_RECT = CHAMFERED
    module.PADSTACK = types.SimpleNamespace(MODE_NORMAL=NORMAL)
    module.VECTOR2I = Point
    return module


def rect(half_x=HALF_X, half_y=HALF_Y):
    return [{"t": "poly", "r": 0, "pts": [[X - half_x, Y - half_y], [X + half_x, Y - half_y], [X + half_x, Y + half_y],
                                          [X - half_x, Y + half_y]]}]


def ours(copper=None, **change):
    """One line of hd_dump_pads, equal to Pad() unless changed."""
    pad = {"fp": 0, "ref": "U1", "num": "1", "net": "GND", "at": [X, Y], "layers": ["F.Cu", "In1.Cu", "B.Cu"], "hole": None}
    pad.update(change)
    pad["copper"] = {l: rect() for l in pad["layers"]}
    pad["copper"].update(copper or {})
    return pad


def fake_dump(pads):
    def run(cmd, capture_output, text, check):
        assert capture_output and text and check and cmd[0] == "dump", cmd
        return subprocess.CompletedProcess(cmd, 0, "\n".join(json.dumps(p) for p in pads) + "\n\n", "")
    return run


class CompareTests(unittest.TestCase):
    def compare(self, pads, dump, **kw):
        """cp.compare for a board with these pads on U1."""
        grid = kw.pop("grid", cp.GRID)
        with mock.patch.dict(sys.modules, pcbnew=fake_pcbnew([("U1", pads)], **kw)), \
                mock.patch.object(subprocess, "run", fake_dump(dump)):
            return cp.compare("b.kicad_pcb", "dump", grid)

    def problem(self, pad, dump, **kw):
        """The one difference between a pad and a line of the dump."""
        n, _, problems = self.compare([pad], [dump], **kw)
        self.assertEqual((n, len(problems)), (1, 1), problems)
        self.assertTrue(problems[0].startswith("U1 pad 1 (#0)"), problems[0])
        return problems[0][len("U1 pad 1 (#0)"):]

    def test_equal(self):
        pad = Pad()
        self.assertEqual(self.compare([pad], [ours()]), (1, 2, []))
        self.assertEqual(pad.asked, ["F.Cu", "B.Cu"])  # the outer layers are enough
        self.assertEqual(self.compare([], []), (0, 0, []))

    def test_each_field(self):
        for change, text in (({"num": "2"}, ": hyperdrc has U1 pad 2 of footprint 0"),
                             ({"ref": "U2"}, ": hyperdrc has U2 pad 1 of footprint 0"),
                             ({"fp": 3}, ": hyperdrc has U1 pad 1 of footprint 3"),
                             # Another pad: its other fields are not compared.
                             ({"num": "2", "net": "VCC", "copper": {"F.Cu": []}}, ": hyperdrc has U1 pad 2 of footprint 0"),
                             ({"net": "VCC"}, ": net 'VCC', KiCad 'GND'"),
                             ({"at": [X + 4, Y]}, ": at [5000004, 3000000], KiCad (5000000, 3000000)"),
                             ({"at": [X, Y - 4]}, ": at [5000000, 2999996], KiCad (5000000, 3000000)")):
            with self.subTest(change=change):
                self.assertEqual(self.problem(Pad(), ours(**change)), text)
        self.assertEqual(self.compare([Pad()], [ours(at=[X + 3, Y - 3])])[2], [])  # KiCad's rounding

    def test_layers(self):
        self.assertEqual(self.problem(Pad(), ours(layers=["F.Cu", "B.Cu"])),
                         ": layers ['F.Cu', 'B.Cu'], KiCad ['F.Cu', 'In1.Cu', 'B.Cu']")
        # A pad that HyperDRC does not have on a layer: that layer has no copper to compare.
        self.assertEqual(self.compare([Pad()], [ours(layers=["F.Cu"])]), (1, 1, [
            "U1 pad 1 (#0): layers ['F.Cu'], KiCad ['F.Cu', 'In1.Cu', 'B.Cu']",
            "U1 pad 1 (#0) on B.Cu: no copper entry from hyperdrc"]))
        # "*.Cu" also gives layers that the board does not have.
        self.assertEqual(self.compare([Pad(layers=(0, 4, 6, 2))], [ours()]), (1, 2, []))
        # A pad on one layer is compared once. A pad with paste only has no copper.
        self.assertEqual(self.compare([Pad(layers=(0,))], [ours(layers=["F.Cu"])]), (1, 1, []))
        self.assertEqual(self.compare([Pad(layers=())], [ours(layers=[])]), (1, 0, []))

    def test_a_layer_without_a_copper_entry(self):
        # The lists of layers agree, so nothing else shows that a shape was not compared.
        for layer, mode, shapes in (("F.Cu", NORMAL, 1), ("B.Cu", NORMAL, 1), ("In1.Cu", CUSTOM, 2)):
            with self.subTest(layer=layer):
                pad = ours()
                del pad["copper"][layer]
                self.assertEqual(self.compare([Pad(mode=mode)], [pad]),
                                 (1, shapes, ["U1 pad 1 (#0) on %s: no copper entry from hyperdrc" % layer]))
        pad = ours()
        pad["copper"] = {}
        n, shapes, problems = self.compare([Pad()], [pad])
        self.assertEqual((n, shapes, len(problems)), (1, 0, 2))
        # An inner layer of a pad without a padstack is not compared, so its entry is not necessary.
        pad["copper"] = {"F.Cu": rect(), "B.Cu": rect()}
        self.assertEqual(self.compare([Pad()], [pad]), (1, 2, []))

    def test_padstack(self):
        pad = Pad(mode=CUSTOM)
        self.assertEqual(self.compare([pad], [ours()]), (1, 3, []))
        self.assertEqual(pad.asked, ["F.Cu", "In1.Cu", "B.Cu"])
        small = {"In1.Cu": rect(half_x=300000)}
        self.assertIn(" on In1.Cu: point (", self.problem(Pad(mode=CUSTOM), ours(copper=small)))
        self.assertEqual(self.compare([Pad()], [ours(copper=small)])[2], [])

    def test_holes(self):
        a, b = (X - 100, Y), (X + 100, Y + 50)
        slot = Pad(hole=(a, b, 600000))
        hole = lambda a=a, b=b, r=300000: ours(hole={"a": list(a), "b": list(b), "r": r})
        for name, same in (("equal", hole()), ("the ends change places", hole(b, a)),
                           ("KiCad's rounding", hole((a[0] + 3, a[1] - 3), (b[0] - 3, b[1] + 3), 300001.5)),
                           ("that and the other order", hole((b[0] + 3, b[1] - 3), (a[0] - 3, a[1] + 3)))):
            with self.subTest(name):
                self.assertEqual(self.compare([slot], [same])[2], [])
        for name, other in (("a in x", hole((a[0] + 4, a[1]))), ("a in y", hole((a[0], a[1] + 4))),
                            ("b in x", hole(b=(b[0] + 4, b[1]))), ("b in y", hole(b=(b[0], b[1] + 4))),
                            ("b in x, other order", hole((b[0] + 4, b[1]), a)), ("b in y, other order", hole((b[0], b[1] + 4), a)),
                            ("a in x, other order", hole(b, (a[0] + 4, a[1]))), ("a in y, other order", hole(b, (a[0], a[1] + 4))),
                            ("one end two times", hole(a, a)), ("width", hole(r=300002))):
            with self.subTest(name):
                text = self.problem(slot, other)
                self.assertTrue(text.startswith(": hole {"), text)
                self.assertTrue(text.endswith("KiCad (4999900,3000000)-(5000100,3000050) width 600000"), text)
        self.assertEqual(self.problem(slot, ours()), ": no hole, KiCad has one")
        self.assertEqual(self.problem(Pad(), hole()), ": hole, KiCad has none")

    def test_copper(self):
        # The points of the grid are 162750 nm apart in x. The nearest to the left edge is 11750 nm
        # inside it, at 4511750. It is the first one that differs, and the only one that is listed.
        less = {"F.Cu": rect(half_x=480000)}
        text = self.problem(Pad(), ours(copper=less))
        self.assertRegex(text, r"^ on F\.Cu: point \(4511750, \d+\) is inside in KiCad, 8250 nm outside in hyperdrc$")
        text = self.problem(Pad(), ours(copper={"B.Cu": rect(half_x=700000)}))
        self.assertRegex(text, r"^ on B\.Cu: point \(4349000, \d+\) is outside in KiCad, \d+ nm inside in hyperdrc$")
        self.assertEqual(self.problem(Pad(), ours(copper={"F.Cu": []})).split(", ")[-1], "inf nm outside in hyperdrc")
        # One line for each layer.
        problems = self.compare([Pad()], [ours(copper={"F.Cu": [], "B.Cu": []})])[2]
        self.assertEqual([p.split(":")[0] for p in problems], ["U1 pad 1 (#0) on F.Cu", "U1 pad 1 (#0) on B.Cu"])

    def test_copper_tolerance(self):
        def differs(short, shape):
            """With HyperDRC's edge this far inside of the point at 4511750."""
            copper = {"F.Cu": rect(half_x=HALF_X - 11750 - short)}
            return bool(self.compare([Pad(shape=shape)], [ours(copper=copper)])[2])

        self.assertEqual([differs(d, PLAIN) for d in (3, 4)], [False, True])
        self.assertEqual([differs(d, CHAMFERED) for d in (6000, 6001)], [False, True])

    def test_the_grid_goes_past_each_side(self):
        # By 15% of the size and 1000 nm.
        points = []
        with mock.patch.object(Rect, "Collide", lambda shape, p, clearance: points.append((p.x, p.y))):
            self.compare([Pad(layers=(0,))], [ours(layers=["F.Cu"])], grid=3)
        self.assertEqual(points, [(x, y) for x in (X - 651000, X, X + 651000) for y in (Y - 326000, Y, Y + 326000)])

    def test_a_finer_grid_finds_more(self):
        # An edge 9000 nm short. The nearest point inside KiCad's edge is 11750 nm from it in the usual
        # grid, and 2176 nm from it in the finer one.
        copper = {"F.Cu": rect(half_x=491000)}
        self.assertEqual(self.compare([Pad()], [ours(copper=copper)])[2], [])
        self.assertEqual(len(self.compare([Pad()], [ours(copper=copper)], grid=18)[2]), 1)

    def test_number_of_pads(self):
        n, _, problems = self.compare([Pad(), Pad("2")], [ours()])
        self.assertEqual((n, problems), (2, ["U1 pad 2 (#1): missing from hyperdrc", "hyperdrc has 1 pads, KiCad 2"]))
        n, _, problems = self.compare([Pad()], [ours(), ours(num="2")])
        self.assertEqual((n, problems), (1, ["hyperdrc has 2 pads, KiCad 1"]))

    def test_all_differences_of_a_pad_are_listed(self):
        bad = ours(net="VCC", at=[0, 0], layers=["B.Cu"], hole={"a": [0, 0], "b": [0, 0], "r": 1}, copper={"B.Cu": []})
        self.assertEqual(len(self.compare([Pad()], [bad])[2]), 6)

    def test_footprints_in_order(self):
        board = fake_pcbnew([("U1", [Pad("1"), Pad("2")]), ("U2", [Pad("1")])])
        lines = [ours(), ours(num="2"), ours(fp=1, ref="U2")]
        with mock.patch.dict(sys.modules, pcbnew=board), mock.patch.object(subprocess, "run", fake_dump(lines)):
            self.assertEqual([(fi, fp.GetReference(), pad.GetNumber(), layers)
                              for fi, fp, pad, layers, _ in cp.kicad_pads("b")],
                             [(0, "U1", "1", [0, 4, 2]), (0, "U1", "2", [0, 4, 2]), (1, "U2", "1", [0, 4, 2])])
            self.assertEqual(cp.compare("b", "dump"), (3, 6, []))

    def test_a_board_that_kicad_cannot_load(self):
        with mock.patch.dict(sys.modules, pcbnew=fake_pcbnew(None)), mock.patch.object(subprocess, "run", fake_dump([])):
            with self.assertRaisesRegex(cp.KiCadCannotLoad, "KiCad could not load it"):
                cp.compare("b", "dump")


class MainTests(unittest.TestCase):
    def main(self, results, *argv):
        """(exit code, stdout, the arguments of each compare) with a result or an error for each board."""
        calls, out = [], io.StringIO()

        def compare(board, dump, grid):
            calls.append((board, dump, grid))
            result = results[board]
            if isinstance(result, Exception):
                raise result
            return result

        with mock.patch.object(cp, "compare", compare), redirect_stdout(out):
            rc = cp.main(["--dump", "d"] + list(argv) + list(results))
        return rc, out.getvalue().splitlines(), calls

    def test_no_differences(self):
        self.assertEqual(self.main({"a": (3, 6, []), "b": (0, 0, [])}),
                         (0, ["a: 3 pads, 6 shapes compared, 0 differences", "b: 0 pads, 0 shapes compared, 0 differences"],
                          [("a", "d", cp.GRID), ("b", "d", cp.GRID)]))

    def test_one_bad_board_fails_the_run(self):
        for results in ({"a": (1, 1, ["p"]), "b": (1, 1, [])}, {"b": (1, 1, []), "a": (1, 1, ["p"])}):
            rc, out, calls = self.main(results)
            self.assertEqual((rc, len(calls)), (1, 2))  # each board is checked
            self.assertEqual(out[out.index("a: 1 pads, 1 shapes compared, 1 differences") + 1], "  p")

    def test_twenty_differences_are_printed(self):
        many = ["p%d" % i for i in range(21)]
        out = self.main({"a": (1, 1, many[:20])})[1]
        self.assertEqual(out[1:], ["  " + p for p in many[:20]])
        out = self.main({"a": (1, 1, many)})[1]
        self.assertEqual((len(out), out[-2], out[-1]), (22, "  p19", "  ... and 1 more"))

    def test_a_board_that_kicad_cannot_load_fails_the_run(self):
        new, good = cp.KiCadCannotLoad("KiCad could not load it"), (1, 1, [])
        line = "new: not compared, KiCad could not load it"
        # No board was compared.
        self.assertEqual(self.main({"new": new})[:2], (1, [line]))
        # It does not stop the other boards, and a good board does not hide it.
        for results in ({"new": new, "a": good}, {"a": good, "new": new}):
            rc, out, calls = self.main(results)
            self.assertEqual((rc, len(calls), sorted(out)), (1, 2, ["a: 1 pads, 1 shapes compared, 0 differences", line]))

    def test_kicad_loads_no_board(self):
        # The same with the real compare(): pcbnew.LoadBoard gives None.
        out = io.StringIO()
        with mock.patch.dict(sys.modules, pcbnew=fake_pcbnew(None)), mock.patch.object(subprocess, "run", fake_dump([])), \
                redirect_stdout(out):
            self.assertEqual(cp.main(["--dump", "dump", "b"]), 1)
        self.assertEqual(out.getvalue(), "b: not compared, KiCad could not load it\n")

    def test_a_failed_dump_is_an_error(self):
        # hd_dump_pads could not read the board: not a board to skip.
        with self.assertRaises(subprocess.CalledProcessError):
            self.main({"a": subprocess.CalledProcessError(1, ["d", "a"])})

    def test_grid(self):
        for given, used in (("41", 41), ("2", 2), ("1", 2), ("0", 2)):  # one point has no step
            self.assertEqual(self.main({"a": (1, 1, [])}, "--grid", given)[2], [("a", "d", used)])

    def test_usage(self):
        for argv in ([], ["--dump", "d"], ["board"], ["--dump", "d", "--grid", "x", "board"]):
            with self.subTest(argv=argv), redirect_stderr(io.StringIO()), self.assertRaises(SystemExit) as e:
                cp.main(argv)
            self.assertEqual(e.exception.code, 2)

    def test_script(self):
        p = subprocess.run([sys.executable, SCRIPT, "--help"], capture_output=True, text=True)
        self.assertEqual(p.returncode, 0, p.stderr)
        self.assertIn("--dump", p.stdout)
        self.assertEqual(subprocess.run([sys.executable, SCRIPT], capture_output=True).returncode, 2)


if __name__ == "__main__":
    unittest.main()
