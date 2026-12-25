#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 Lee Farrand
"""Write the copper polygons of a board, and KiCad's own unions of them, for polyset_compare.

Plan item 79. Run it with a Python that has KiCad's pcbnew module:

    kicad_union.py board.kicad_pcb --nets nets.txt --layers layers.txt --layer F.Cu

--nets FILE    One case for each net on each layer: the zones, tracks, flashed vias and flashed
               pads of the net, as DRC_TEST_PROVIDER_CONNECTION_WIDTH collects them (error
               0.005 mm, outside).
--layers FILE  One case for each layer: all of those items together, with the error of
               DRC_TEST_PROVIDER_SLIVER_CHECKER (0.02 mm, inside). That check also takes the
               graphics and the text on the layer. This tool does not.

--random N FILE  Random polygon sets, with no board: more crossings that need rounding.

Each case holds the input, the result of BooleanAdd with an empty set (Clipper2 alone) and the
result of Simplify() (KiCad's collinear split, then Clipper2). KiCad writes files next to a board
that it opens: give this tool a copy of the board.
"""
import argparse
import platform
import random
import sys
import time

ERRORS = {"nets": (5000, "ERROR_OUTSIDE"), "layers": (20000, "ERROR_INSIDE")}


def items_on(board, layer, pcbnew):
    """[(net code, item)] in KiCad's order: zones, tracks and vias, pads."""
    out = []
    zones = list(board.Zones())
    for fp in board.Footprints():
        zones += list(fp.Zones())
    for z in zones:
        if not z.GetIsRuleArea() and z.IsOnLayer(layer):
            out.append((z.GetNetCode(), z))
    for t in board.GetTracks():
        via = t.Type() == pcbnew.PCB_VIA_T
        if t.FlashLayer(layer) if via else t.IsOnLayer(layer):
            out.append((t.GetNetCode(), t))
    for fp in board.Footprints():
        for p in fp.Pads():
            if p.FlashLayer(layer):
                out.append((p.GetNetCode(), p))
    return out


def group(items, mode):
    """[(case name, [item])] in a fixed order."""
    if mode == "layers":
        return [("all", [i for _, i in items])] if items else []
    nets = {}
    for net, item in items:
        nets.setdefault(net, []).append(item)
    return [("net%d" % n, nets[n]) for n in sorted(nets)]


def write_set(out, tag, poly):
    """One polygon set: 'set TAG REGIONS', then for each region its ring count and its rings."""
    out.write("set %s %d\n" % (tag, poly.OutlineCount()))
    for i in range(poly.OutlineCount()):
        rings = [poly.Outline(i)] + [poly.Hole(i, h) for h in range(poly.HoleCount(i))]
        out.write("region %d\n" % len(rings))
        for r in rings:
            pts = [r.CPoint(k) for k in range(r.PointCount())]
            out.write("%d %s\n" % (len(pts), " ".join("%d %d" % (p.x, p.y) for p in pts)))


def write_case(out, name, items, poly, pcbnew):
    """One case with KiCad's two unions. Returns the time of BooleanAdd in seconds."""
    union = pcbnew.SHAPE_POLY_SET(poly)
    t = time.perf_counter()
    union.BooleanAdd(pcbnew.SHAPE_POLY_SET())
    t = time.perf_counter() - t
    simple = pcbnew.SHAPE_POLY_SET(poly)
    simple.Simplify()
    out.write("case %s %d\n" % (name, items))
    write_set(out, "input", poly)
    write_set(out, "union", union)
    write_set(out, "simplify", simple)
    return t


def random_ring(rng):
    """A ring of 3 to 8 points in 20 mm. One half of its edges are flat or upright, as on boards:
    those are the edges where a fused multiply-add can move a rounded crossing."""
    pts = [(rng.randrange(20000000), rng.randrange(20000000))]
    for _ in range(rng.randrange(2, 8)):
        x, y = pts[-1]
        turn = rng.randrange(4)
        pts.append((x if turn == 0 else rng.randrange(20000000), y if turn == 1 else rng.randrange(20000000)))
    return pts


def write_random(path, count, pcbnew):
    """Random sets. The same count gives the same input on each computer."""
    rng = random.Random(79)
    with open(path, "w", encoding="utf-8") as out:
        out.write("polyset-cases 1\n")
        for n in range(count):
            poly = pcbnew.SHAPE_POLY_SET()
            rings = rng.randrange(2, 9)
            for _ in range(rings):
                poly.NewOutline()
                for x, y in random_ring(rng):
                    poly.Append(x, y)
            write_case(out, "random%d" % n, rings, poly, pcbnew)
        out.write("end\n")
    print("KiCad %s (%s), random: %d cases" % (pcbnew.GetBuildVersion(), platform.machine(), count))


def write_cases(path, mode, layers, pcbnew):
    """Write one file. `layers` is [(name, layer id, items_on())]."""
    error, side = ERRORS[mode]
    side = getattr(pcbnew, side)
    count, spent = 0, 0.0
    with open(path, "w", encoding="utf-8") as out:
        out.write("polyset-cases 1\n")
        for name, layer, found in layers:
            for case, items in group(found, mode):
                poly = pcbnew.SHAPE_POLY_SET()
                for item in items:
                    item.TransformShapeToPolygon(poly, layer, 0, error, side)
                poly.ClearArcs()
                spent += write_case(out, "%s/%s" % (name.replace(" ", "_"), case), len(items), poly, pcbnew)
                count += 1
        out.write("end\n")
    print("KiCad %s (%s), %s: %d cases, BooleanAdd %.1f ms"
          % (pcbnew.GetBuildVersion(), platform.machine(), mode, count, spent * 1000))
    return count


def run(args, pcbnew):
    board = pcbnew.LoadBoard(args.board)
    names = args.layer or [board.GetLayerName(l) for l in board.GetEnabledLayers().CuStack()]
    layers = []
    for name in names:
        layer = board.GetLayerID(name)
        if layer < 0 or not pcbnew.IsCopperLayer(layer):
            raise SystemExit("kicad_union: no copper layer %r" % name)
        layers.append((name, layer, items_on(board, layer, pcbnew)))
    wanted = [(mode, getattr(args, mode)) for mode in sorted(ERRORS) if getattr(args, mode)]
    return 0 if all([write_cases(path, mode, layers, pcbnew) for mode, path in wanted]) else 1


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("board", nargs="?")
    ap.add_argument("--nets", metavar="FILE", help="write one case for each net on each layer")
    ap.add_argument("--layers", metavar="FILE", help="write one case for each layer")
    ap.add_argument("--layer", action="append", help="a copper layer (repeat it for more); default: all")
    ap.add_argument("--random", nargs=2, metavar=("N", "FILE"), help="write N random sets; needs no board")
    args = ap.parse_args(argv)
    if args.random:
        if args.board or args.nets or args.layers or args.layer:
            ap.error("--random goes alone")
        if not args.random[0].isdigit() or int(args.random[0]) == 0:
            ap.error("--random needs a count above 0")
        import pcbnew
        write_random(args.random[1], int(args.random[0]), pcbnew)
        return 0
    if not args.board or not (args.nets or args.layers):
        ap.error("give a board, and --nets, --layers or both")
    import pcbnew
    return run(args, pcbnew)


if __name__ == "__main__":
    sys.exit(main())
