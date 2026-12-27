#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 Lee Farrand
"""Tests for tests/kicad/curve_points.py: runs without KiCad, on a pcbnew stand-in."""
import contextlib
import io
import os
import sys
import types
import unittest
from unittest import mock

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, os.path.join(ROOT, "tests", "kicad"))
sys.path.insert(0, os.path.join(ROOT, "tools"))
import curve_points as cp  # noqa: E402
import kicad_version  # noqa: E402


class Vec:
    def __init__(self, x, y):
        self.x, self.y = x, y


class Chain:
    def __init__(self, pts=None):
        self.pts = list(pts or [])

    def PointCount(self):
        return len(self.pts)

    def CPoint(self, i):
        return self.pts[i]

    def Append(self, shape, error):
        self.pts.extend((shape.start, Vec(error, 0), shape.end))


class PolySet:
    def __init__(self):
        self.outlines = []

    def OutlineCount(self):
        return len(self.outlines)

    def Outline(self, i):
        return self.outlines[i]


class Circle:
    def __init__(self, centre, radius):
        self.centre, self.radius = centre, radius

    def TransformToPolygon(self, result, error, side):
        result.outlines.append(Chain([self.centre, Vec(self.radius, error), Vec(side, 0)]))


class Arc:
    def __init__(self, board):
        self.board = board
        self.start = self.mid = self.end = Vec(0, 0)
        self.width = 0

    def SetStart(self, p):
        self.start = p

    def SetMid(self, p):
        self.mid = p

    def SetEnd(self, p):
        self.end = p

    def SetWidth(self, w):
        self.width = w

    def TransformShapeToPolygon(self, result, layer, inflate, error, side):
        result.outlines.append(Chain([self.start, self.mid, self.end, Vec(error, side)]))

    def GetEffectiveShape(self, layer):
        return self


class Track:
    def __init__(self, board):
        self.board = board
        self.start = self.end = Vec(0, 0)
        self.width = 0

    def SetStart(self, p):
        self.start = p

    def SetEnd(self, p):
        self.end = p

    def SetWidth(self, w):
        self.width = w

    def TransformShapeToPolygon(self, result, layer, inflate, error, side):
        result.outlines.append(Chain([self.start, self.end, Vec(self.width, side)]))


class Pad:
    def __init__(self, footprint):
        self.footprint = footprint
        self.pos = self.size = Vec(0, 0)
        self.radius = 0
        self.angle = 0

    def SetShape(self, shape):
        self.shape = shape

    def SetPosition(self, p):
        self.pos = p

    def SetSize(self, s):
        self.size = s

    def SetRoundRectCornerRadius(self, r):
        self.radius = r

    def SetOrientationDegrees(self, a):
        self.angle = a

    def GetRoundRectCornerRadius(self, layer):
        return self.radius

    def TransformShapeToPolygon(self, result, layer, inflate, error, side):
        result.outlines.append(Chain([self.pos, Vec(self.radius, inflate), Vec(error, side)]))


class Shape:
    def __init__(self, board, kind):
        self.board, self.kind = board, kind
        self.start = self.c1 = self.c2 = self.end = Vec(0, 0)
        self.width = 0
        self.bezier = []

    def SetStart(self, p):
        self.start = p

    def SetBezierC1(self, p):
        self.c1 = p

    def SetBezierC2(self, p):
        self.c2 = p

    def SetEnd(self, p):
        self.end = p

    def SetWidth(self, w):
        self.width = w

    def RebuildBezierToSegmentsPointsList(self, error):
        self.bezier = [self.start, self.c1, self.c2, self.end]

    def GetBezierPoints(self):
        return self.bezier

    def TransformShapeToPolygon(self, result, layer, inflate, error, side):
        result.outlines.append(Chain([self.start, self.end, Vec(self.width, side)]))


def fake_pcb(version):
    return types.SimpleNamespace(
        F_Cu=0,
        ERROR_INSIDE=0,
        ERROR_OUTSIDE=1,
        PAD_SHAPE_ROUNDRECT=3,
        SHAPE_T_BEZIER=4,
        VECTOR2I=Vec,
        SHAPE_LINE_CHAIN=Chain,
        SHAPE_POLY_SET=PolySet,
        SHAPE_CIRCLE=Circle,
        PCB_ARC=Arc,
        PCB_TRACK=Track,
        PCB_SHAPE=Shape,
        PAD=Pad,
        BOARD=lambda: object(),
        FOOTPRINT=lambda board: board,
        Cast_to_SHAPE_ARC=lambda shape: shape,
        GetBuildVersion=lambda: version,
    )


class CurvePointsTests(unittest.TestCase):
    def test_main_emits_all_100_cases_via_deferred_import(self):
        want = kicad_version.recorded()
        out = io.StringIO()
        with mock.patch.dict(sys.modules, {"pcbnew": fake_pcb(f"{want}~ubuntu24.04.1")}):
            with contextlib.redirect_stdout(out):
                cp.main()
        lines = out.getvalue().splitlines()
        self.assertEqual(len(lines), 100)
        kinds = [line.split()[0] for line in lines]
        self.assertEqual(kinds.count("circle"), 20)
        self.assertEqual(kinds.count("arc"), 26)
        self.assertEqual(kinds.count("chain"), 26)
        self.assertEqual(kinds.count("oval"), 6)
        self.assertEqual(kinds.count("rect"), 10)
        self.assertEqual(kinds.count("bezier"), 10)
        self.assertEqual(kinds.count("stroke"), 2)

    def test_main_accepts_explicit_pcb_module(self):
        want = kicad_version.recorded()
        out = io.StringIO()
        with contextlib.redirect_stdout(out):
            cp.main(fake_pcb(want))
        lines = out.getvalue().splitlines()
        self.assertEqual(len(lines), 100)
        self.assertTrue(lines[0].startswith("circle 5000 0 -321 547 7 1 3 "))

    def test_version_mismatch_exits_with_expected_and_actual_versions(self):
        want = kicad_version.recorded()
        with self.assertRaises(SystemExit) as err:
            cp.main(fake_pcb("9.9.9"))
        self.assertIn(want, str(err.exception))
        self.assertIn("9.9.9", str(err.exception))

        with self.assertRaises(SystemExit) as bad:
            cp.main(fake_pcb("unparsed"))
        self.assertIn(want, str(bad.exception))
        self.assertIn("unknown", str(bad.exception))


if __name__ == "__main__":
    unittest.main()
