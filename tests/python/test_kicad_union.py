#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 Lee Farrand
"""Tests for kicad_union.py: runs without KiCad, on a small stand-in for pcbnew."""
import contextlib
import io
import os
import sys
import tempfile
import types
import unittest

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "tools", "polyset"))
import kicad_union as ku  # noqa: E402


class Ring:
    def __init__(self, pts):
        self.pts = pts

    def PointCount(self):
        return len(self.pts)

    def CPoint(self, i):
        return types.SimpleNamespace(x=self.pts[i][0], y=self.pts[i][1])


class Poly:
    """SHAPE_POLY_SET: a list of [outline, hole, ...]. The union keeps the first region only."""
    def __init__(self, other=None):
        self.regions = [list(r) for r in other.regions] if other else []
        self.calls = []

    def OutlineCount(self):
        return len(self.regions)

    def Outline(self, i):
        return Ring(self.regions[i][0])

    def HoleCount(self, i):
        return len(self.regions[i]) - 1

    def Hole(self, i, h):
        return Ring(self.regions[i][h + 1])

    def NewOutline(self):
        self.regions.append([[]])

    def Append(self, x, y):
        self.regions[-1][0].append((x, y))

    def ClearArcs(self):
        pass

    def BooleanAdd(self, other):
        assert not other.regions
        self.regions = self.regions[:1]

    def Simplify(self):
        self.regions = []


class Item:
    def __init__(self, net, layers, kind=0, rule_area=False):
        self.net, self.layers, self.kind, self.rule_area = net, layers, kind, rule_area
        self.seen = []

    def GetNetCode(self):
        return self.net

    def GetIsRuleArea(self):
        return self.rule_area

    def IsOnLayer(self, layer):
        if self.kind == 2:
            raise AssertionError("a via must be asked for its flashing")
        return layer in self.layers

    def FlashLayer(self, layer):
        return layer in self.layers

    def Type(self):
        return self.kind

    def TransformShapeToPolygon(self, poly, layer, clearance, error, side):
        self.seen.append((layer, clearance, error, side))
        poly.regions.append([[(self.net, 0), (9, 0), (9, 9)]])


class Board:
    def __init__(self):
        self.zone, self.area, self.fp_zone = Item(1, {0}), Item(0, {0}, rule_area=True), Item(2, {0})
        self.track, self.via, self.pad = Item(2, {0}, 1), Item(1, {0}, 2), Item(1, {0, 2})
        self.bare_via, self.bare_pad = Item(1, set(), 2), Item(1, set())
        self.fp = types.SimpleNamespace(Zones=lambda: [self.fp_zone], Pads=lambda: [self.pad, self.bare_pad])

    def Zones(self):
        return [self.zone, self.area]

    def Footprints(self):
        return [self.fp]

    def GetTracks(self):
        return [self.track, self.via, self.bare_via]

    def GetEnabledLayers(self):
        return types.SimpleNamespace(CuStack=lambda: [0, 2])

    def GetLayerName(self, layer):
        return {0: "F.Cu", 2: "My layer"}[layer]

    def GetLayerID(self, name):
        return {"F.Cu": 0, "My layer": 2, "F.Mask": 1}.get(name, -1)


def pcbnew(board):
    return types.SimpleNamespace(
        PCB_VIA_T=2, ERROR_OUTSIDE="out", ERROR_INSIDE="in", SHAPE_POLY_SET=Poly, LoadBoard=lambda path: board,
        IsCopperLayer=lambda layer: layer != 1, GetBuildVersion=lambda: "10.0.9")


def run(board, *argv):
    sys.modules["pcbnew"] = pcbnew(board)
    argv = ["b.kicad_pcb"] + list(argv) if board else argv
    out = io.StringIO()
    try:
        with contextlib.redirect_stdout(out), contextlib.redirect_stderr(out):
            rc = ku.main(list(argv))
    finally:
        del sys.modules["pcbnew"]
    return rc, out.getvalue()


