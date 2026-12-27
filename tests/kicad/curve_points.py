#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 Lee Farrand
"""Write the ordered vertices from pcbnew for test_curves.cpp."""
import os
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, os.path.join(ROOT, "tools"))
import kicad_version  # noqa: E402


def points(line):
    return [line.CPoint(n) for n in range(line.PointCount())]


def emit(kind, args, paths):
    # One case per line. Each path starts with its point count.
    fields = [kind, *args, len(paths)]
    for path in paths:
        fields.append(len(path))
        for p in path:
            fields.extend((p.x, p.y))
    print(*fields)


def polygon(pcb, kind, args, shape, error, outside, inflate=0):
    result = pcb.SHAPE_POLY_SET()
    side = pcb.ERROR_OUTSIDE if outside else pcb.ERROR_INSIDE
    if kind == "circle":
        shape.TransformToPolygon(result, error, side)
    else:
        shape.TransformShapeToPolygon(result, pcb.F_Cu, inflate, error, side)
    emit(kind, [error, outside, *args], [points(result.Outline(i)) for i in range(result.OutlineCount())])


def arc(pcb, board, start, mid, end, width, error, outside):
    shape = pcb.PCB_ARC(board)
    shape.SetStart(pcb.VECTOR2I(*start))
    shape.SetMid(pcb.VECTOR2I(*mid))
    shape.SetEnd(pcb.VECTOR2I(*end))
    shape.SetWidth(width)
    args = [*start, *mid, *end, width]
    polygon(pcb, "arc", args, shape, error, outside)
    chain = pcb.SHAPE_LINE_CHAIN()
    chain.Append(pcb.Cast_to_SHAPE_ARC(shape.GetEffectiveShape(pcb.F_Cu)), error)
    emit("chain", [error, outside, *args], [points(chain)])


def bezier(pcb, board, controls, width, error, outside, stroke):
    shape = pcb.PCB_SHAPE(board, pcb.SHAPE_T_BEZIER)
    shape.SetStart(pcb.VECTOR2I(*controls[:2]))
    shape.SetBezierC1(pcb.VECTOR2I(*controls[2:4]))
    shape.SetBezierC2(pcb.VECTOR2I(*controls[4:6]))
    shape.SetEnd(pcb.VECTOR2I(*controls[6:]))
    shape.SetWidth(width)
    shape.RebuildBezierToSegmentsPointsList(error)
    emit("bezier", [error, outside, *controls, width], [list(shape.GetBezierPoints())])
    if stroke:
        polygon(pcb, "stroke", [*controls, width], shape, error, outside)


def main(pcb=None):
    if pcb is None:
        import pcbnew as pcb
    want = kicad_version.recorded()
    got = kicad_version.parse(pcb.GetBuildVersion())
    if got != want:
        raise SystemExit(f"Use the pcbnew module from KiCad {want} (got {got or 'unknown'}).")
    board = pcb.BOARD()
    footprint = pcb.FOOTPRINT(board)
    for i, r in enumerate((7, 250, 4999, 5000, 5001, 25001, 97300, 150003, 500000, 2100003)):
        for outside in (0, 1):
            error = (5000, 20000, 1300, 5000, 510)[i % 5]
            centre = (-321, 547)
            polygon(pcb, "circle", [*centre, r], pcb.SHAPE_CIRCLE(pcb.VECTOR2I(*centre), r), error, outside)
            start, mid, end = (r, 0), (0, r), (-r, 0)
            if i % 3 == 1:
                end = (0, -r)
            if i % 3 == 2:
                start, mid, end = (r, 0), (4 * r // 5, 3 * r // 5), (0, r)
            if outside:
                start, end = end, start
            arc(pcb, board, start, mid, end, r // 2 + 1, error, outside)
    for outside in (0, 1):
        arc(pcb, board, (731, -819), (54321, 18691), (100310, 918), 10001, 1111, outside)
        arc(pcb, board, (0, 0), (50000, 1), (100000, 0), 7500, 800, outside)
        arc(pcb, board, (10000, 0), (0, -10000), (-10000, 0), 42001, 1000, outside)
        for a, b in [((2, 9), (9, 2)), ((-300, 23), (-300, -90003)), ((12345, 12345), (-314159, 62013))]:
            track = pcb.PCB_TRACK(board)
            track.SetStart(pcb.VECTOR2I(*a))
            track.SetEnd(pcb.VECTOR2I(*b))
            track.SetWidth(90079)
            polygon(pcb, "oval", [*a, *b, 90079], track, 1033, outside)
        for radius, angle, inflate in [(0, 90, 0), (10001, -30, 0), (250000, 45, -8100),
                                       (120021, 13.7, 9017), (301, 0, -1234)]:
            pad = pcb.PAD(footprint)
            pad.SetShape(pcb.PAD_SHAPE_ROUNDRECT)
            pad.SetPosition(pcb.VECTOR2I(720, -350))
            pad.SetSize(pcb.VECTOR2I(1100001, 500001))
            pad.SetRoundRectCornerRadius(radius)
            pad.SetOrientationDegrees(angle)
            args = [720, -350, 1100001, 500001, pad.GetRoundRectCornerRadius(pcb.F_Cu), angle, inflate]
            polygon(pcb, "rect", args, pad, 773, outside, inflate)
    for i, controls in enumerate([
        (0, 0, 0, 100003, 90000, 100003, 104000, 0),
        (0, 0, 54000, -120000, 73000, 260000, 200000, -10000),
        (0, 0, 50000, 20000, 50000, 40000, 0, 60000),
        (0, 0, 0, 0, 50000, 190000, 80000, 1),
        (5, 7, 8, 13, 20, 37, 23, 43),
        (100, 301, -180000, 45000, 146000, 170000, 100, 301),
        (0, 0, 33000, 0, 100000, 0, 50000, 100000),
        (0, 0, 130000, 210000, -40000, 50000, 74000, 1000),
    ]):
        bezier(pcb, board, controls, 3211, (5000, 1500, 121)[i % 3], i % 2, i < 2)

    # The ARM and x86-64 KiCad builds give different answers after a
    # second split. Record the x86-64 answers used by the comparison job.
    bezier(pcb, board, (327270, -214637, 777016, -835668, 590086, -929460, 614872, 444011), 8000, 20000, 0, False)
    bezier(pcb, board, (-447072, 578505, 997190, -898743, 118052, -946549, 835545, 47960), 8000, 20000, 0, False)


if __name__ == "__main__":
    main()
