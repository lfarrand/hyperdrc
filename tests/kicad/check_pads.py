#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 Lee Farrand
"""Compare the pads HyperDRC reads with KiCad's own, board by board.

Needs KiCad's Python module (pcbnew) and the hd_dump_pads tool from the build:

    python3 tests/kicad/check_pads.py --dump build/hd_dump_pads board.kicad_pcb ...

For every pad: footprint, number, net, position, copper layers and hole must match, and the
copper on each layer must agree with KiCad's effective shape (the one its DRC tests) at a grid
of points over and around the pad: a point is inside both or outside both, except within a
few nanometres of the edge (KiCad rounds rotated corners to whole nanometres), or within the
board's max error on chamfered pads with round corners (KiCad approximates those corners,
HyperDRC doesn't). Exit 1 on any difference, and when KiCad cannot load a board: the pads of that
board are not compared.
"""

import argparse
import json
import math
import subprocess
import sys

TOL = 3            # nm: KiCad's integer rounding of rotated shapes
CHAMFER_TOL = 6000  # nm: KiCad's default max error (5 um) plus that rounding
GRID = 9


def seg_dist(p, a, b):
    ax, ay = a
    bx, by = b
    dx, dy = bx - ax, by - ay
    L = dx * dx + dy * dy
    t = 0.0 if L == 0 else max(0.0, min(1.0, ((p[0] - ax) * dx + (p[1] - ay) * dy) / L))
    return math.hypot(p[0] - (ax + t * dx), p[1] - (ay + t * dy))


def arc_dist(p, part):
    cx, cy = part["c"]
    ang = math.atan2(p[1] - cy, p[0] - cx)
    rel = (ang - part["a0"]) % (2 * math.pi)
    r = part["ar"]
    if rel <= part["sweep"] + 1e-12:
        return abs(math.hypot(p[0] - cx, p[1] - cy) - r)
    ends = [part["a0"], part["a0"] + part["sweep"]]
    return min(math.hypot(p[0] - (cx + r * math.cos(e)), p[1] - (cy + r * math.sin(e))) for e in ends)


def inside_poly(p, pts):
    x, y = p
    inside = False
    n = len(pts)
    for i in range(n):
        x1, y1 = pts[i]
        x2, y2 = pts[(i + 1) % n]
        if (y1 > y) != (y2 > y):
            xi = x1 + (y - y1) * (x2 - x1) / (y2 - y1)
            if xi > x:
                inside = not inside
    return inside


def signed_dist(p, parts):
    """Distance from p to the union of parts: negative inside."""
    best = math.inf
    for part in parts:
        if part["t"] == "seg":
            d = seg_dist(p, part["a"], part["b"]) - part["r"]
        elif part["t"] == "arc":
            d = arc_dist(p, part) - part["r"]
        else:
            pts = part["pts"]
            edge = min(seg_dist(p, pts[i], pts[(i + 1) % len(pts)]) for i in range(len(pts))) if pts else math.inf
            d = (-edge if inside_poly(p, pts) else edge) - part["r"]
        best = min(best, d)
    return best


class KiCadCannotLoad(Exception):
    pass


def kicad_pads(board_path):
    import pcbnew  # noqa: import here so the module loads without KiCad
    board = pcbnew.LoadBoard(board_path)
    if board is None:
        raise KiCadCannotLoad("KiCad could not load it")
    enabled = board.GetEnabledLayers()
    for fi, fp in enumerate(board.GetFootprints()):
        for pad in fp.Pads():
            layers = [l for l in pad.GetLayerSet().CuStack() if enabled.Contains(l)]
            yield fi, fp, pad, layers, board