class Tests(unittest.TestCase):
    def setUp(self):
        d = tempfile.TemporaryDirectory()
        self.addCleanup(d.cleanup)
        self.nets, self.layers = os.path.join(d.name, "nets"), os.path.join(d.name, "layers")

    def test_items(self):
        b = Board()
        found = ku.items_on(b, 0, pcbnew(b))
        self.assertEqual([i for _, i in found], [b.zone, b.fp_zone, b.track, b.via, b.pad])
        self.assertEqual([n for n, _ in found], [1, 2, 2, 1, 1])

    def test_group(self):
        self.assertEqual(ku.group([(5, "a"), (0, "b"), (5, "c")], "nets"), [("net0", ["b"]), ("net5", ["a", "c"])])
        self.assertEqual(ku.group([(5, "a"), (0, "b")], "layers"), [("all", ["a", "b"])])
        self.assertEqual(ku.group([], "layers"), [])
        self.assertEqual(ku.group([], "nets"), [])

    def test_holes_are_written(self):
        p = Poly()
        p.regions = [[[(0, 0), (9, 0), (9, 9)], [(1, 1), (2, 1), (2, -2)]]]
        out = io.StringIO()
        ku.write_set(out, "union", p)
        self.assertEqual(out.getvalue(), "set union 1\nregion 2\n3 0 0 9 0 9 9\n3 1 1 2 1 2 -2\n")

    def test_both_files(self):
        b = Board()
        rc, text = run(b, "--nets", self.nets, "--layers", self.layers)
        self.assertEqual(rc, 0)
        self.assertIn("nets: 3 cases", text)
        self.assertIn("layers: 2 cases", text)
        with open(self.nets, encoding="utf-8") as f:
            lines = f.read().splitlines()
        self.assertEqual(lines[:9], ["polyset-cases 1", "case F.Cu/net1 3", "set input 3", "region 1", "3 1 0 9 0 9 9",
                                     "region 1", "3 1 0 9 0 9 9", "region 1", "3 1 0 9 0 9 9"])
        self.assertEqual(lines[9:13], ["set union 1", "region 1", "3 1 0 9 0 9 9", "set simplify 0"])
        self.assertIn("case My_layer/net1 1", lines)
        self.assertEqual(lines[-1], "end")
        # KiCad's own errors: 0.02 mm inside for a layer, 0.005 mm outside for a net.
        self.assertEqual(b.zone.seen, [(0, 0, 20000, "in"), (0, 0, 5000, "out")])

    def test_one_layer(self):
        rc, _ = run(Board(), "--nets", self.nets, "--layer", "My layer")
        self.assertEqual(rc, 0)
        with open(self.nets, encoding="utf-8") as f:
            self.assertEqual(f.read().count("case "), 1)

    def test_refused(self):
        for layer in ("F.Mask", "Nowhere"):
            with self.assertRaises(SystemExit) as e:
                run(Board(), "--nets", self.nets, "--layer", layer)
            self.assertIn(layer, str(e.exception))
        with self.assertRaises(SystemExit) as e:
            run(Board())
        self.assertEqual(e.exception.code, 2)

    def test_random(self):
        rc, text = run(None, "--random", "5", self.nets)
        self.assertEqual(rc, 0)
        self.assertIn("random: 5 cases", text)
        with open(self.nets, encoding="utf-8") as f:
            first = f.read()
        self.assertEqual(first.count("case "), 5)
        self.assertTrue(first.endswith("end\n"))
        run(None, "--random", "5", self.nets)
        with open(self.nets, encoding="utf-8") as f:
            self.assertEqual(f.read(), first)
        for bad in (("--random", "0", self.nets), ("--random", "x", self.nets), ("--random", "5", self.nets, "--layer", "F.Cu")):
            with self.assertRaises(SystemExit) as e:
                run(None, *bad)
            self.assertEqual(e.exception.code, 2)

    def test_no_copper_is_not_a_pass(self):
        b = Board()
        b.pad.layers = set()
        self.assertEqual(run(b, "--nets", self.nets, "--layer", "My layer")[0], 1)


if __name__ == "__main__":
    unittest.main()