def compare(board_path, dump, grid=GRID):
    out = subprocess.run([dump, board_path], capture_output=True, text=True, check=True).stdout
    ours = [json.loads(line) for line in out.splitlines() if line.strip()]
    import pcbnew
    problems = []
    n = 0
    shapes = 0
    for k, (fi, fp, pad, layers, board) in enumerate(kicad_pads(board_path)):
        n += 1
        where = "%s pad %s (#%d)" % (fp.GetReference(), pad.GetNumber(), k)
        if k >= len(ours):
            problems.append(where + ": missing from hyperdrc")
            continue
        h = ours[k]
        if h["fp"] != fi or h["num"] != pad.GetNumber() or h["ref"] != fp.GetReference():
            problems.append("%s: hyperdrc has %s pad %s of footprint %d" % (where, h["ref"], h["num"], h["fp"]))
            continue
        if h["net"] != pad.GetNetname():
            problems.append("%s: net %r, KiCad %r" % (where, h["net"], pad.GetNetname()))
        pos = pad.GetPosition()
        if abs(h["at"][0] - pos.x) > TOL or abs(h["at"][1] - pos.y) > TOL:
            problems.append("%s: at %s, KiCad (%d, %d)" % (where, h["at"], pos.x, pos.y))
        names = [board.GetStandardLayerName(l) for l in layers]
        if h["layers"] != names:
            problems.append("%s: layers %s, KiCad %s" % (where, h["layers"], names))
        if pad.HasHole():
            seg = pad.GetEffectiveHoleShape()
            a, b, w = seg.GetSeg().A, seg.GetSeg().B, seg.GetWidth()
            hole = h["hole"]
            if hole is None:
                problems.append(where + ": no hole, KiCad has one")
            else:
                same = (abs(hole["a"][0] - a.x) <= TOL and abs(hole["a"][1] - a.y) <= TOL and abs(hole["b"][0] - b.x) <= TOL
                        and abs(hole["b"][1] - b.y) <= TOL) or (abs(hole["a"][0] - b.x) <= TOL and abs(hole["a"][1] - b.y) <= TOL
                                                               and abs(hole["b"][0] - a.x) <= TOL and abs(hole["b"][1] - a.y) <= TOL)
                if not same or abs(2 * hole["r"] - w) > TOL:
                    problems.append("%s: hole %s, KiCad (%d,%d)-(%d,%d) width %d" % (where, hole, a.x, a.y, b.x, b.y, w))
        elif h["hole"] is not None:
            problems.append(where + ": hole, KiCad has none")
        chamfered = any(pad.GetShape(l) == pcbnew.PAD_SHAPE_CHAMFERED_RECT for l in layers)
        tol = CHAMFER_TOL if chamfered else TOL
        # Shapes: the first and the last layer are enough unless the pad has a padstack.
        check = layers if pad.Padstack().Mode() != pcbnew.PADSTACK.MODE_NORMAL else layers[:1] + layers[-1:]
        for layer in dict.fromkeys(check):
            lname = board.GetStandardLayerName(layer)
            parts = h["copper"].get(lname)
            if parts is None:
                problems.append("%s on %s: no copper entry from hyperdrc" % (where, lname))
                continue
            shapes += 1
            shape = pad.GetEffectiveShape(layer)
            bb = shape.BBox()
            x0, y0, x1, y1 = bb.GetLeft(), bb.GetTop(), bb.GetRight(), bb.GetBottom()
            mx, my = (x1 - x0) * 0.15 + 1000, (y1 - y0) * 0.15 + 1000
            bad = 0
            for i in range(grid):
                for j in range(grid):
                    p = (round(x0 - mx + (x1 - x0 + 2 * mx) * i / (grid - 1)), round(y0 - my + (y1 - y0 + 2 * my) * j / (grid - 1)))
                    k_in = shape.Collide(pcbnew.VECTOR2I(p[0], p[1]), 0)
                    d = signed_dist(p, parts)
                    if k_in != (d <= 0) and abs(d) > tol:
                        bad += 1
                        if bad == 1:
                            problems.append("%s on %s: point (%d, %d) is %s in KiCad, %.0f nm %s in hyperdrc" %
                                            (where, lname, p[0], p[1], "inside" if k_in else "outside", abs(d),
                                             "inside" if d <= 0 else "outside"))
    if len(ours) != n:
        problems.append("hyperdrc has %d pads, KiCad %d" % (len(ours), n))
    return n, shapes, problems


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--dump", required=True, help="path to hd_dump_pads")
    ap.add_argument("--grid", type=int, default=GRID, help="sample points per side of each pad (default %d)" % GRID)
    ap.add_argument("boards", nargs="+")
    args = ap.parse_args(argv)
    failed = False
    for board in args.boards:
        try:
            n, shapes, problems = compare(board, args.dump, max(2, args.grid))
        except KiCadCannotLoad as e:  # e.g. a board from a newer KiCad. No comparison is not a pass.
            print("%s: not compared, %s" % (board, e))
            failed = True
            continue
        print("%s: %d pads, %d shapes compared, %d differences" % (board, n, shapes, len(problems)))
        for p in problems[:20]:
            print("  " + p)
        if len(problems) > 20:
            print("  ... and %d more" % (len(problems) - 20))
        failed = failed or bool(problems)
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
